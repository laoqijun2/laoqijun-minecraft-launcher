#include "import.h"

#include "i18n.h"
#include "install.h"
#include "versionmeta.h"
#include "zip.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTemporaryDir>
#include <QThread>

#include <memory>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

namespace {
constexpr int maxProblems = 12;

void assignError(QString *error, const QString &text)
{
    if (error) *error = text;
}

// 目录（含所有子目录）里的文件数，用于复制进度；单个文件算一个。
int countFiles(const QString &path)
{
    const QFileInfo info(path);
    if (!info.isDir()) return 1;
    int count = 0;
    QDirIterator it(path, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        ++count;
    }
    return count;
}

// 预览里显示的大小：文件为自身大小，目录为其中所有文件之和。
qint64 entrySize(const QString &path)
{
    const QFileInfo info(path);
    if (!info.isDir()) return info.size();
    qint64 total = 0;
    QDirIterator it(path, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        total += it.fileInfo().size();
    }
    return total;
}

bool isVersionFolder(const QDir &directory)
{
    return directory.exists(directory.dirName() + ".json");
}

// 游戏根目录或 versions 目录下的全部可识别版本，按名称排序。
QStringList versionFoldersIn(const QDir &root)
{
    QDir versions(root);
    if (versions.dirName() != QStringLiteral("versions") && !versions.cd(QStringLiteral("versions")))
        return {};
    QStringList folders;
    for (const auto &name : versions.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        if (versions.exists(name + '/' + name + ".json"))
            folders << versions.absoluteFilePath(name);
    }
    return folders;
}

void addItem(ImportPreview *preview, const QString &relativePath, const QString &sourcePath,
             ImportItemKind kind, bool writable)
{
    preview->items.append(ImportItem{relativePath, sourcePath, kind, entrySize(sourcePath),
                                    writable});
}

// 版本内容全部只读复用：复用原件，从不复制，也从不写入。
void collectVersionContent(const QString &versionDirectory, ImportPreview *preview)
{
    const QDir version(versionDirectory);
    const auto folder = version.dirName();
    const auto base = version.filePath(folder);
    QJsonObject data;
    QString readError;
    if (!mcmeta::readObject(base + ".json", &data, &readError)) {
        preview->problems << readError;
        return;
    }
    preview->version = data.value(QStringLiteral("id")).toString().trimmed();
    if (preview->version.isEmpty()) preview->version = folder;
    addItem(preview, "versions/" + folder + '/' + folder + ".json", base + ".json",
            ImportItemKind::VersionJson, false);
    if (data.contains(QStringLiteral("inheritsFrom")))
        preview->problems << i18n::text("imports.preview.inherited_unsupported")
                                 .arg(data.value(QStringLiteral("inheritsFrom")).toString());

    const auto client = data.value(QStringLiteral("downloads")).toObject()
                            .value(QStringLiteral("client")).toObject();
    const auto jar = base + ".jar";
    if (!QFileInfo(jar).isFile()) {
        preview->problems << i18n::text("imports.preview.missing_client_jar").arg(folder);
    } else if (client.contains(QStringLiteral("size"))
               && QFileInfo(jar).size() != client.value(QStringLiteral("size")).toInteger(-1)) {
        preview->problems << i18n::text("imports.preview.client_jar_size_mismatch").arg(folder);
    } else {
        addItem(preview, "versions/" + folder + '/' + folder + ".jar", jar,
                ImportItemKind::VersionJar, false);
    }

    // 无法确定游戏根目录时，依赖库与资源都无从核对；已有待处理项会阻止导入。
    if (preview->gameRoot.isEmpty()) return;
    const QDir root(preview->gameRoot);

    for (const auto &entry : data.value(QStringLiteral("libraries")).toArray()) {
        const auto library = entry.toObject();
        if (!mcmeta::appliesToThisPlatform(library)) continue;
        const auto artifact = library.value(QStringLiteral("downloads")).toObject()
                                  .value(QStringLiteral("artifact")).toObject();
        const auto path = artifact.value(QStringLiteral("path")).toString();
        if (!mcmeta::matchesThisArchitecture(library.value(QStringLiteral("name")).toString(), path))
            continue;
        if (!mcmeta::safeRelative(path)) {
            preview->problems << i18n::text("imports.preview.invalid_library_path").arg(path);
            continue;
        }
        const auto file = root.filePath("libraries/" + path);
        if (!QFileInfo(file).isFile()) {
            preview->problems << i18n::text("imports.preview.missing_library").arg(path);
            continue;
        }
        if (artifact.contains(QStringLiteral("size"))
            && QFileInfo(file).size() != artifact.value(QStringLiteral("size")).toInteger(-1)) {
            preview->problems << i18n::text("imports.preview.library_size_mismatch").arg(path);
            continue;
        }
        addItem(preview, "libraries/" + path, file, ImportItemKind::Library, false);
    }

    if (data.contains(QStringLiteral("logging"))) {
        const auto file = data.value(QStringLiteral("logging")).toObject()
                              .value(QStringLiteral("client")).toObject()
                              .value(QStringLiteral("file")).toObject();
        const auto id = file.value(QStringLiteral("id")).toString();
        if (!mcmeta::safeRelative(id) || id.contains('/')) {
            preview->problems << i18n::text("imports.preview.invalid_log_config_name");
        } else {
            const auto path = root.filePath("assets/log_configs/" + id);
            if (!QFileInfo(path).isFile())
                preview->problems << i18n::text("imports.preview.missing_log_config").arg(id);
            else
                addItem(preview, "assets/log_configs/" + id, path, ImportItemKind::LogConfig, false);
        }
    }

    const auto index = data.value(QStringLiteral("assetIndex")).toObject();
    const auto id = index.value(QStringLiteral("id")).toString();
    if (!mcmeta::safeRelative(id) || id.contains('/')) {
        preview->problems << i18n::text("imports.preview.invalid_asset_index_id");
        return;
    }
    const auto indexPath = root.filePath("assets/indexes/" + id + ".json");
    QJsonObject indexData;
    QString indexError;
    if (!QFileInfo(indexPath).isFile()
        || !mcmeta::readObject(indexPath, &indexData, &indexError)) {
        preview->problems << i18n::text("imports.preview.missing_asset_index").arg(id);
        return;
    }
    if (index.contains(QStringLiteral("size"))
        && QFileInfo(indexPath).size() != index.value(QStringLiteral("size")).toInteger(-1)) {
        preview->problems << i18n::text("imports.preview.asset_index_size_mismatch").arg(id);
        return;
    }
    addItem(preview, "assets/indexes/" + id + ".json", indexPath, ImportItemKind::AssetIndex, false);

    static const QRegularExpression validHash(QStringLiteral("^[a-f0-9]{40}$"));
    const auto objects = indexData.value(QStringLiteral("objects")).toObject();
    for (auto it = objects.constBegin(); it != objects.constEnd(); ++it) {
        const auto hash = it.value().toObject().value(QStringLiteral("hash")).toString();
        if (!validHash.match(hash).hasMatch()) {
            preview->problems << i18n::text("imports.preview.invalid_asset_hash").arg(it.key());
            continue;
        }
        const auto path = root.filePath("assets/objects/" + hash.left(2) + '/' + hash);
        if (!QFileInfo(path).isFile()) {
            preview->problems << i18n::text("imports.preview.missing_asset").arg(it.key(), hash);
            continue;
        }
        addItem(preview, "assets/objects/" + hash.left(2) + '/' + hash, path,
                ImportItemKind::AssetObject, false);
    }
}

// 存档、模组和配置是实例自己的可写内容：只有玩家选中的项才复制。
void collectWritableContent(ImportPreview *preview)
{
    if (preview->gameRoot.isEmpty()) return;
    const QDir root(preview->gameRoot);
    const struct {
        const char *name;
        ImportItemKind kind;
    } groups[] = {{"saves", ImportItemKind::Save},
                  {"mods", ImportItemKind::Mod},
                  {"config", ImportItemKind::Config}};
    for (const auto &group : groups) {
        const QDir directory(root.filePath(QString::fromLatin1(group.name)));
        if (!directory.exists()) continue;
        for (const auto &name : directory.entryList(QDir::AllEntries | QDir::NoDotAndDotDot
                                                        | QDir::Hidden,
                                                    QDir::Name)) {
            const auto source = directory.filePath(name);
            addItem(preview, QString::fromLatin1(group.name) + '/' + name, source, group.kind,
                    true);
        }
    }
}

// 待处理项可能很多（例如整套资源缺失）：界面只显示前若干项并注明其余数量。
void capProblems(QStringList *problems)
{
    if (problems->size() <= maxProblems) return;
    const int extra = problems->size() - maxProblems;
    *problems = problems->mid(0, maxProblems);
    problems->append(i18n::text("imports.problems.more").arg(extra));
}

// 把来源内容复制到临时目录：逐个文件推进进度，返回 false 表示取消或失败。
class Copier {
public:
    Copier(const ImportApp::Progress &progress) : progress(progress) {}

