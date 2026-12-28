#include "packworkflow.h"
#include "readiness.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

namespace packs {
namespace {

bool report(const Context &ctx, const QString &message, qint64 done = 0, qint64 total = 0)
{
    if (ctx.progress) ctx.progress(message, done, total);
    return !ctx.cancelled();
}

QString loaderKey(const mcmeta::LayeredVersion &v)
{
    if (v.loaderName.isEmpty()) return QStringLiteral("none");
    for (auto kind : {LoaderKind::Fabric, LoaderKind::Quilt, LoaderKind::LegacyFabric,
                      LoaderKind::Forge, LoaderKind::NeoForge, LoaderKind::LiteLoader}) {
        if (loaderKindName(kind) == v.loaderName) return loaderKindKey(kind);
    }
    return {};
}

bool usableTarget(const QString &path)
{
    if (!safePath(path)) return false;
    const auto first = path.section('/', 0, 0).toLower();
    return first != ".launcher" && first != "launcher_accounts.json" && first != "accounts.json"
        && first != "libraries" && first != "versions" && first != "assets";
}

bool lockedMod(const File &file)
{
    return (file.platform == "modrinth" || file.platform == "curseforge")
        && !file.projectId.trimmed().isEmpty() && !file.versionId.trimmed().isEmpty();
}

QString checksum(const QString &path)
{
    QFile input(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!input.open(QIODevice::ReadOnly) || !hash.addData(&input)) return {};
    return QString::fromLatin1(hash.result().toHex());
}

// A previously installed profile is reusable only for the exact game and loader build.
bool prepareGame(const Manifest &manifest, const Setup &setup, const Context &ctx,
                 Prepared *out, QString *error)
{
    const auto &base = setup.install;
    const auto family = manifest.loader.isEmpty() ? QStringLiteral("none") : manifest.loader;
    LoaderKind kind;
    if (!parseLoaderKind(family, &kind) || (kind != LoaderKind::None && manifest.loaderVersion.isEmpty())) {
        *error = QStringLiteral("整合包未指定支持的加载器和具体构建版本：%1").arg(family);
        return false;
    }
    static const QRegularExpression buildId(QStringLiteral("^[A-Za-z0-9_+.~-]{1,160}$"));
    if (kind != LoaderKind::None && (!buildId.match(manifest.loaderVersion).hasMatch()
                                      || manifest.loaderVersion.contains(".."))) {
        *error = QStringLiteral("整合包中的加载器版本无效。");
        return false;
    }
    report(ctx, QStringLiteral("核对已安装的游戏版本和加载器…"));
    const QDir versions(base.gameRoot + "/versions");
    const auto profiles = versions.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    for (const auto &profile : profiles) {
        if (ctx.cancelled()) return false;
        if (!profile.fileName().contains(manifest.minecraft)) continue;
        mcmeta::LayeredVersion v;
        if (!mcmeta::resolveVersion(profile.absoluteFilePath(), &v) || v.baseId != manifest.minecraft
            || loaderKey(v) != family || (kind != LoaderKind::None && v.loaderVersion != manifest.loaderVersion)
            || (kind == LoaderKind::None && v.layered)) continue;
        const auto ready = checkLocalGame(profile.absoluteFilePath(), base.systemJava).result();
        if (ready.ready() && QFileInfo(ready.javaExecutable).isFile()) {
            out->versionDirectory = profile.absoluteFilePath();
            out->java = ready.javaExecutable;
            return true;
        }
    }
    if (!report(ctx, QStringLiteral("读取游戏版本清单…"))) return false;
    const auto catalog = loadCatalog(setup.catalog.fetch, setup.catalog.cache, base.source).result();
    if (!catalog.ok()) { *error = catalog.error; return false; }
    InstallRequest request;
    for (const auto &version : catalog.versions) {
        if (version.id == manifest.minecraft) { request.version = version; break; }
    }
    if (request.version.id.isEmpty()) {
        *error = QStringLiteral("版本清单中没有 Minecraft %1，无法按原版本安装。").arg(manifest.minecraft);
        return false;
    }
    request.cache = setup.catalog.cache;
    request.fetch = setup.catalog.fetch;
    request.download = base.download;
    request.downloadOptions = setup.options;
    request.downloadOptions.cancel = ctx.cancel;
    request.cancel = ctx.cancel;
    request.source = base.source;
    request.gameRoot = base.gameRoot;
    request.reuseRoot = setup.catalog.reuseRoot;
    request.javaRoot = base.javaRoot;
    request.systemJava = base.systemJava;
    request.allowJavaDownload = setup.allowJavaDownload;
    request.loader = {kind, manifest.loaderVersion};
    request.installerRunner = request.forgeInstaller = base.forgeInstaller;
    if (!report(ctx, QStringLiteral("安装 Minecraft %1 和所需组件…").arg(manifest.minecraft))) return false;
    const auto result = installVersion(request).result();
    if (!result.ok || (kind != LoaderKind::None && !result.loaderInstalled)) {
        *error = result.error.isEmpty() ? QStringLiteral("未能安装清单中指定的加载器。") : result.error;
        return false;
    }
    out->versionDirectory = result.versionDirectory;
    out->java = result.java.executable;
    return true;
}

bool saveMetadata(const Preview &preview, const QString &directory, QString *error)
{
    // Only keep verifiable origin IDs. Do not persist download URLs, local paths or credentials.
    const auto &m = preview.manifest;
    QJsonObject sources;
    for (const auto &entry : preview.entries) {
        if (!entry.selected || !lockedMod(entry.file) || !entry.file.path.startsWith("mods/")) continue;
        auto file = entry.file;
        file.sha256 = checksum(directory + "/" + file.path);
        if (!file.sha256.isEmpty()) sources.insert(file.path, modLine(file));
    }
    const auto data = QJsonDocument(QJsonObject{{"version", m.version}, {"description", m.description},
                                                 {"mods", sources}}).toJson(QJsonDocument::Compact);
    QFile file(directory + "/.launcher/pack.json");
    if (!QDir().mkpath(directory + "/.launcher") || !file.open(QIODevice::WriteOnly | QIODevice::NewOnly)
        || file.write(data) != data.size() || !file.flush()) {
        *error = QStringLiteral("无法保存整合包的版本和模组来源。");
        return false;
    }
    return true;
}

} // namespace

Preview inspectSource(const QString &source, const Context &ctx, QString *error)
{
    Preview p;
    const QUrl url(source);
    QString local = url.isLocalFile() ? url.toLocalFile() : source;
    const bool remote = url.scheme() == "https";
    if (!remote && !url.isLocalFile() && !url.scheme().isEmpty() && !QDir::isAbsolutePath(local)) {
        *error = QStringLiteral("请选择本地整合包或提供 HTTPS 直链。");
        return {};
    }
    p.temporary = std::make_shared<QTemporaryDir>();
    if (!p.temporary->isValid()) { *error = p.temporary->errorString(); return {}; }
    if (remote) {
        local = p.temporary->filePath("download");
        report(ctx, QStringLiteral("下载整合包…"));
        if (!fetchPack(url, local, ctx, error)) return {};
    }
    const QFileInfo info(local);
    if (info.isSymLink() || (!info.isDir() && !info.isFile())) {
        *error = QStringLiteral("请选择可读取的本地文件或文件夹。");
        return {};
    }
    p.root = info.absoluteFilePath();
    if (info.isFile()) {
        p.root = p.temporary->filePath("source");
        report(ctx, QStringLiteral("解压并检查整合包…"));
        if (!QDir().mkdir(p.root) || !unpack(local, p.root, ctx, error)) return {};
    }
    if (!report(ctx, QStringLiteral("识别整合包…")) || !parse(p.root, &p.manifest, error)) return {};
    if (p.manifest.minecraft.isEmpty()) { *error = QStringLiteral("整合包没有指定游戏版本。"); return {}; }
    QSet<QString> seen;
    for (const File &file : std::as_const(p.manifest.files)) {
        const auto key = file.path.normalized(QString::NormalizationForm_C).toCaseFolded();
        if ((!key.isEmpty() && (!usableTarget(file.path) || seen.contains(key)))
            || (!file.source.isEmpty() && (key.isEmpty() || !safePath(file.source)))) {
            *error = QStringLiteral("整合包中的文件路径不安全或重复：%1").arg(file.path);
            return {};
        }
        if (!key.isEmpty()) seen.insert(key);
        p.entries.append(Selection{file, file.required, {}, {}});
    }
    return p;
}

Prepared prepare(Preview *preview, const Setup &setup, const Context &ctx, QString *error)
{
    Prepared p;
    const auto root = setup.install.gameRoot + "/instances";
    if (setup.install.gameRoot.isEmpty() || !QDir().mkpath(root) || QFileInfo(root).isSymLink()) {
        *error = QStringLiteral("实例目录不可用。");
        return {};
    }
    p.staging = std::make_shared<QTemporaryDir>(root + "/.pack-XXXXXX");
    if (!p.staging->isValid()) { *error = p.staging->errorString(); return {}; }
    const QString target = p.staging->filePath("instance");
    for (const auto &dir : {"mods", "saves", "config"}) {
        if (!QDir().mkpath(target + "/" + dir)) { *error = QStringLiteral("无法创建临时实例。"); return {}; }
    }
    int missing = 0;
    QSet<QString> used;
    for (int i = 0; i < preview->entries.size(); ++i) {
        auto &entry = preview->entries[i];
        entry.error.clear();
        if (!entry.selected) continue;
        auto &file = entry.file;
        if (!report(ctx, QStringLiteral("准备 %1").arg(file.path.isEmpty() ? file.title : file.path),
                    i, preview->entries.size())) return {};
        QString sourceRoot = preview->root, source = file.source;
        if (source.isEmpty()) {
            sourceRoot = preview->temporary->filePath(QStringLiteral("item-%1").arg(i));
            const bool cached = !file.path.isEmpty() && usableTarget(file.path)
                && QFileInfo(sourceRoot + "/" + file.path).isFile() && entry.replacement.isEmpty();
            if (!cached) {
                if (QFileInfo::exists(sourceRoot) && !QDir(sourceRoot).removeRecursively()) {
                    *error = QStringLiteral("无法清理暂存文件。"); return {};
                }
                if (!QDir().mkdir(sourceRoot)) { *error = QStringLiteral("无法暂存下载文件。"); return {}; }
                File resolved = file;
                if (!materialize(&resolved, entry.replacement, sourceRoot, ctx, &entry.error)) {
                    if (ctx.cancelled()) return {};
                    QDir(sourceRoot).removeRecursively();
                    if (entry.error.isEmpty()) entry.error = QStringLiteral("请手动选择对应文件。");
                    ++missing;
                    continue;
                }
                file = resolved;
            }
            source = file.path;
        }
        const auto key = file.path.normalized(QString::NormalizationForm_C).toCaseFolded();
        if (!usableTarget(file.path) || used.contains(key)) {
            *error = QStringLiteral("目标路径不安全或重复：%1").arg(file.path);
            return {};
        }
        used.insert(key);
        if (!copyFile(sourceRoot, source, target, file.path, ctx, error)) return {};
    }
    if (missing) {
        *error = QStringLiteral("有 %1 个文件未能取得，请在列表中手动补齐后重试。").arg(missing);
        return {};
    }
    if (ctx.cancelled() || !saveMetadata(*preview, target, error)
        || !prepareGame(preview->manifest, setup, ctx, &p, error)) return {};
    return p;
}

GameInstance commit(InstanceStore &store, const InstanceRequest &request,
                    const Prepared &prepared, QString *error)
{
    store.load(); // Another window may have added or edited an instance while we were downloading.
    if (!store.storageAvailable(error)) return {};
    const auto previous = store.selected().id;
    const auto created = store.create(request, error);
    if (!created.isValid() || !prepared.staging) return created;
    const auto empty = prepared.staging->filePath("empty");
    QDir dir;
    if (dir.rename(created.directory, empty)
        && dir.rename(prepared.staging->filePath("instance"), created.directory)) return created;
    *error = QStringLiteral("无法提交实例文件，原实例保留。");
    QString undo;
    if (!store.remove(created.id, &undo) || (!previous.isEmpty() && !store.select(previous, &undo)))
        *error += undo;
    return {};
}

Preview forExport(const GameInstance &instance, QString *error)
{
    Preview p;
    const QFileInfo root(instance.directory);
    if (!instance.isValid() || !root.isDir() || root.isSymLink()) {
        *error = QStringLiteral("找不到选定的游戏实例。");
        return {};
    }
    p.root = root.absoluteFilePath();
    auto &m = p.manifest;
    m.format = "LQJ";
    m.name = instance.name;
    m.icon = instance.icon;
    mcmeta::LayeredVersion version;
    if (!mcmeta::resolveVersion(instance.versionDirectory, &version, error)) return {};
    m.minecraft = version.baseId;
    m.loader = loaderKey(version);
    m.loaderVersion = version.loaderVersion;
    if (m.loader.isEmpty()) { *error = QStringLiteral("无法识别此实例的模组加载器。"); return {}; }
    QJsonObject metadata;
    QFile saved(p.root + "/.launcher/pack.json");
    if (!QFileInfo(p.root + "/.launcher").isSymLink() && !QFileInfo(saved).isSymLink()
        && QFileInfo(saved).isFile() && saved.size() <= 8 * 1024 * 1024 && saved.open(QIODevice::ReadOnly))
        metadata = QJsonDocument::fromJson(saved.readAll()).object();
    m.version = metadata.value("version").toString();
    if (m.version.isEmpty()) m.version = "1.0.0";
    m.description = metadata.value("description").toString();
    const auto sources = metadata.value("mods").toObject();
    const QSet<QString> defaults{"config", "defaultconfigs", "kubejs", "scripts", "resourcepacks", "shaderpacks"};
    const QSet<QString> exclude{"logs", "crash-reports", "natives", "launcher_profiles.json",
                                "usercache.json", "usernamecache.json", "servers.dat_old", "authlib-injector.log"};
    const auto children = QDir(p.root).entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::DirsFirst | QDir::Name);
    for (const auto &item : children) {
        const auto name = item.fileName();
        if (!usableTarget(name) || exclude.contains(name.toLower()) || name.endsWith(".log")) continue;
        if (name != "mods" || !item.isDir()) {
            Selection row;
            row.file.path = name;
            row.selected = defaults.contains(name);
            p.entries.append(row);
            continue;
        }
        const auto mods = QDir(item.filePath()).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name);
        for (const auto &mod : mods) {
            Selection row;
            row.isMod = mod.isFile() && mod.fileName().endsWith(".jar", Qt::CaseInsensitive);
            row.file.path = "mods/" + mod.fileName();
            row.file.title = mod.fileName();
            if (!usableTarget(row.file.path)) continue;
            const auto savedLine = sources.value(row.file.path).toString();
            File known;
            QString parseError;
            if (row.isMod && !savedLine.isEmpty() && parseModLine(savedLine, &known, &parseError)
                && known.path == row.file.path && !known.sha256.isEmpty()
                && known.sha256 == checksum(mod.filePath())) row.file = known;
            p.entries.append(row);
        }
    }
    return p;
}

