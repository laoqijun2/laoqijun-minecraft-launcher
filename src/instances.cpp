#include "instances.h"

#include "versionmeta.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <utility>

namespace {
// 实例元数据格式：1 只记录 javaExecutable；2 增加玩家指定的 javaChoice。
// 读取时同时接受 1 与 2，写入时统一升级到 2，旧文件不会因缺少新字段而丢失。
constexpr int schemaVersion = 2;
constexpr int minimumSchemaVersion = 1;
constexpr int maxNameLength = 48;
constexpr int maxSlugLength = 40;

QString defaultFilePath()
{
    auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) base = QDir::home().filePath(QStringLiteral(".local-launcher"));
    return base + QStringLiteral("/instances.json");
}

QString defaultRootFor(const QString &filePath)
{
    return QFileInfo(filePath).absolutePath() + QStringLiteral("/instances");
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

bool printable(const QString &value)
{
    for (const auto character : value) {
        if (!character.isPrint()) return false;
    }
    return true;
}
}

InstanceStore::InstanceStore(QString filePath, QString instancesRoot)
    : path(filePath.isEmpty() ? defaultFilePath() : std::move(filePath)),
      root(instancesRoot.isEmpty() ? defaultRootFor(path) : std::move(instancesRoot))
{
    load();
}

QString InstanceStore::directoryFor(const QString &id) const
{
    return root + '/' + id;
}

bool InstanceStore::load()
{
    items.clear();
    chosen.clear();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject()) return false;
    const auto envelope = document.object();
    const auto schema = envelope.value("schema").toInt();
    if (schema < minimumSchemaVersion || schema > schemaVersion) return false;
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
        items.append({id, name, version, directoryFor(id), versionDirectory, gameRoot, java,
                      javaChoice});
    }
    const auto remembered = envelope.value("selected").toString();
    if (indexOf(remembered) >= 0) chosen = remembered;
    return true;
}

bool InstanceStore::write(QString *error) const
{
    QJsonArray list;
    for (const auto &item : items) {
        list.append(QJsonObject{{QStringLiteral("id"), item.id},
                                {QStringLiteral("name"), item.name},
                                {QStringLiteral("version"), item.gameVersion},
                                {QStringLiteral("versionDirectory"), item.versionDirectory},
                                {QStringLiteral("gameRoot"), item.gameRoot},
                                {QStringLiteral("javaExecutable"), item.javaExecutable},
                                {QStringLiteral("javaChoice"), item.javaChoice}});
    }
    const QJsonObject envelope{{QStringLiteral("schema"), schemaVersion},
                               {QStringLiteral("selected"), chosen},
                               {QStringLiteral("instances"), list}};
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
    file.write(QJsonDocument(envelope).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        assignError(error, QStringLiteral("无法保存实例数据文件 %1").arg(path));
        return false;
    }
    return true;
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

    const GameInstance created{id, name, gameVersion, directory, versionDirectory,
                               gameRoot, java, QString()};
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

bool InstanceStore::remove(const QString &id, QString *error)
{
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