    bool copy(const QString &source, const QString &destination)
    {
        if (canceled) return false;
        const QFileInfo info(source);
        if (info.isDir()) {
            if (!QDir().mkpath(destination)) {
                error = i18n::text("imports.error.create_temp_dir").arg(destination);
                return false;
            }
            const QDir directory(source);
            for (const auto &entry : directory.entryList(QDir::AllEntries | QDir::NoDotAndDotDot
                                                             | QDir::Hidden,
                                                         QDir::Name)) {
                if (!copy(directory.filePath(entry), destination + '/' + entry)) return false;
            }
            return true;
        }
        if (!info.isFile()) {
            error = i18n::text("imports.copy.read_failed").arg(source);
            return false;
        }
        if (!QDir().mkpath(QFileInfo(destination).absolutePath())) {
            error = i18n::text("imports.error.create_temp_dir").arg(destination);
            return false;
        }
        if (QFileInfo::exists(destination) || !QFile::copy(source, destination)) {
            error = i18n::text("imports.copy.copy_failed").arg(source);
            return false;
        }
        ++copied;
        if (progress && !progress(copied, total)) {
            canceled = true;
            error = i18n::text("imports.copy.canceled");
            return false;
        }
        return true;
    }

    const ImportApp::Progress &progress;
    int total = 0;
    int copied = 0;
    bool canceled = false;
    QString error;
};

// ---- 清单外实验版的压缩包 ----

// 实验版包通常只有一个版本描述。这里记录要取出的条目、要复用的已有文件与待补内容。
struct ArchivePlan {
    QString archive;
    QString reuseRoot;
    QString id;
    QString descriptorEntry;          // 压缩包里的版本描述条目
    QByteArray descriptor;            // 生效描述：继承版本已按父版本补齐
    QJsonObject data;
    QString inheritedFrom;            // 包内声明的父版本
    QString parentDirectory;          // 补齐全用的父版本目录；空表示没有继承
    QString parentId;                 // 父版本标识：继承版本的客户端从这里回落
    QList<QPair<QString, QString>> extracts;  // 压缩包条目 -> 托管根下的相对路径
    QList<QPair<QString, QString>> links;     // 托管根下的相对路径 -> 复用的已有文件
    QStringList reuseDirs;            // 需要整体复用的目录（assets / libraries）
    QList<ImportItem> items;
    QStringList pending;
    QStringList problems;
};

// 压缩包里的一个版本描述：baseDir 是版本目录前缀（含尾部分隔符，可能为空）。
struct ArchiveCandidate {
    QString baseDir;
    QString folder;
    QString entry;
};

bool looksLikeArchive(const QFileInfo &info)
{
    if (info.suffix().compare(QStringLiteral("zip"), Qt::CaseInsensitive) == 0) return true;
    QFile file(info.absoluteFilePath());
    if (!file.open(QIODevice::ReadOnly)) return false;
    return file.read(4) == QByteArray("PK\x03\x04");
}

bool safeComponent(const QString &value)
{
    return mcmeta::safeRelative(value) && !value.contains('/');
}

// 实验版包的两种官方布局：<版本>/<版本>.json 与 versions/<版本>/<版本>.json。
QList<ArchiveCandidate> archiveCandidates(const QList<ZipEntry> &entries)
{
    static const QRegularExpression inVersions(
        QStringLiteral("^versions/([^/]+)/([^/]+)\\.json$"));
    static const QRegularExpression inFolder(QStringLiteral("^([^/]+)/([^/]+)\\.json$"));
    static const QRegularExpression atRoot(QStringLiteral("^([^/]+)\\.json$"));
    QList<ArchiveCandidate> found;
    for (const auto &entry : entries) {
        auto match = inVersions.match(entry.name);
        if (match.hasMatch() && match.captured(1) == match.captured(2)) {
            found.append({QStringLiteral("versions/%1/").arg(match.captured(1)),
                          match.captured(1), entry.name});
            continue;
        }
        match = inFolder.match(entry.name);
        if (match.hasMatch() && match.captured(1) == match.captured(2)) {
            found.append({match.captured(1) + '/', match.captured(1), entry.name});
            continue;
        }
        match = atRoot.match(entry.name);
        if (match.hasMatch()) found.append({QString(), match.captured(1), entry.name});
    }
    return found;
}


QString sizeHint(qint64 size)
{
    return size < 0 ? QString() : i18n::text("imports.hint.size").arg(importSizeText(size));
}

// 描述声明的官方地址：包内与复用来源都没有时，这是可展示的补齐来源。
QString sourceHint(const QJsonObject &declaration)
{
    const auto url = declaration.value(QStringLiteral("url")).toString();
    return url.isEmpty() ? QString() : i18n::text("imports.hint.source_url").arg(url);
}

QString archiveEntryPath(const QString &archive, const QString &entry)
{
    return archive + QStringLiteral("!/") + entry;
}

// 早期版本描述用 libraries[].natives + downloads.classifiers 声明原生库；现代描述把它们
// 写成独立的 <name>:<classifier> 条目。导入时按包内描述补出独立条目：启动与安装清单
// 都按现代布局处理，压缩包与其他文件不需要改写。
QJsonObject normalizeNativeLibraries(QJsonObject data)
{
    const auto platform = mcmeta::platformName();
    const auto architecture = mcmeta::nativeArchitecture();
    auto libraries = data.value(QStringLiteral("libraries")).toArray();
    QJsonArray normalized;
    QSet<QString> known;
    for (const auto &entry : libraries) {
        normalized.append(entry);
        known.insert(entry.toObject().value(QStringLiteral("name")).toString());
    }
    bool changed = false;
    for (const auto &entry : libraries) {
        const auto library = entry.toObject();
        const auto natives = library.value(QStringLiteral("natives")).toObject();
        if (natives.isEmpty()) continue;
        const auto classifiers = library.value(QStringLiteral("downloads")).toObject()
                                     .value(QStringLiteral("classifiers")).toObject();
        if (classifiers.isEmpty()) continue;
        for (auto it = natives.constBegin(); it != natives.constEnd(); ++it) {
            if (it.key() != platform) continue;
            auto classifier = it.value().toString();
            // 个别远古版本把架构写成占位符：按本机架构替换后再找对应文件。
            classifier.replace(QStringLiteral("${arch}"),
                               architecture == QStringLiteral("arm64")
                                   ? QStringLiteral("aarch_64")
                                   : architecture);
            const auto file = classifiers.value(classifier).toObject();
            if (file.isEmpty() || file.value(QStringLiteral("path")).toString().isEmpty())
                continue;
            const auto name = library.value(QStringLiteral("name")).toString() + ':'
                + classifier;
            if (known.contains(name)) continue;
            QJsonObject addition{{QStringLiteral("name"), name},
                                 {QStringLiteral("downloads"),
                                  QJsonObject{{QStringLiteral("artifact"), file}}}};
            if (library.contains(QStringLiteral("rules")))
                addition.insert(QStringLiteral("rules"), library.value(QStringLiteral("rules")));
            normalized.append(addition);
            known.insert(name);
            changed = true;
        }
    }
    if (changed) data.insert(QStringLiteral("libraries"), normalized);
    return data;
}

bool readArchiveDescriptor(const QString &archive, const QString &entry, QByteArray *body,
                           QString *error)
{
    // 只读取描述：单条目上限按描述文件的规模给，不会因为包里别的条目整包解压。
    ZipLimits limits;
    limits.maxEntryBytes = 32LL * 1024 * 1024;
    bool found = false;
    if (!readZipEntry(archive, entry, body, &found, error, limits)) return false;
    if (!found) {
        if (error) *error = i18n::text("imports.archive.entry_missing").arg(entry);
        return false;
    }
    return true;
}

bool resolveInheritedDescriptor(const QString &id, const QByteArray &childBody,
                                const QString &reuseRoot, QJsonObject *merged, QString *parentId,
                                QString *parentDirectory, QString *error);

// 分析压缩包：识别版本描述，按包内描述准备客户端、依赖库、资源索引与日志配置，
// 记录哪些内容来自包内、哪些复用已有游戏目录、哪些还需要补齐。
// 只有压缩包本身不可用（损坏、越出目标范围、没有版本描述）时返回 false。
bool analyzeArchive(const QString &archivePath, const QString &reuseRoot,
                    const QString &wantedVersion, ArchivePlan *plan, QString *error)
{
    ZipLimits limits;
    // 客户端 JAR 与依赖库是包里最大的文件；资源对象不经过这里。
    limits.maxEntryBytes = 128LL * 1024 * 1024;
    limits.maxTotalBytes = 2LL * 1024 * 1024 * 1024;
    QList<ZipEntry> allEntries;
    if (!listZip(archivePath, &allEntries, error, limits)) return false;
    // listZip 如实列出压缩包里的全部文件条目；导入不处理 META-INF（原生库解压仍由
    // extractZip 过滤），这里由 ImportApp 自己过滤掉，把它排除在候选与大小表之外。
    QList<ZipEntry> entries;
    for (const auto &entry : allEntries) {
        if (entry.name == QStringLiteral("META-INF")
            || entry.name.startsWith(QStringLiteral("META-INF/")))
            continue;
        entries.append(entry);
    }

    plan->archive = archivePath;
    plan->reuseRoot = reuseRoot;
    const auto candidates = archiveCandidates(entries);
    if (candidates.isEmpty()) {
        *error = i18n::text("imports.archive.descriptor_missing");
        return false;
    }
    auto chosen = candidates.first();
    for (const auto &candidate : candidates) {
        if (!wantedVersion.isEmpty()
            && (candidate.folder == wantedVersion || candidate.entry == wantedVersion)) {
            chosen = candidate;
            break;
        }
    }
    plan->descriptorEntry = chosen.entry;
    QByteArray body;
    QString detail;
    if (!readArchiveDescriptor(archivePath, chosen.entry, &body, &detail)) {
        plan->problems << detail;
        plan->id = chosen.folder;
        return true;
    }
    plan->descriptor = body;
    const auto document = QJsonDocument::fromJson(body);
    if (!document.isObject()) {
        plan->problems << i18n::text("imports.archive.descriptor_invalid").arg(chosen.entry);
        plan->id = chosen.folder;
        return true;
    }
    auto data = document.object();
    auto id = data.value(QStringLiteral("id")).toString().trimmed();
    if (id.isEmpty()) id = chosen.folder;
    if (!safeComponent(id)) {
        plan->problems << i18n::text("imports.archive.version_id_unusable").arg(id);
        return true;
    }
    plan->id = id;

    QMap<QString, qint64> sizes;
    for (const auto &entry : entries) sizes.insert(entry.name, entry.size);
    const auto hasEntry = [&sizes](const QString &name) { return sizes.contains(name); };
    const bool haveReuse = !reuseRoot.isEmpty() && QFileInfo(reuseRoot).isDir();

    // 继承版本：父版本在复用来源里时，按父版本补齐成一份独立描述。
    const auto inheritedFrom = data.value(QStringLiteral("inheritsFrom")).toString().trimmed();
    if (!inheritedFrom.isEmpty()) {
        plan->inheritedFrom = inheritedFrom;
        if (!haveReuse) {
            plan->problems << i18n::text("imports.archive.inherited_needs_reuse")
                                  .arg(id, inheritedFrom);
        } else {
            QJsonObject merged;
            QString reason;
            if (resolveInheritedDescriptor(id, body, reuseRoot, &merged, &plan->parentId,
                                           &plan->parentDirectory, &reason)) {
                data = merged;
                plan->data = data;
                plan->descriptor = QJsonDocument(data).toJson(QJsonDocument::Indented);
            } else {
                plan->problems << i18n::text("imports.archive.inherited_resolve_failed")
                                      .arg(id, inheritedFrom, reason);
            }
        }
    }
    // 早期布局的原生库按包内描述补成独立条目：写入托管目录的描述与启动、安装清单共用。
    data = normalizeNativeLibraries(data);
    plan->data = data;
    plan->descriptor = QJsonDocument(data).toJson(QJsonDocument::Indented);
    if (data.value(QStringLiteral("mainClass")).toString().trimmed().isEmpty())
        plan->problems << i18n::text("imports.archive.main_class_missing");

    const auto managedVersion = QStringLiteral("versions/%1/%1").arg(id);
    const auto descriptorTarget = managedVersion + ".json";
    plan->extracts << qMakePair(chosen.entry, descriptorTarget);
    plan->items << ImportItem{descriptorTarget,
                              archiveEntryPath(archivePath, chosen.entry),
                              ImportItemKind::VersionJson, plan->descriptor.size(), false};

    // 客户端：包内有就取出；否则复用已有版本目录里的客户端（继承版本回落到父版本客户端）。
    const auto client = data.value(QStringLiteral("downloads")).toObject()
                            .value(QStringLiteral("client")).toObject();
    const qint64 jarSize = client.contains(QStringLiteral("size"))
        ? client.value(QStringLiteral("size")).toInteger(-1)
        : -1;
    const auto jarTarget = managedVersion + ".jar";
    bool jarReady = false;
    const auto packageJar = chosen.baseDir + id + ".jar";
    if (hasEntry(packageJar)) {
        plan->extracts << qMakePair(packageJar, jarTarget);
        plan->items << ImportItem{jarTarget, archiveEntryPath(archivePath, packageJar),
                                  ImportItemKind::VersionJar, sizes.value(packageJar), false};
        jarReady = true;
    } else if (haveReuse) {
        const auto prepared = reuseRoot + "/versions/" + id + '/' + id + ".jar";
        const auto parentJar = plan->parentDirectory.isEmpty() || plan->parentId.isEmpty()
            ? QString()
            : plan->parentDirectory + '/' + plan->parentId + ".jar";
        const auto source = QFileInfo(prepared).isFile() ? prepared
            : (QFileInfo(parentJar).isFile() ? parentJar : QString());
        if (!source.isEmpty() && (jarSize < 0 || QFileInfo(source).size() == jarSize)) {
            plan->links << qMakePair(jarTarget, source);
            plan->items << ImportItem{jarTarget, source, ImportItemKind::VersionJar,
                                      QFileInfo(source).size(), false};
            jarReady = true;
        } else if (!source.isEmpty()) {
            plan->pending << i18n::text("imports.archive.reused_client_size_mismatch")
                                 .arg(source, sizeHint(QFileInfo(source).size()),
                                      sourceHint(client));
        }
    }
    if (!jarReady) {
        plan->pending << i18n::text("imports.archive.client_missing")
                             .arg(jarTarget, sizeHint(jarSize), sourceHint(client));
    }

    // 依赖库：按平台与架构筛选后逐条核对，包内没有时复用来源里的同名文件。
    bool packageLibraries = false;
    for (const auto &entry : data.value(QStringLiteral("libraries")).toArray()) {
        const auto library = entry.toObject();
        if (!mcmeta::appliesToThisPlatform(library)) continue;
        const auto artifact = library.value(QStringLiteral("downloads")).toObject()
                                  .value(QStringLiteral("artifact")).toObject();
        const auto path = artifact.value(QStringLiteral("path")).toString();
        if (!mcmeta::matchesThisArchitecture(library.value(QStringLiteral("name")).toString(),
                                             path))
            continue;
        if (!mcmeta::safeRelative(path)) {
            plan->problems << i18n::text("imports.archive.invalid_library_path").arg(path);
            continue;
        }
        const qint64 size = artifact.contains(QStringLiteral("size"))
            ? artifact.value(QStringLiteral("size")).toInteger(-1)
            : -1;
        const auto packageEntry = QStringLiteral("libraries/") + path;
        if (hasEntry(packageEntry)) {
            packageLibraries = true;
            plan->extracts << qMakePair(packageEntry, packageEntry);
            plan->items << ImportItem{packageEntry, archiveEntryPath(archivePath, packageEntry),
                                      ImportItemKind::Library, sizes.value(packageEntry), false};
            continue;
        }
        const auto reused = reuseRoot + QStringLiteral("/libraries/") + path;
        if (haveReuse && QFileInfo(reused).isFile()
            && (size < 0 || QFileInfo(reused).size() == size)) {
            plan->items << ImportItem{packageEntry, reused, ImportItemKind::Library,
                                      QFileInfo(reused).size(), false};
            continue;
        }
        plan->pending << i18n::text("imports.archive.library_missing")
                             .arg(path, sizeHint(size), sourceHint(artifact));
    }

    // 资源索引与日志配置：与依赖库同样的顺序：包内 → 复用来源 → 待补。
    const auto index = data.value(QStringLiteral("assetIndex")).toObject();
    const auto indexId = index.value(QStringLiteral("id")).toString();
    bool packageAssets = false;
    if (!indexId.isEmpty()) {
        if (!safeComponent(indexId)) {
            plan->problems << i18n::text("imports.archive.invalid_asset_index_id").arg(indexId);
        } else {
            const qint64 size = index.contains(QStringLiteral("size"))
                ? index.value(QStringLiteral("size")).toInteger(-1)
                : -1;
            const auto relative = QStringLiteral("assets/indexes/%1.json").arg(indexId);
            const auto reused = reuseRoot + '/' + relative;
            if (hasEntry(relative)) {
                packageAssets = true;
                plan->extracts << qMakePair(relative, relative);
                plan->items << ImportItem{relative, archiveEntryPath(archivePath, relative),
                                          ImportItemKind::AssetIndex, sizes.value(relative), false};
            } else if (haveReuse && QFileInfo(reused).isFile()
                       && (size < 0 || QFileInfo(reused).size() == size)) {
                plan->items << ImportItem{relative, reused, ImportItemKind::AssetIndex,
                                          QFileInfo(reused).size(), false};
            } else {
                plan->pending << i18n::text("imports.archive.asset_index_missing")
                                     .arg(QStringLiteral("%1.json").arg(indexId), sizeHint(size),
                                          sourceHint(index));
            }
        }
    }
    const auto loggingFile = data.value(QStringLiteral("logging")).toObject()
                                 .value(QStringLiteral("client")).toObject()
                                 .value(QStringLiteral("file")).toObject();
    const auto loggingId = loggingFile.value(QStringLiteral("id")).toString();
    if (!loggingId.isEmpty()) {
        if (!safeComponent(loggingId)) {
            plan->problems << i18n::text("imports.archive.invalid_log_config_name").arg(loggingId);
        } else {
            const auto relative = QStringLiteral("assets/log_configs/") + loggingId;
            const auto reused = reuseRoot + '/' + relative;
            const qint64 size = loggingFile.contains(QStringLiteral("size"))
                ? loggingFile.value(QStringLiteral("size")).toInteger(-1)
                : -1;
            if (hasEntry(relative)) {
                packageAssets = true;
                plan->extracts << qMakePair(relative, relative);
                plan->items << ImportItem{relative, archiveEntryPath(archivePath, relative),
                                          ImportItemKind::LogConfig, sizes.value(relative), false};
            } else if (haveReuse && QFileInfo(reused).isFile()
                       && (size < 0 || QFileInfo(reused).size() == size)) {
                plan->items << ImportItem{relative, reused, ImportItemKind::LogConfig,
                                          QFileInfo(reused).size(), false};
            } else {
                plan->pending << i18n::text("imports.archive.log_config_missing").arg(loggingId);
            }
        }
    }

    // 整目录复用：包内没有 assets / libraries 时链接已有游戏目录里的目录，
    // 资源对象与其余依赖库因此不必复制，也不改动来源。
    if (!packageAssets && haveReuse && QFileInfo(reuseRoot + "/assets").isDir())
        plan->reuseDirs << QStringLiteral("assets");
    if (!packageLibraries && haveReuse && QFileInfo(reuseRoot + "/libraries").isDir())
        plan->reuseDirs << QStringLiteral("libraries");
    if (!packageAssets && plan->reuseDirs.isEmpty())
        plan->pending << i18n::text("imports.archive.assets_missing");

    capProblems(&plan->pending);
    return true;
}

// 复用已有文件而不复制：建立指向来源的链接。平台不支持符号链接时说明原因，
// 由调用方把内容留在待补列表里，而不是写出与来源不一致的副本。
bool linkReuse(const QString &source, const QString &link, QString *error)
{
    // 复用来源可能就是托管目录本身（再次导入同一版本时）：内容已在原位，不需要也不该重建链接。
    if (QFileInfo(source).absoluteFilePath() == QFileInfo(link).absoluteFilePath()) return true;
    if (!QFileInfo(source).isFile() && !QFileInfo(source).isDir()) {
        *error = i18n::text("imports.reuse.source_missing").arg(source);
        return false;
    }
    if (QFileInfo(link).isSymLink() || QFileInfo::exists(link)) QFile::remove(link);
    if (!QFile::link(source, link) || !QFileInfo(link).isSymLink()) {
        QFile::remove(link);
        *error = i18n::text("imports.reuse.link_unsupported").arg(source);
        return false;
    }
    return true;
}

// 删除托管目录里的内容：符号链接只删链接本身，绝不进入来源目录。
void removeManaged(const QString &path)
{
    const QFileInfo info(path);
    if (info.isSymLink()) {
        QFile::remove(path);
        return;
    }
    if (info.isDir()) {
        QDir(path).removeRecursively();
        return;
    }
    if (info.exists()) QFile::remove(path);
}

bool managedPathExists(const QString &path)
{
    const QFileInfo info(path);
    return info.exists() || info.isSymLink();
}

QString uniqueManagedSibling(const QString &managedRoot, const QString &tag)
{
    const auto base = managedRoot + QLatin1Char('.') + tag + QLatin1Char('-')
        + QString::number(QDateTime::currentMSecsSinceEpoch());
    auto candidate = base;
    for (int suffix = 1; managedPathExists(candidate); ++suffix)
        candidate = base + QLatin1Char('-') + QString::number(suffix);
    return candidate;
}

// 把旧的托管树克隆到工作目录：目录重建、符号链接保留、普通文件优先硬链接
// （同一文件系统下不复制大文件；旧树仍保留自己的目录项，后续写入都经原子替换，
// 不会改动旧树内容），链接不可用时复制。失败或取消时只丢弃工作目录，旧树不动。
bool seedManagedTree(const QString &source, const QString &target, QString *error)
{
    const QFileInfo info(source);
    if (info.isSymLink()) {
        auto linkTarget = info.symLinkTarget();
        if (QDir::isRelativePath(linkTarget))
            linkTarget = QDir(info.absolutePath()).filePath(linkTarget);
        if (!QDir().mkpath(QFileInfo(target).absolutePath())
            || !QFile::link(linkTarget, target) || !QFileInfo(target).isSymLink()) {
            *error = i18n::text("imports.reuse.recreate_link_failed").arg(source);
            return false;
        }
        return true;
    }
    if (info.isDir()) {
        if (!QDir().mkpath(target)) {
            *error = i18n::text("imports.reuse.create_dir_failed").arg(target);
            return false;
        }
        const QDir dir(info.absoluteFilePath());
        for (const auto &name : dir.entryList(QDir::AllEntries | QDir::Hidden
                                                  | QDir::System | QDir::NoDotAndDotDot,
                                              QDir::Name)) {
            if (!seedManagedTree(dir.filePath(name), target + QLatin1Char('/') + name, error))
                return false;
        }
        return true;
    }
    if (info.isFile()) {
        if (!QDir().mkpath(QFileInfo(target).absolutePath())) {
            *error = i18n::text("imports.reuse.create_dir_failed").arg(QFileInfo(target).absolutePath());
            return false;
        }
#ifdef Q_OS_UNIX
        const auto sourceBytes = QFile::encodeName(info.absoluteFilePath());
        const auto targetBytes = QFile::encodeName(target);
        if (::link(sourceBytes.constData(), targetBytes.constData()) == 0) return true;
#endif
        QFile::remove(target);
        if (!QFile::copy(info.absoluteFilePath(), target)) {
            *error = i18n::text("imports.reuse.copy_failed").arg(source);
            return false;
        }
        return true;
    }
    return true;
}

// 工作目录全部准备好后再切换：旧托管根先改名为备份，工作目录改名为正式位置；
// 切换失败或后续建立实例失败时恢复旧根，成功后才删除备份。
struct ManagedTreeSwap {
    QString managedRoot;
    QString workRoot;
    QString backupRoot;
    bool hadExisting = false;
    bool swapped = false;

