#include "instances.h"

#include "versionmeta.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <filesystem>
#include <utility>

namespace {
// 实例元数据格式：1 只记录 javaExecutable；2 增加玩家指定的 javaChoice；
// 3 增加分组、图标、备注与启动前检查开关。读取时接受 1–3（缺少的新字段用默认值），
// 写入时统一升级到 3，旧文件不会因缺少新字段而丢失。
constexpr int schemaVersion = 3;
constexpr int minimumSchemaVersion = 1;
constexpr int maxNameLength = 48;
constexpr int maxSlugLength = 40;
constexpr int maxGroupLength = 64;
constexpr int maxIconLength = 512;
constexpr int maxNotesLength = 10000;

QString defaultFilePath()
{
    auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) base = QDir::home().filePath(QStringLiteral(".local-launcher"));
    return base + QStringLiteral("/instances.json");
}

bool validRoot(const QString &path)
{
    return QDir::isAbsolutePath(path) && !path.startsWith(':') && !path.contains(QChar::Null)
           && !QDir(path).isRoot() && path == QDir::cleanPath(path);
}

void assignError(QString *error, const QString &text)
{
    if (error) *error = text;
}

// 实例 id 同时用作目录名：只接受可安全拼接的安全字符，且拒绝 . 与 ..。
bool validId(const QString &id)
{
    if (id.isEmpty() || id.size() > 96) return false;
    if (id.contains('/') || id.contains('\\') || id.contains(QStringLiteral(".."))) return false;
    if (id.startsWith('.') || id.endsWith('.')) return false;
    for (const auto character : id) {
        if (character.isLetterOrNumber() && character.unicode() < 128) continue;
        if (character == '.' || character == '-' || character == '_') continue;
        return false;
    }
    return true;
}

// 文件名安全的标识片段：非 ASCII 字符（例如中文实例名）不进入目录名。
QString slug(const QString &value)
{
    QString result;
    for (const auto character : value) {
        const bool asciiWord = character.isLetterOrNumber() && character.unicode() < 128;
        if (asciiWord || character == '-' || character == '_') {
            result += character.toLower();
        } else if (!result.isEmpty() && !result.endsWith('-')) {
            result += '-';
        }
    }
    while (result.endsWith('-')) result.chop(1);
    if (result.size() > maxSlugLength) {
        result.truncate(maxSlugLength);
        while (result.endsWith('-')) result.chop(1);
    }
    return result.isEmpty() ? QStringLiteral("instance") : result;
}

bool overlaps(const QString &a, const QString &b)
{
    return a == b || a.startsWith(b + '/') || b.startsWith(a + '/');
}

bool safeDirectory(QString path)
{
    while (!QDir(path).isRoot()) {
        const QFileInfo info(path);
        if (info.isSymLink() || info.isJunction() || (info.exists() && !info.isDir())) return false;
        path = info.absolutePath();
    }
    return true;
}

bool verifiedCopy(const QString &source, const QString &dest)
{
    if (!QFile::copy(source, dest)) return false;
    QFile from(source), to(dest);
    if (!from.open(QIODevice::ReadOnly) || !to.open(QIODevice::ReadOnly)) return false;
    while (!from.atEnd()) {
        const auto bytes = from.read(256 * 1024);
        if (bytes.isEmpty() || bytes != to.read(bytes.size())) return false;
    }
    return to.atEnd() && from.error() == QFile::NoError && to.error() == QFile::NoError;
}

// 只重建启动器为旧版游戏创建的重定向。目录遍历不跟随链接，其他链接交给玩家处理。
QString migratedLink(const QFileInfo &entry, const QString &source, const QString &game,
                     const QString &target)
{
    const QString relative = entry.filePath().mid(source.size() + 1);
    const auto original = entry.symLinkTarget();
    const bool instances = QFileInfo(source).fileName() == "instances";
    if (instances) {
        const auto id = relative.section('/', 0, 0);
        if (!validId(id)) return {};
        const auto inside = relative.mid(id.size());
        if ((inside == "/.launcher/legacy-home/.minecraft"
             || inside == "/.launcher/legacy-home/Library/Application Support/minecraft")
            && original == source + '/' + id)
            return target + "/instances/" + id;
        if (!inside.startsWith("/resources/")) return {};
    } else if (source != game + "/assets" || !relative.startsWith("virtual/")) {
        return {};
    }
    if (!original.startsWith(game + "/assets/objects/") || !QFileInfo(original).isFile()
        || QFileInfo(original).canonicalFilePath() != original) return {};
    return target + original.mid(game.size());
}