bool exportSelected(const Preview &preview, const QString &output, const Context &ctx, QString *error)
{
    auto m = preview.manifest;
    if (m.name.trimmed().isEmpty() || m.version.trimmed().isEmpty()) {
        *error = QStringLiteral("请填写整合包名称和版本。");
        return false;
    }
    QStringList paths;
    m.files.clear();
    for (const auto &entry : preview.entries) {
        if (ctx.cancelled()) return false;
        if (entry.selected) { paths << entry.file.path; continue; }
        if (!entry.isMod) continue;
        auto f = entry.file;
        if (!lockedMod(f)) {
            *error = QStringLiteral("%1 未锁定来源，请填写项目与版本 ID，或勾选随包保存。").arg(f.path);
            return false;
        }
        const auto full = preview.root + "/" + f.path;
        const QFileInfo info(full);
        if (!usableTarget(f.path) || QFileInfo(preview.root + "/mods").isSymLink() || info.isSymLink() || !info.isFile()) {
            *error = QStringLiteral("模组文件已移动或不可读：%1").arg(f.path); return false;
        }
        const auto hash = checksum(full);
        if (hash.isEmpty() || (!f.sha256.isEmpty() && hash != f.sha256)) {
            *error = QStringLiteral("模组已变化，请重新读取实例：%1").arg(f.path); return false;
        }
        f.sha256 = hash;
        f.size = info.size();
        m.files.append(f);
    }
    return writeLqj(preview.root, m, paths, output, ctx, error);
}

} // namespace packs