    bool commit(QString *error)
    {
        if (managedPathExists(managedRoot)) {
            backupRoot = uniqueManagedSibling(managedRoot, QStringLiteral("import-backup"));
            if (!QDir().rename(managedRoot, backupRoot)) {
                *error = i18n::text("imports.swap.stash_failed").arg(managedRoot);
                return false;
            }
            hadExisting = true;
        }
        if (!QDir().rename(workRoot, managedRoot)) {
            if (hadExisting) QDir().rename(backupRoot, managedRoot);
            hadExisting = false;
            *error = i18n::text("imports.swap.commit_failed").arg(managedRoot);
            return false;
        }
        swapped = true;
        return true;
    }

    void rollback()
    {
        if (swapped) {
            removeManaged(managedRoot);
            swapped = false;
        }
        if (hadExisting && managedPathExists(backupRoot)) {
            QDir().rename(backupRoot, managedRoot);
            hadExisting = false;
        }
    }

    void finish()
    {
        if (hadExisting && managedPathExists(backupRoot)) removeManaged(backupRoot);
        hadExisting = false;
    }
};

bool writeBytes(const QString &path, const QByteArray &bytes)
{
    // 原子替换：工作目录里的文件可能是旧托管树的硬链接，原地截断会改到旧树内容。
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

// 把目录内容合并进已有目录：只覆盖同名文件，保留已有目录里本次包没有的文件，
// 例如之前按版本描述声明地址准备好的客户端与依赖库。
bool mergeDirectory(const QString &from, const QString &to, QString *error)
{
    const QDir source(from);
    for (const auto &name : source.entryList(QDir::AllEntries | QDir::NoDotAndDotDot
                                                 | QDir::Hidden,
                                             QDir::Name)) {
        const auto src = source.filePath(name);
        const auto dst = to + '/' + name;
        if (QFileInfo(src).isDir()) {
            if (!QDir().mkpath(dst) || !mergeDirectory(src, dst, error)) return false;
            continue;
        }
        if (QFileInfo::exists(dst) || QFileInfo(dst).isSymLink()) removeManaged(dst);
        if (!QFile::copy(src, dst)) {
            *error = i18n::text("imports.error.write_failed").arg(dst);
            return false;
        }
    }
    return true;
}

// 继承版本的补齐：交给共享的 mcmeta::resolveVersion（就绪检查与启动使用同一实现）。
// 包内描述写进临时目录，父版本与更上层版本从复用来源链接过来，解析结果不写来源。
bool resolveInheritedDescriptor(const QString &id, const QByteArray &childBody,
                                const QString &reuseRoot, QJsonObject *merged, QString *parentId,
                                QString *parentDirectory, QString *error)
{
    QTemporaryDir staging;
    if (!staging.isValid()) {
        *error = i18n::text("imports.archive.inherited_temp_dir_failed");
        return false;
    }
    const auto versions = staging.path() + QStringLiteral("/versions");
    const auto profile = versions + '/' + id;
    if (!QDir().mkpath(profile) || !writeBytes(profile + '/' + id + ".json", childBody)) {
        *error = i18n::text("imports.archive.inherited_descriptor_write_failed");
        return false;
    }
    const QDir reuseVersions(reuseRoot + QStringLiteral("/versions"));
    for (const auto &name :
         reuseVersions.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        if (name == id) continue;
        const auto target = versions + '/' + name;
        if (QFileInfo::exists(target) || QFileInfo(target).isSymLink()) continue;
        QFile::link(reuseVersions.filePath(name), target);
    }
    mcmeta::LayeredVersion layered;
    QString reason;
    if (!mcmeta::resolveVersion(profile, &layered, &reason)) {
        *error = reason;
        return false;
    }
    *merged = layered.data;
    *parentId = layered.baseId;
    // 解析在临时目录里进行：把父版本目录映射回复用来源中的真实位置。
    const auto mapped = reuseRoot + QStringLiteral("/versions/") + layered.baseId;
    *parentDirectory = QFileInfo(mapped).isDir() ? mapped : layered.baseDirectory;
    return true;
}

// 版本描述来自压缩包：安装清单把它当作「已给定的版本」，用这个占位地址取描述原文。
const QString localVersionUrl = QStringLiteral("https://local.invalid/experimental-version.json");

// 元数据取数：版本描述直接用包内内容；资源索引优先包内或已就位的本地文件，
// 其余（例如清单外版本没有的描述性元数据）交给注入的取数实现，没有实现时说明原因。
CatalogFetch packageMetadataFetch(const ArchivePlan &plan, const ImportSetup &setup,
                                  const QString &managedRoot, const QString &reuseRoot)
{
    return [plan, setup, managedRoot, reuseRoot](const QUrl &url, QByteArray *body,
                                                 QString *error) {
        if (url.toString() == localVersionUrl) {
            *body = plan.descriptor;
            return true;
        }
        const auto name = QFileInfo(url.path()).fileName();
        if (!name.isEmpty()) {
            for (const auto &item : plan.extracts) {
                if (QFileInfo(item.second).fileName() != name) continue;
                ZipLimits limits;
                limits.maxEntryBytes = 32LL * 1024 * 1024;
                QString readError;
                bool found = false;
                if (readZipEntry(plan.archive, item.first, body, &found, &readError, limits)
                    && found)
                    return true;
                break;
            }
            for (const auto &base : {managedRoot, reuseRoot}) {
                if (base.isEmpty()) continue;
                QFile file(base + QStringLiteral("/assets/indexes/") + name);
                if (!file.open(QIODevice::ReadOnly)) continue;
                *body = file.readAll();
                return true;
            }
        }
        if (setup.fetch) return setup.fetch(url, body, error);
        if (error) *error = i18n::text("imports.archive.metadata_needs_network").arg(url.toString());
        return false;
    };
}

bool isVersionDescriptorItem(const DownloadItem &item, const QString &versionId)
{
    return item.relativePath
        == QStringLiteral("versions/%1/%1.json").arg(versionId);
}

// 元数据项（版本描述、资源索引）由取数实现取得并先行写入，不是需要下载的文件。
bool isMetadataItem(const DownloadItem &item, const QString &versionId)
{
    return isVersionDescriptorItem(item, versionId)
        || item.relativePath.startsWith(QStringLiteral("assets/indexes/"));
}

// 按版本描述声明的地址准备实验版文件并建立实例：复用安装模块的下载清单与下载引擎。
// 包内已有的描述、客户端与资源先放进托管目录，安装清单因此把它们视为已就绪；
// 其余文件从声明的官方地址获取，或从玩家已有的游戏目录链接复用。取消或失败时回滚。
ImportApp::Result prepareArchivePlan(InstanceStore *store, const ImportPreview &preview,
                                     const ArchivePlan &plan, const QString &managedRoot,
                                     const QString &staging, const QString &name,
                                     const QString &java, const ImportApp::Progress &progress)
{
    ImportApp::Result result;
    auto fail = [&result](const QString &text) {
        result.error = text;
        return result;
    };
    // 先在工作目录组装完整托管树；旧托管根（重复导入实验版时已存在的
    // .games/<id>）只作为克隆来源保留到切换成功，失败或取消不会改动它。
    const bool hadExisting = managedPathExists(managedRoot);
    const auto workRoot = uniqueManagedSibling(managedRoot, QStringLiteral("import-new"));
    if (hadExisting) {
        QString seedError;
        if (!seedManagedTree(managedRoot, workRoot, &seedError)) {
            removeManaged(workRoot);
            return fail(i18n::text("imports.prepare.stash_failed").arg(seedError));
        }
    } else if (!QDir().mkpath(workRoot)) {
        return fail(i18n::text("imports.prepare.create_work_dir_failed").arg(workRoot));
    }
    auto rollback = [&workRoot, staging] {
        QDir(staging).removeRecursively();
        removeManaged(workRoot);
    };

    // 1. 包内可识别内容先写进工作目录：安装清单据此把这些文件视为已就绪。
    const int total = plan.extracts.size();
    int copied = 0;
    for (const auto &item : plan.extracts) {
        QByteArray content = plan.descriptor;
        if (item.first != plan.descriptorEntry) {
            ZipLimits limits;
            limits.maxEntryBytes = 128LL * 1024 * 1024;
            QString readError;
            bool found = false;
            if (!readZipEntry(plan.archive, item.first, &content, &found, &readError, limits)
                || !found) {
                rollback();
                return fail(readError.isEmpty()
                                ? i18n::text("imports.archive.entry_missing").arg(item.first)
                                : readError);
            }
        }
        const auto target = workRoot + '/' + item.second;
        if (!QDir().mkpath(QFileInfo(target).absolutePath()) || !writeBytes(target, content)) {
            rollback();
            return fail(i18n::text("imports.error.write_failed").arg(target));
        }
        ++copied;
        if (progress && !progress(copied, total)) {
            rollback();
            result.canceled = true;
            result.error = i18n::text("imports.prepare.canceled");
            return result;
        }
    }

    // 2. 其余文件按版本描述声明的地址准备：安装清单与下载引擎都复用安装模块的实现。
    InstallRequest request;
    request.version = CatalogVersion{plan.id,
                                     plan.data.value(QStringLiteral("type")).toString(
                                         QStringLiteral("snapshot")),
                                     QUrl(localVersionUrl), {}, {}};
    request.cache = CatalogCache{};  // 描述来自压缩包：不写版本描述缓存
    request.fetch = packageMetadataFetch(plan, preview.setup, workRoot, preview.reuseRoot);
    request.download = preview.setup.download;
    request.source = preview.setup.source;
    request.gameRoot = workRoot;
    request.reuseRoot = preview.reuseRoot;
    request.installJava = false;  // Java 运行时由导入入口给定，运行时选择属于其他模块
    auto state = std::make_shared<InstallProgressState>();
    auto future = installVersion(request, state);
    bool cancelRequested = false;
    while (!future.isFinished()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        const auto snapshot = state->progress();
        if (snapshot.total > 0 && !cancelRequested && progress
            && !progress(snapshot.completed, snapshot.total))
            cancelRequested = true;
        QThread::msleep(20);
    }
    const auto installed = future.result();
    if (cancelRequested) {
        rollback();
        result.canceled = true;
        result.error = i18n::text("imports.prepare.canceled");
        return result;
    }
    if (!installed.ok) {
        rollback();
        return fail(i18n::text("imports.prepare.failed").arg(installed.error));
    }

    // 3. 整体切换到正式托管位置，再建立实例；任何一步失败都恢复旧托管根与本轮选择。
    ManagedTreeSwap swap{managedRoot, workRoot, {}};
    QString swapError;
    if (!swap.commit(&swapError)) {
        rollback();
        return fail(swapError);
    }
    const auto previous = store->selected().id;
    QString createError;
    const auto created = store->create(
        {managedRoot + QStringLiteral("/versions/") + plan.id, name, java}, &createError);
    if (!created.isValid()) {
        if (!previous.isEmpty()) store->select(previous);
        swap.rollback();
        rollback();
        return fail(createError.isEmpty() ? i18n::text("imports.execute.create_instance_failed") : createError);
    }
    swap.finish();
    QDir(staging).removeRecursively();
    result.ok = true;
    result.instance = created;
    return result;
}
}

QString importItemKindName(ImportItemKind kind)
{
    switch (kind) {
    case ImportItemKind::VersionJson: return i18n::text("imports.item_kind.version_json");
    case ImportItemKind::VersionJar: return i18n::text("imports.item_kind.version_jar");
    case ImportItemKind::Library: return i18n::text("imports.item_kind.library");
    case ImportItemKind::AssetIndex: return i18n::text("imports.item_kind.asset_index");
    case ImportItemKind::AssetObject: return i18n::text("imports.item_kind.asset_object");
    case ImportItemKind::LogConfig: return i18n::text("imports.item_kind.log_config");
    case ImportItemKind::Save: return i18n::text("imports.item_kind.save");
    case ImportItemKind::Mod: return i18n::text("imports.item_kind.mod");
    case ImportItemKind::Config: return i18n::text("imports.item_kind.config");
    }
    return {};
}

QString importSizeText(qint64 bytes)
{
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024 * 1024)
        return QStringLiteral("%1 KB").arg(QString::number(bytes / 1024.0, 'f', 1));
    return QStringLiteral("%1 MB").arg(QString::number(bytes / (1024.0 * 1024.0), 'f', 1));
}