// 两遍遍历：先检查目录边界和容量，再写入独占临时目录。枚举失败不能当成空目录。
bool transferTree(const QString &source, const QString &dest, qint64 &available,
                  const QString &game, const QString &target)
{
    namespace fs = std::filesystem;
    if (!dest.isEmpty() && !QDir().mkdir(dest)) return false;
    const QFileInfo base(source);
    if (base.isSymLink() || base.isJunction()) return false;
    if (!base.exists()) return true;
    std::error_code ec;
    fs::recursive_directory_iterator it(base.filesystemFilePath(), ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        const QFileInfo entry(it->path());
        const auto output = dest + entry.filePath().mid(source.size());
        if (entry.isJunction()) return false;
        if (entry.isSymLink()) {
            const auto remapped = migratedLink(entry, source, game, target);
            if (remapped.isEmpty() || (!dest.isEmpty() && !QFile::link(remapped, output))) return false;
            continue;
        }
        if (entry.isDir()) {
            if (!dest.isEmpty() && !QDir().mkdir(output)) return false;
        } else if (entry.isFile()) {
            if (dest.isEmpty()) {
                const auto size = entry.size();
                if (size < 0 || size > available) return false;
                available -= size;
            } else if (!verifiedCopy(entry.filePath(), output)) {
                return false;
            }
        } else {
            return false;
        }
    }
    return !ec;
}

bool printable(const QString &value)
{
    for (const auto character : value) {
        if (!character.isPrint()) return false;
    }
    return true;
}

bool multilinePrintable(const QString &value)
{
    for (const auto character : value) {
        if (!character.isPrint() && character != '\n' && character != '\r' && character != '\t')
            return false;
    }
    return true;
}

bool validIcon(const QString &value)
{
    if (value.size() > maxIconLength) return false;
    if (value.size() == 0) return true;
    if (!printable(value)) return false;
    // 图标既可以是主题图标名（字母、数字、-、_），也可以是绝对图片路径（/… 或 file:…）。
    if (value.startsWith('/') || value.startsWith(QStringLiteral("file:"))
        || (value.size() > 2 && value.at(1) == ':'
            && (value.at(2) == '/' || value.at(2) == '\\')))
        return true;
    for (const auto character : value) {
        if (character.isLetterOrNumber() && character.unicode() < 128) continue;
        if (character == '-' || character == '_') continue;
        return false;
    }
    return true;
}
// 读取旧索引时宽容处理：超长截断、非法值退回默认，不让手改坏一个字段就丢掉整个实例。
QString sanitizedGroup(const QString &value)
{
    auto text = value.trimmed();
    if (text.size() > maxGroupLength) text.truncate(maxGroupLength);
    return printable(text) ? text : QString();
}

QString sanitizedIcon(const QString &value)
{
    const auto text = value.trimmed();
    return validIcon(text) ? text : QString();
}

QString sanitizedNotes(const QString &value)
{
    QString text = value;
    if (text.size() > maxNotesLength) text.truncate(maxNotesLength);
    return multilinePrintable(text) ? text : QString();
}
}

InstanceStore::InstanceStore(QString filePath, QString instancesRoot)
    : path(filePath.isEmpty() ? defaultFilePath() : std::move(filePath)),
      explicitRoot(std::move(instancesRoot)),
      managed(QFileInfo(path).absolutePath() + "/game"),
      root(explicitRoot.isEmpty() ? managed + "/instances" : explicitRoot)
{
    load();
}

QString InstanceStore::directoryFor(const QString &id) const
{
    return root + '/' + id;
}

bool InstanceStore::load()
{
    readable = indexValid = false;
    const auto base = QFileInfo(path).absolutePath();
    const auto oldRoot = base + "/instances";
    QFile file(path);
    const QFileInfo info(path);
    if (info.isSymLink() || (info.exists() && !info.isFile())) return false;
    QJsonObject envelope;
    if (info.exists()) {
        if (!file.open(QIODevice::ReadOnly)) return false;
        envelope = QJsonDocument::fromJson(file.readAll()).object();
        const auto schema = envelope.value("schema").toInt();
        if (file.error() != QFile::NoError || schema < minimumSchemaVersion
            || schema > schemaVersion || !envelope.value("instances").isArray()) return false;
    }
    const auto saved = envelope.value("managedGameRoot");
    if (!saved.isUndefined() && !validRoot(saved.toString())) return false;
    managed = saved.toString(base + "/game");
    legacy = explicitRoot.isEmpty() && saved.isUndefined() && QFileInfo(oldRoot).isDir();
    root = explicitRoot.isEmpty() ? (legacy ? oldRoot : managed + "/instances") : explicitRoot;
    items.clear();
    chosen.clear();
    readable = indexValid = true;
    if (!info.exists()) return false;
    for (const auto &entry : envelope.value("instances").toArray()) {
        const auto object = entry.toObject();
        const auto id = object.value("id").toString();
        if (!validId(id) || indexOf(id) >= 0) continue;
        const auto name = object.value("name").toString().trimmed();
        const auto version = object.value("version").toString();
        const auto versionDirectory = object.value("versionDirectory").toString();
        const auto gameRoot = object.value("gameRoot").toString();
        const auto java = object.value("javaExecutable").toString();
        // 指定的运行时只作为路径保存：之后缺失或版本不符由启动前校验说明原因。
        const auto javaChoice = object.value("javaChoice").toString();
        if (name.isEmpty() || !printable(name) || version.isEmpty()
            || versionDirectory.isEmpty() || gameRoot.isEmpty() || java.isEmpty())
            continue;
        // directory 不采信文件内容：始终由实例根目录和 id 推导，避免手改文件越界删除。
        GameInstance item{id, name, version, directoryFor(id), versionDirectory, gameRoot, java,
                          javaChoice};
        item.group = sanitizedGroup(object.value("group").toString());
        item.icon = sanitizedIcon(object.value("icon").toString());
        item.notes = sanitizedNotes(object.value("notes").toString());
        item.useGlobalChecks = object.value("useGlobalChecks").toBool(true);
        item.verifyGame = object.value("verifyGame").toBool(true);
        item.verifyJava = object.value("verifyJava").toBool(true);
        items.append(item);
    }
    const auto remembered = envelope.value("selected").toString();
    if (indexOf(remembered) >= 0) chosen = remembered;
    // 浏览仍容忍旧索引中的无效项，但不能迁移过滤后的列表。
    indexValid = items.size() == envelope.value("instances").toArray().size()
                 && remembered == chosen
                 && (!envelope.contains("selected") || envelope.value("selected").isString());
    return true;
}

bool InstanceStore::storageAvailable(QString *error) const
{
    if (!readable) {
        assignError(error, QStringLiteral("实例索引无法读取，请检查应用数据目录。"));
        return false;
    }
    if (!explicitRoot.isEmpty()) return true;
    // 自选位置经归并后一定有 instances/。可移动磁盘离线时不能在挂载点重建空目录。
    const auto defaultRoot = QFileInfo(path).absolutePath() + "/game";
    if (!safeDirectory(root) || !safeDirectory(managed)
        || (managed != defaultRoot && !QFileInfo(root).isDir())) {
        assignError(error, QStringLiteral("游戏目录不可用，请检查磁盘或路径：%1").arg(managed));
        return false;
    }
    return true;
}