ImportApp::ImportApp(InstanceStore *store) : store(store) {}

bool ImportApp::preview(const QString &source, ImportPreview *result, QString *error) const
{
    return preview(source, ImportPreviewOptions{}, result, error);
}

bool ImportApp::preview(const QString &source, const QString &versionDirectory,
                        ImportPreview *result, QString *error) const
{
    ImportPreviewOptions options;
    options.versionDirectory = versionDirectory;
    return preview(source, options, result, error);
}

// 压缩包来源的预览：只读取目录与描述，不解压到来源附近，也不写托管目录。
bool ImportApp::previewArchive(const QString &archive, const ImportPreviewOptions &options,
                               ImportPreview *result, QString *error) const
{
    ImportPreview preview;
    auto finish = [&](bool recognized) {
        capProblems(&preview.problems);
        if (result) *result = preview;
        if (!recognized) assignError(error, preview.problems.value(0));
        return recognized;
    };
    preview.kind = ImportKind::ZipArchive;
    preview.source = archive;
    preview.archivePath = archive;
    if (!store) {
        preview.problems << i18n::text("imports.error.storage_unavailable");
        return finish(false);
    }

    // 复用来源：玩家指定优先；否则用当前实例共享的游戏根目录（已有合适文件时复用它们）。
    const auto requested = options.reuseRoot.trimmed();
    auto reuse = requested.isEmpty()
        ? (options.useSelectedInstance ? store->selected().gameRoot : QString())
        : QFileInfo(QDir::fromNativeSeparators(requested)).absoluteFilePath();
    if (!reuse.isEmpty() && !QFileInfo(reuse).isDir()) {
        if (!requested.isEmpty()) {
            preview.problems << i18n::text("imports.preview.reuse_root_unreadable").arg(reuse);
            return finish(false);
        }
        reuse.clear();
    }
    preview.reuseRoot = reuse;

    ArchivePlan plan;
    QString detail;
    if (!analyzeArchive(archive, reuse, options.versionDirectory, &plan, &detail)) {
        preview.problems << detail;
        return finish(false);
    }
    preview.version = plan.id;
    preview.managedRoot = managedRootFor(plan.id);
    if (preview.managedRoot.isEmpty()) {
        preview.problems << i18n::text("imports.error.storage_unavailable");
        return finish(false);
    }
    preview.versionDirectory = preview.managedRoot + QStringLiteral("/versions/") + plan.id;
    preview.gameRoot = preview.managedRoot;
    preview.versions = {preview.versionDirectory};
    preview.inheritedFrom = plan.inheritedFrom;
    preview.setup = options.setup;
    preview.items = plan.items;
    preview.problems = plan.problems;
    preview.pending = plan.pending;

    // 有下载实现时：把本地描述当作已给定的版本，按描述声明的地址建立安装清单，
    // 复用安装模块的清单与下载引擎准备缺失文件；清单建不起来时保留本地分析的待补内容。
    if (options.setup.canPrepare() && preview.problems.isEmpty()) {
        InstallPlan installPlan;
        QString planError;
        const auto version = CatalogVersion{plan.id,
                                            plan.data.value(QStringLiteral("type")).toString(
                                                QStringLiteral("snapshot")),
                                            QUrl(localVersionUrl), {}, {}};
        const auto fetch = packageMetadataFetch(plan, options.setup, preview.managedRoot, reuse);
        if (buildInstallPlan(version, fetch, CatalogCache{}, options.setup.source,
                             preview.managedRoot, reuse, &installPlan, &planError)) {
            preview.canPrepare = true;
            QStringList cannot;
            for (const auto &item : installPlan.files) {
                if (isMetadataItem(item, plan.id)) continue;
                if (fileMatches(preview.managedRoot + '/' + item.relativePath, item.sha1,
                                item.size)
                    || (!reuse.isEmpty()
                        && fileMatches(reuse + '/' + item.relativePath, item.sha1, item.size))) {
                    ++preview.reusableFiles;
                    continue;
                }
                if (item.url.isEmpty()) {
                    cannot << i18n::text("imports.preview.no_download_url")
                                  .arg(item.label.isEmpty() ? item.relativePath : item.label);
                    continue;
                }
                ++preview.downloadFiles;
                if (item.size > 0) preview.downloadBytes += item.size;
            }
            capProblems(&cannot);
            preview.pending = cannot;
        }
    }
    return finish(true);
}