bool InstanceStore::write(QString *error) const
{
    if (!storageAvailable(error)) return false;
    QJsonArray list;
    for (const auto &item : items) {
        list.append(QJsonObject{{QStringLiteral("id"), item.id},
                                {QStringLiteral("name"), item.name},
                                {QStringLiteral("version"), item.gameVersion},
                                {QStringLiteral("versionDirectory"), item.versionDirectory},
                                {QStringLiteral("gameRoot"), item.gameRoot},
                                {QStringLiteral("javaExecutable"), item.javaExecutable},
                                {QStringLiteral("javaChoice"), item.javaChoice},
                                {QStringLiteral("group"), item.group},
                                {QStringLiteral("icon"), item.icon},
                                {QStringLiteral("notes"), item.notes},
                                {QStringLiteral("useGlobalChecks"), item.useGlobalChecks},
                                {QStringLiteral("verifyGame"), item.verifyGame},
                                {QStringLiteral("verifyJava"), item.verifyJava}});
    }
    QJsonObject envelope{{QStringLiteral("schema"), schemaVersion},
                               {QStringLiteral("selected"), chosen},
                               {QStringLiteral("instances"), list}};
    // 旧布局在确认之前不写新根标记；成功后即使备份存在也不再回退。
    if (!legacy && explicitRoot.isEmpty()) envelope.insert("managedGameRoot", managed);
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        assignError(error, QStringLiteral("无法创建实例数据目录 %1").arg(info.absolutePath()));
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        assignError(error, QStringLiteral("无法写入实例数据文件 %1").arg(path));
        return false;
    }
    const auto data = QJsonDocument(envelope).toJson(QJsonDocument::Indented);
    if (file.write(data) != data.size() || !file.commit()) {
        assignError(error, QStringLiteral("无法保存实例数据文件 %1").arg(path));
        return false;
    }
    return true;
}

bool InstanceStore::relocate(const QString &target, QString *error)
{
    const auto fail = [error](const QString &message) {
        assignError(error, message);
        return false;
    };
    if (!indexValid || !explicitRoot.isEmpty())
        return fail(QStringLiteral("实例索引无效或实例目录已固定，无法迁移"));
    if (!storageAvailable(error)) return false;
    const bool inPlace = legacy && target == managed;
    if (!validRoot(target) || !safeDirectory(target) || !safeDirectory(managed)
        || !safeDirectory(root) || overlaps(target, root)
        || (!inPlace && overlaps(target, managed)))
        return fail(QStringLiteral("请选择独立的绝对路径，不能使用链接、原目录或嵌套目录"));

    InstanceStore next = *this;
    next.managed = target;
    next.root = target + "/instances";
    next.legacy = false;
    for (auto &item : next.items) {
        if (!QFileInfo(item.directory).isDir() || !validRoot(item.versionDirectory)
            || !validRoot(item.gameRoot) || !item.versionDirectory.startsWith(item.gameRoot + "/versions/"))
            return fail(QStringLiteral("实例目录缺失或索引路径无效：%1").arg(item.name));
        item.directory = next.directoryFor(item.id);
        const auto oldGame = item.gameRoot;
        if (oldGame == managed) item.gameRoot = target;
        else if (oldGame.startsWith(root + "/.games/"))
            item.gameRoot = next.root + oldGame.mid(root.size());
        else continue; // 保留本地导入时引用的外部游戏资源。
        item.versionDirectory = item.gameRoot + item.versionDirectory.mid(oldGame.size());
    }

    QMap<QString, QString> trees;
    for (const auto &name : QStringList{"versions", "assets", "libraries", ".launcher", "instances"}) {
        const bool instances = name == "instances";
        if (inPlace && !instances) continue;
        const QFileInfo dest(target + '/' + name);
        if (dest.exists() || dest.isSymLink())
            return fail(QStringLiteral("目标已有同名内容：%1").arg(dest.filePath()));
        const QFileInfo source(instances ? root : managed + '/' + name);
        if (instances || source.exists() || source.isSymLink()) trees.insert(name, source.filePath());
    }
    if (!QDir().mkpath(target)) return fail(QStringLiteral("无法创建目标游戏目录"));
    const QStorageInfo disk(target);
    qint64 available = disk.bytesAvailable();
    if (!disk.isReady() || disk.isReadOnly() || available <= 0)
        return fail(QStringLiteral("目标磁盘不可写或没有可用空间"));
    for (auto it = trees.cbegin(); it != trees.cend(); ++it) {
        if (!transferTree(it.value(), {}, available, managed, target))
            return fail(QStringLiteral("目录不可读取、含链接或目标空间不足：%1").arg(it.value()));
    }

    QTemporaryDir stage(target + "/.move-XXXXXX");
    if (!stage.isValid()) return fail(QStringLiteral("无法创建迁移临时目录"));
    for (auto it = trees.cbegin(); it != trees.cend(); ++it) {
        if (!transferTree(it.value(), stage.filePath(it.key()), available, managed, target))
            return fail(QStringLiteral("复制或校验失败：%1").arg(it.value()));
    }

    // 只发布完整目录；元数据是最后的切换点，失败时仅撤回本轮已发布的目录。
    QStringList published;
    for (auto it = trees.cbegin(); it != trees.cend(); ++it) {
        const auto dest = target + '/' + it.key();
        if (QFileInfo(dest).isSymLink() || !QDir().rename(stage.filePath(it.key()), dest)) {
            assignError(error, QStringLiteral("无法写入目标目录：%1").arg(dest));
            break;
        }
        published.append(it.key());
    }
    if (published.size() == trees.size() && next.write(error)) {
        *this = std::move(next);
        return true;
    }
    for (const auto &name : std::as_const(published))
        QDir().rename(target + '/' + name, stage.filePath(name));
    return false;
}