bool ImportApp::preview(const QString &source, const ImportPreviewOptions &options,
                        ImportPreview *result, QString *error) const
{
    ImportPreview preview;
    auto finish = [&](bool recognized) {
        capProblems(&preview.problems);
        if (result) *result = preview;
        if (!recognized) assignError(error, preview.problems.value(0));
        return recognized;
    };
    const auto trimmed = source.trimmed();
    if (trimmed.isEmpty()) {
        preview.problems << i18n::text("imports.preview.source_required");
        return finish(false);
    }
    const QFileInfo info(QDir::fromNativeSeparators(trimmed));
    if (!info.exists()) {
        preview.problems << i18n::text("imports.preview.source_not_found").arg(trimmed);
        return finish(false);
    }
    preview.source = info.absoluteFilePath();
    preview.kind = ImportKind::VersionFolder;
    if (info.isFile()) {
        // 实验版压缩包：清单外的版本通过这条路径导入。
        if (looksLikeArchive(info)) return previewArchive(info.absoluteFilePath(), options, result, error);
        // 版本描述文件：与版本目录同名才算可识别。
        if (info.fileName() != info.dir().dirName() + ".json") {
            preview.problems << i18n::text("imports.preview.source_invalid_type")
                                    .arg(trimmed);
            return finish(false);
        }
        preview.versions = {info.dir().absolutePath()};
    } else {
        const QDir directory(preview.source);
        if (isVersionFolder(directory)) {
            preview.versions = {directory.absolutePath()};
        } else {
            preview.versions = versionFoldersIn(directory);
            if (preview.versions.isEmpty()) {
                preview.problems << i18n::text("imports.preview.source_not_version_folder")
                                        .arg(trimmed);
                return finish(false);
            }
            preview.kind = ImportKind::GameDirectory;
        }
    }

    auto chosen = options.versionDirectory.isEmpty()
        ? preview.versions.first()
        : QDir::fromNativeSeparators(options.versionDirectory);
    if (!preview.versions.contains(chosen)) {
        const auto absolute = QFileInfo(chosen).absoluteFilePath();
        if (!preview.versions.contains(absolute)) {
            preview.problems << i18n::text("imports.preview.version_not_in_source").arg(options.versionDirectory);
            return finish(false);
        }
        chosen = absolute;
    }
    preview.versionDirectory = chosen;
    preview.gameRoot = mcmeta::gameRootFor(chosen);
    if (preview.gameRoot.isEmpty())
        preview.problems << i18n::text("imports.preview.game_root_unknown");
    collectVersionContent(chosen, &preview);
    collectWritableContent(&preview);
    return finish(true);
}