int InstanceStore::indexOf(const QString &id) const
{
    if (id.isEmpty()) return -1;
    for (int index = 0; index < items.size(); ++index) {
        if (items.at(index).id == id) return index;
    }
    return -1;
}

GameInstance InstanceStore::instance(const QString &id) const
{
    const auto index = indexOf(id);
    return index < 0 ? GameInstance{} : items.at(index);
}

GameInstance InstanceStore::selected() const
{
    return instance(chosen);
}

bool InstanceStore::hasSelection() const
{
    return indexOf(chosen) >= 0;
}

GameInstance InstanceStore::create(const InstanceRequest &request, QString *error)
{
    if (!storageAvailable(error)) return {};
    const QDir version(request.versionDirectory);
    const auto versionDirectory = version.absolutePath();
    if (request.versionDirectory.trimmed().isEmpty() || !QFileInfo(versionDirectory).isDir()) {
        assignError(error, QStringLiteral("找不到游戏版本目录 %1").arg(request.versionDirectory));
        return {};
    }
    // 游戏根目录同样是 versions 的父目录：与就绪检查和启动共用同一条推导。
    const auto gameRoot = mcmeta::gameRootFor(versionDirectory);
    if (gameRoot.isEmpty()) {
        assignError(error, QStringLiteral("无法确定游戏根目录，请选择 versions 目录下的版本文件夹"));
        return {};
    }
    const auto java = QFileInfo(request.javaExecutable).absoluteFilePath();
    if (!QFileInfo(java).isFile()) {
        assignError(error, QStringLiteral("找不到 Java 运行时 %1").arg(request.javaExecutable));
        return {};
    }

    // 加载器层的目录名是 fabric-loader-…；实例记录的是它继承的游戏版本。
    mcmeta::LayeredVersion layered;
    const auto gameVersion = mcmeta::resolveVersion(versionDirectory, &layered)
        ? layered.baseId
        : QFileInfo(versionDirectory).fileName();
    auto baseName = request.name.trimmed();
    if (baseName.isEmpty()) baseName = gameVersion;
    if (baseName.size() > maxNameLength || !printable(baseName)) {
        assignError(error, QStringLiteral("实例名需要 1–%1 个可显示字符，且不能包含换行等控制字符")
                               .arg(maxNameLength));
        return {};
    }

    // 同一版本的同名实例自动编号，保证列表里可以区分；id 与目录名保持唯一。
    auto name = baseName;
    for (int suffix = 2;; ++suffix) {
        bool used = false;
        for (const auto &item : items) {
            if (item.gameVersion == gameVersion && item.name == name) {
                used = true;
                break;
            }
        }
        if (!used) break;
        name = baseName + ' ' + QString::number(suffix);
    }

    auto id = slug(gameVersion) + '-' + slug(name);
    for (int suffix = 2; indexOf(id) >= 0 || QFileInfo::exists(directoryFor(id)); ++suffix)
        id = slug(gameVersion) + '-' + slug(name) + '-' + QString::number(suffix);

    const auto directory = directoryFor(id);
    if (!QDir().mkpath(directory)) {
        assignError(error, QStringLiteral("无法创建实例目录 %1").arg(directory));
        return {};
    }
    for (const auto &sub : {QStringLiteral("saves"), QStringLiteral("mods"),
                            QStringLiteral("config")}) {
        if (QDir().mkpath(directory + '/' + sub)) continue;
        QDir(directory).removeRecursively();
        assignError(error, QStringLiteral("无法创建实例目录 %1/%2").arg(directory, sub));
        return {};
    }

    GameInstance created{id, name, gameVersion, directory, versionDirectory,
                         gameRoot, java, QString()};
    created.group = sanitizedGroup(request.group);
    created.icon = sanitizedIcon(request.icon);
    const auto previous = chosen;
    items.append(created);
    chosen = id;
    if (!write(error)) {
        items.removeLast();
        chosen = previous;
        QDir(directory).removeRecursively();
        return {};
    }
    return created;
}