ImportApp::Result ImportApp::importSelected(const ImportPreview &preview,
                                            const QStringList &selected, const QString &name,
                                            const QString &javaExecutable,
                                            const Progress &progress) const
{
    if (preview.kind == ImportKind::ZipArchive)
        return importArchive(preview, name, javaExecutable, progress);
    Result result;
    auto fail = [&result](const QString &text) {
        result.error = text;
        return result;
    };
    if (!store) return fail(i18n::text("imports.error.storage_unavailable"));
    if (!preview.valid()) return fail(i18n::text("imports.execute.preview_required"));
    if (!preview.problems.isEmpty())
        return fail(i18n::text("imports.execute.pending_items")
                        .arg(preview.problems.join(i18n::text("imports.list_separator"))));
    if (!QFileInfo(preview.versionDirectory).isDir())
        return fail(i18n::text("imports.execute.version_dir_missing").arg(preview.versionDirectory));

    const auto java = QFileInfo(javaExecutable).absoluteFilePath();
    if (!QFileInfo(java).isFile())
        return fail(i18n::text("imports.error.java_missing").arg(javaExecutable));

    // 来源要仍在原位：只读内容复用原件，可写内容按预览时的大小核对，不冒充文件齐备。
    QStringList writable;
    for (const auto &item : preview.items) {
        if (item.writable) {
            writable << item.relativePath;
            continue;
        }
        if (!QFileInfo(item.sourcePath).isFile())
            return fail(i18n::text("imports.execute.source_entry_missing").arg(item.relativePath));
    }
    for (const auto &path : selected) {
        if (!writable.contains(path))
            return fail(i18n::text("imports.execute.unknown_item").arg(path));
    }
    for (const auto &item : preview.items) {
        if (!item.writable || !selected.contains(item.relativePath)) continue;
        if (entrySize(item.sourcePath) != item.size)
            return fail(i18n::text("imports.execute.source_entry_changed").arg(item.relativePath));
    }

    // 复制到临时目录：全部成功后才建立实例，取消或失败不留半成品。
    const auto staging = stagingDirectory();
    if (staging.isEmpty()) return fail(i18n::text("imports.error.storage_unavailable"));
    QDir(staging).removeRecursively();
    if (!QDir().mkpath(staging))
        return fail(i18n::text("imports.error.create_temp_dir").arg(staging));
    auto cleanup = [&staging] { QDir(staging).removeRecursively(); };

    Copier copier(progress);
    for (const auto &item : preview.items) {
        if (item.writable && selected.contains(item.relativePath)) copier.total += countFiles(item.sourcePath);
    }
    for (const auto &item : preview.items) {
        if (!item.writable || !selected.contains(item.relativePath)) continue;
        if (!copier.copy(item.sourcePath, staging + '/' + item.relativePath)) {
            cleanup();
            result.canceled = copier.canceled;
            result.error = copier.error;
            return result;
        }
        result.copied << item.relativePath;
    }

    // 复制完成后才建立实例；改名进实例目录失败时回滚，已有实例与选择保持原样。
    const auto previous = store->selected().id;
    QString createError;
    const auto created = store->create({preview.versionDirectory, name, java}, &createError);
    if (!created.isValid()) {
        cleanup();
        return fail(createError.isEmpty() ? i18n::text("imports.execute.create_instance_failed") : createError);
    }
    for (const auto &sub : {QStringLiteral("saves"), QStringLiteral("mods"),
                            QStringLiteral("config")}) {
        const auto source = staging + '/' + sub;
        if (!QFileInfo(source).isDir()) continue;
        const auto destination = created.directory + '/' + sub;
        QDir(destination).removeRecursively();
        if (!QDir().rename(source, destination)) {
            QString removeError;
            store->remove(created.id, &removeError);
            if (!previous.isEmpty()) store->select(previous);
            cleanup();
            return fail(i18n::text("imports.execute.move_staging_failed").arg(destination));
        }
    }
    cleanup();
    result.ok = true;
    result.instance = created;
    return result;
}

QString ImportApp::stagingDirectory() const
{
    if (!store) return {};
    return store->instancesRoot() + QStringLiteral("/.import-staging");
}

QString ImportApp::managedRootFor(const QString &versionId) const
{
    if (!store || versionId.isEmpty() || !safeComponent(versionId)) return {};
    return store->instancesRoot() + QStringLiteral("/.games/") + versionId;
}

// 压缩包导入：先把包内内容取到临时目录，全部就绪后才写托管游戏根目录并建立实例。
// 取消、读包失败或写入失败时清理临时产物；已建立的托管目录在回滚时一并删除，
// 压缩包与其他实例保持原样。
ImportApp::Result ImportApp::importArchive(const ImportPreview &preview, const QString &name,
                                           const QString &javaExecutable,
                                           const Progress &progress) const
{
    Result result;
    auto fail = [&result](const QString &text) {
        result.error = text;
        return result;
    };
    if (!store) return fail(i18n::text("imports.error.storage_unavailable"));
    if (!preview.valid()) return fail(i18n::text("imports.execute.preview_required"));
    if (!preview.problems.isEmpty())
        return fail(i18n::text("imports.execute.pending_items")
                        .arg(preview.problems.join(i18n::text("imports.list_separator"))));
    if (!QFileInfo(preview.archivePath).isFile())
        return fail(i18n::text("imports.execute.archive_missing").arg(preview.archivePath));

    const auto java = QFileInfo(javaExecutable).absoluteFilePath();
    if (!QFileInfo(java).isFile())
        return fail(i18n::text("imports.error.java_missing").arg(javaExecutable));

    // 重新分析一次：导入与预览之间压缩包可能被换掉，按当前内容准备。
    ArchivePlan plan;
    QString detail;
    if (!analyzeArchive(preview.archivePath, preview.reuseRoot, preview.version, &plan, &detail))
        return fail(detail);
    if (!plan.problems.isEmpty())
        return fail(i18n::text("imports.execute.pending_items")
                        .arg(plan.problems.join(i18n::text("imports.list_separator"))));
    if (plan.id != preview.version)
        return fail(i18n::text("imports.execute.archive_version_changed").arg(plan.id));

    const auto managedRoot = managedRootFor(plan.id);
    const auto staging = stagingDirectory();
    if (managedRoot.isEmpty() || staging.isEmpty())
        return fail(i18n::text("imports.error.storage_unavailable"));
    QDir(staging).removeRecursively();
    if (!QDir().mkpath(staging))
        return fail(i18n::text("imports.error.create_temp_dir").arg(staging));
    auto cleanup = [&staging] { QDir(staging).removeRecursively(); };

    // 有下载实现时按版本描述声明的地址准备缺失文件，导入结果因此可以直接启动。
    if (preview.canPrepare)
        return prepareArchivePlan(store, preview, plan, managedRoot, staging, name, java,
                                  progress);

    // 1. 取包内内容到临时目录：取消或失败只留下临时产物，托管目录还没动。
    const int total = plan.extracts.size();
    int copied = 0;
    for (const auto &item : plan.extracts) {
        QByteArray content = plan.descriptor;
        if (item.first != plan.descriptorEntry) {
            ZipLimits limits;
            limits.maxEntryBytes = 128LL * 1024 * 1024;
            QString readError;
            bool found = false;
            if (!readZipEntry(preview.archivePath, item.first, &content, &found, &readError,
                              limits)
                || !found) {
                cleanup();
                return fail(readError.isEmpty()
                                ? i18n::text("imports.archive.entry_missing").arg(item.first)
                                : readError);
            }
        }
        const auto target = staging + '/' + item.second;
        if (!QDir().mkpath(QFileInfo(target).absolutePath()) || !writeBytes(target, content)) {
            cleanup();
            return fail(i18n::text("imports.execute.write_staging_failed").arg(target));
        }
        ++copied;
        if (progress && !progress(copied, total)) {
            cleanup();
            result.canceled = true;
            result.error = i18n::text("imports.prepare.canceled");
            return result;
        }
    }

    // 2. 先在工作目录组装新的托管树：重复导入时把旧树下需要保留的已准备内容
    // （客户端、依赖库、资源等）克隆过来，再覆盖本包内容与复用链接；旧托管根
    // 一直保留到切换成功，失败或取消都能恢复。
    const bool hadExisting = managedPathExists(managedRoot);
    const auto workRoot = uniqueManagedSibling(managedRoot, QStringLiteral("import-new"));
    if (hadExisting) {
        QString seedError;
        if (!seedManagedTree(managedRoot, workRoot, &seedError)) {
            removeManaged(workRoot);
            cleanup();
            return fail(i18n::text("imports.prepare.stash_failed").arg(seedError));
        }
    } else if (!QDir().mkpath(workRoot)) {
        cleanup();
        return fail(i18n::text("imports.prepare.create_work_dir_failed").arg(workRoot));
    }
    auto rollback = [&] {
        cleanup();
        removeManaged(workRoot);
    };
    const auto workVersion = workRoot + QStringLiteral("/versions/") + plan.id;
    const auto stagedVersion = staging + QStringLiteral("/versions/") + plan.id;
    QString mergeError;
    if (!QDir().mkpath(workRoot + QStringLiteral("/versions"))
        || (QFileInfo(workVersion).isDir()
                ? !mergeDirectory(stagedVersion, workVersion, &mergeError)
                : !QDir().rename(stagedVersion, workVersion))) {
        rollback();
        return fail(mergeError.isEmpty()
                        ? i18n::text("imports.execute.move_version_failed").arg(workVersion)
                        : mergeError);
    }
    for (const auto &sub : {QStringLiteral("assets"), QStringLiteral("libraries")}) {
        const auto from = staging + '/' + sub;
        if (!QFileInfo(from).isDir()) continue;
        const auto to = workRoot + '/' + sub;
        removeManaged(to);
        if (!QDir().rename(from, to)) {
            rollback();
            return fail(i18n::text("imports.execute.move_dir_failed").arg(sub, workRoot));
        }
    }
    for (const auto &sub : plan.reuseDirs) {
        const auto to = workRoot + '/' + sub;
        if (managedPathExists(to)) continue;
        QString linkError;
        if (!linkReuse(preview.reuseRoot + '/' + sub, to, &linkError)) {
            rollback();
            return fail(i18n::text("imports.execute.reuse_dir_failed").arg(linkError));
        }
    }
    for (const auto &link : plan.links) {
        const auto to = workRoot + '/' + link.first;
        if (managedPathExists(to)) continue;
        if (!QDir().mkpath(QFileInfo(to).absolutePath())) {
            rollback();
            return fail(i18n::text("imports.execute.create_parent_dir_failed").arg(QFileInfo(to).absolutePath()));
        }
        QString linkError;
        if (!linkReuse(link.second, to, &linkError)) {
            rollback();
            return fail(i18n::text("imports.execute.reuse_file_failed").arg(linkError));
        }
    }

    // 3. 整体切换到正式托管位置，再建立实例；任何一步失败都恢复旧托管根与本轮选择。
    ManagedTreeSwap swap{managedRoot, workRoot, {}};
    QString swapError;
    if (!swap.commit(&swapError)) {
        rollback();
        return fail(swapError);
    }
    const auto versionTarget = managedRoot + QStringLiteral("/versions/") + plan.id;
    const auto previous = store->selected().id;
    QString createError;
    const auto created = store->create({versionTarget, name, java}, &createError);
    if (!created.isValid()) {
        if (!previous.isEmpty()) store->select(previous);
        swap.rollback();
        cleanup();
        return fail(createError.isEmpty() ? i18n::text("imports.execute.create_instance_failed") : createError);
    }
    swap.finish();
    cleanup();
    result.ok = true;
    result.instance = created;
    return result;
}