bool InstanceStore::select(const QString &id, QString *error)
{
    if (indexOf(id) < 0) {
        assignError(error, QStringLiteral("没有保存过这个游戏实例"));
        return false;
    }
    if (chosen == id) return true;
    const auto previous = chosen;
    chosen = id;
    if (!write(error)) {
        chosen = previous;
        return false;
    }
    return true;
}

bool InstanceStore::rememberJava(const QString &id, const QString &javaExecutable, QString *error)
{
    const auto index = indexOf(id);
    if (index < 0) {
        assignError(error, QStringLiteral("没有保存过这个游戏实例"));
        return false;
    }
    const auto java = QFileInfo(javaExecutable).absoluteFilePath();
    if (!QFileInfo(java).isFile()) {
        assignError(error, QStringLiteral("找不到 Java 运行时 %1").arg(javaExecutable));
        return false;
    }
    if (items.at(index).javaExecutable == java) return true;
    const auto previous = items.at(index).javaExecutable;
    items[index].javaExecutable = java;
    if (!write(error)) {
        items[index].javaExecutable = previous;
        return false;
    }
    return true;
}

bool InstanceStore::designateJava(const QString &id, const QString &javaExecutable, QString *error)
{
    const auto index = indexOf(id);
    if (index < 0) {
        assignError(error, QStringLiteral("没有保存过这个游戏实例"));
        return false;
    }
    const auto java = QFileInfo(javaExecutable).absoluteFilePath();
    if (!QFileInfo(java).isFile()) {
        assignError(error, QStringLiteral("找不到 Java 运行时 %1").arg(javaExecutable));
        return false;
    }
    if (items.at(index).javaChoice == java && items.at(index).javaExecutable == java) return true;
    const auto previous = items.at(index);
    items[index].javaChoice = java;
    items[index].javaExecutable = java;
    if (!write(error)) {
        items[index] = previous;
        return false;
    }
    return true;
}

bool InstanceStore::clearJavaDesignation(const QString &id, QString *error)
{
    const auto index = indexOf(id);
    if (index < 0) {
        assignError(error, QStringLiteral("没有保存过这个游戏实例"));
        return false;
    }
    if (items.at(index).javaChoice.isEmpty()) return true;
    const auto previous = items.at(index);
    items[index].javaChoice.clear();
    if (!write(error)) {
        items[index] = previous;
        return false;
    }
    return true;
}

bool InstanceStore::update(const QString &id, const GameInstance &values, QString *error)
{
    if (!storageAvailable(error)) return false;
    const auto index = indexOf(id);
    if (index < 0) {
        assignError(error, QStringLiteral("没有保存过这个游戏实例"));
        return false;
    }
    const auto name = values.name.trimmed();
    if (name.isEmpty() || name.size() > maxNameLength || !printable(name)) {
        assignError(error, QStringLiteral("实例名需要 1–%1 个可显示字符，且不能包含换行等控制字符")
                               .arg(maxNameLength));
        return false;
    }
    const auto group = values.group.trimmed();
    if (group.size() > maxGroupLength || !printable(group)) {
        assignError(error, QStringLiteral("分组名最多 %1 个可显示字符，且不能包含换行等控制字符")
                               .arg(maxGroupLength));
        return false;
    }
    const auto icon = values.icon.trimmed();
    if (!validIcon(icon)) {
        assignError(error, QStringLiteral("图标标识只能包含字母、数字、- 和 _，或是以 / 或 file: 开头的图片路径，最长 %1 个字符")
                               .arg(maxIconLength));
        return false;
    }
    if (values.notes.size() > maxNotesLength || !multilinePrintable(values.notes)) {
        assignError(error, QStringLiteral("备注最多 %1 个字符，且不能包含除换行、回车、制表符外的控制字符")
                               .arg(maxNotesLength));
        return false;
    }
    // javaChoice 为空表示取消指定；非空时只接受存在的可执行文件（兼容性核对由调用方负责）。
    QString javaChoice;
    if (!values.javaChoice.trimmed().isEmpty()) {
        javaChoice = QFileInfo(values.javaChoice).absoluteFilePath();
        if (!QFileInfo(javaChoice).isFile()) {
            assignError(error, QStringLiteral("找不到 Java 运行时 %1").arg(values.javaChoice));
            return false;
        }
    }
    const auto previous = items.at(index);
    GameInstance next = previous;
    next.name = name;
    next.group = group;
    next.icon = icon;
    next.notes = values.notes;
    next.useGlobalChecks = values.useGlobalChecks;
    next.verifyGame = values.verifyGame;
    next.verifyJava = values.verifyJava;
    next.javaChoice = javaChoice;
    if (!javaChoice.isEmpty()) next.javaExecutable = javaChoice;
    if (next.name == previous.name && next.group == previous.group && next.icon == previous.icon
        && next.notes == previous.notes && next.useGlobalChecks == previous.useGlobalChecks
        && next.verifyGame == previous.verifyGame && next.verifyJava == previous.verifyJava
        && next.javaChoice == previous.javaChoice && next.javaExecutable == previous.javaExecutable)
        return true;
    items[index] = next;
    if (!write(error)) {
        items[index] = previous;
        return false;
    }
    return true;
}

bool InstanceStore::remove(const QString &id, QString *error)
{
    if (!storageAvailable(error)) return false;
    const auto index = indexOf(id);
    if (index < 0) {
        assignError(error, QStringLiteral("没有保存过这个游戏实例"));
        return false;
    }
    const auto directory = directoryFor(id);
    const QFileInfo info(directory);
    if (info.isSymLink()) {
        if (!QFile::remove(directory)) {
            assignError(error, QStringLiteral("无法删除实例目录 %1").arg(directory));
            return false;
        }
    } else if (info.exists() && !QDir(directory).removeRecursively()) {
        assignError(error, QStringLiteral("无法删除实例目录 %1").arg(directory));
        return false;
    }

    const auto removed = items.takeAt(index);
    const auto previous = chosen;
    if (chosen == id) chosen.clear();
    if (!write(error)) {
        items.insert(index, removed);
        chosen = previous;
        return false;
    }
    // 共享内容从不在这里删除：游戏版本目录、assets/libraries 和 Java 运行时
    // 不属于实例，其他实例（以及重新创建的实例）仍然引用它们。
    return true;
}
