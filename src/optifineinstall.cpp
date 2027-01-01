#include "optifineinstall.h"

#include "i18n.h"
#include "java.h"
#include "versionmeta.h"
#include "zip.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

namespace {

constexpr qint64 kMaxPackageBytes = 128LL * 1024 * 1024;
constexpr int kInstallerTimeoutMs = 10 * 60 * 1000;
constexpr int kOutputTailBytes = 64 * 1024;
constexpr int kErrorTailBytes = 4000;

// 安装包、安装器产物与发布前核对只读取少量条目；上限远小于默认值，避免异常压缩包
// 在检查阶段消耗过多元数据。
ZipLimits inspectLimits()
{
    return ZipLimits{128LL * 1024 * 1024, 32LL * 1024 * 1024, 512LL * 1024 * 1024, 30000};
}

bool safeId(const QString &value)
{
    if (value.isEmpty() || value.size() > 160) return false;
    static const QRegularExpression allowed(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._+-]*$"));
    return allowed.match(value).hasMatch() && !value.contains(QStringLiteral(".."));
}

// 从完整版本标识中拆出游戏版本与构建标识：1.20.1-OptiFine_HD_U_I6。
QString gameFromFullId(const QString &fullId, QString *build)
{
    const QString marker = QStringLiteral("-OptiFine_");
    const auto pos = fullId.indexOf(marker);
    if (pos <= 0) return {};
    const auto game = fullId.left(pos);
    const auto id = fullId.mid(pos + marker.size());
    if (!safeId(game) || !safeId(id) || fullId != game + marker + id) return {};
    if (build) *build = id;
    return game;
}

bool safeProfileId(const QString &fullId)
{
    QString build;
    return !gameFromFullId(fullId, &build).isEmpty() && safeId(fullId) && !fullId.contains('/');
}

bool isHexSha1(const QString &value)
{
    static const QRegularExpression valid(QStringLiteral("^[a-f0-9]{40}$"));
    return valid.match(value.trimmed().toLower()).hasMatch();
}

QString sha1OfFile(const QString &path, QString *error)
{
    QFile file(path);
    if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly)) {
        if (error) *error = i18n::text("opti.install.error.read_file").arg(path);
        return {};
    }
    QCryptographicHash digest(QCryptographicHash::Sha1);
    if (!digest.addData(&file)) {
        if (error) *error = i18n::text("opti.install.error.read_file_failed").arg(path);
        return {};
    }
    return QString::fromLatin1(digest.result().toHex());
}

bool writeFile(const QString &path, const QByteArray &body, QString *error)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        *error = i18n::text("opti.install.error.mkdir").arg(QFileInfo(path).absolutePath());
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(body) != body.size() || !file.commit()) {
        *error = i18n::text("opti.install.error.write_file").arg(path, file.errorString());
        return false;
    }
    return true;
}

bool copyFile(const QString &source, const QString &target, QString *error)
{
    if (!QDir().mkpath(QFileInfo(target).absolutePath())) {
        *error = i18n::text("opti.install.error.mkdir").arg(QFileInfo(target).absolutePath());
        return false;
    }
    QFile::remove(target);
    if (!QFile::copy(source, target)) {
        *error = i18n::text("opti.install.error.copy_file").arg(source, target);
        return false;
    }
    return true;
}

QString tailText(const QByteArray &output, int limit)
{
    auto text = QString::fromUtf8(output).trimmed();
    if (text.size() > limit) text = text.right(limit);
    return text;
}

void addIssue(QStringList *issues, const QString &text)
{
    if (!issues->contains(text)) issues->append(text);
}

// MANIFEST.MF 的键值：支持 CRLF/LF 与续行（以空格开头的行接在上一行后）。
bool manifestValue(const QByteArray &body, const QString &key, QString *value)
{
    const auto lines = QString::fromUtf8(body).split(QRegularExpression(QStringLiteral("\\r?\\n")));
    QString currentKey;
    QString currentValue;
    for (const auto &line : lines) {
        if (line.startsWith(' ')) {
            currentValue += line.mid(1);
            continue;
        }
        if (!currentKey.isEmpty() && currentKey.compare(key, Qt::CaseInsensitive) == 0) {
            *value = currentValue.trimmed();
            return true;
        }
        const auto colon = line.indexOf(':');
        if (colon <= 0) {
            currentKey.clear();
            currentValue.clear();
            continue;
        }
        currentKey = line.left(colon).trimmed();
        currentValue = line.mid(colon + 1).trimmed();
    }
    if (!currentKey.isEmpty() && currentKey.compare(key, Qt::CaseInsensitive) == 0) {
        *value = currentValue.trimmed();
        return true;
    }
    return false;
}

// 与官方安装器相同的版本定位：在 Config/VersionThread 类的字节里找 OptiFine_ 后
// 连续的 ASCII 字符。只读字节，不加载或执行任何类。
bool embeddedVersion(const QByteArray &body, QString *version)
{
    const QByteArray marker = QByteArrayLiteral("OptiFine_");
    auto position = body.indexOf(marker);
    if (position < 0) return false;
    auto end = position;
    while (end < body.size()) {
        const auto ch = static_cast<unsigned char>(body.at(end));
        if (ch < 32 || ch > 122) break;
        ++end;
    }
    *version = QString::fromLatin1(body.mid(position, end - position));
    return true;
}

// 拆分内嵌版本标识：OptiFine_1.20.1_HD_U_I6 -> 游戏版本与构建标识。
bool splitOptiFineVersion(const QString &version, QString *game, QString *build)
{
    // 游戏版本段不含下划线（例如 1.20.1）；其后的下划线都属于构建标识
    // （例如 HD_U_I6_pre2）。这与安装器构造 <游戏版本>-OptiFine_<构建> 的规则一致。
    static const QRegularExpression pattern(
        QStringLiteral("^OptiFine_([A-Za-z0-9][A-Za-z0-9.+-]*)_([A-Za-z0-9][A-Za-z0-9._+-]*)$"));
    const auto match = pattern.match(version);
    if (!match.hasMatch()) return false;
    const auto mc = match.captured(1);
    const auto id = match.captured(2);
    if (!safeId(mc) || !safeId(id) || mc.contains(QStringLiteral(".."))
        || id.contains(QStringLiteral(".."))) {
        return false;
    }
    if (game) *game = mc;
    if (build) *build = id;
    return true;
}

QString optiFineLibraryPath(const QString &game, const QString &build)
{
    return QStringLiteral("optifine/OptiFine/") + game + '_' + build + QStringLiteral("/OptiFine-")
        + game + '_' + build + QStringLiteral(".jar");
}

QString launchwrapperLibraryPath(const QString &version)
{
    return QStringLiteral("optifine/launchwrapper-of/") + version
        + QStringLiteral("/launchwrapper-of-") + version + QStringLiteral(".jar");
}

// 读取安装包/产物里的内嵌 OptiFine 版本。候选条目顺序与官方安装器一致，并额外
// 接受 srg 目录下的同名类（1.18+ 安装包同时带 notch 与 srg 两套类）。
bool readOptiFineVersionFromJar(const QString &jarPath, QString *version, QString *error)
{
    static const QStringList candidates = {
        QStringLiteral("net/optifine/Config.class"),
        QStringLiteral("notch/net/optifine/Config.class"),
        QStringLiteral("srg/net/optifine/Config.class"),
        QStringLiteral("Config.class"),
        QStringLiteral("VersionThread.class"),
    };
    QString readError;
    for (const auto &name : candidates) {
        QByteArray body;
        bool found = false;
        if (!readZipEntry(jarPath, name, &body, &found, &readError, inspectLimits())) {
            *error = i18n::text("opti.install.error.read_jar_entry").arg(jarPath, name, readError);
            return false;
        }
        if (!found) continue;
        QString extracted;
        if (!embeddedVersion(body, &extracted)) continue;
        if (!splitOptiFineVersion(extracted, nullptr, nullptr)) {
            *error = i18n::text("opti.install.error.jar_invalid_version_id").arg(jarPath, extracted);
            return false;
        }
        *version = extracted;
        return true;
    }
    *error = i18n::text("opti.install.error.jar_missing_version_marker").arg(jarPath);
    return false;
}

// 核对一个已生成/已安装的 OptiFine 版本目录：版本描述、复制的客户端、OptiFine 库
// 与 launchwrapper 库都要存在，且与 OptiFine 的版本绑定一致。
bool verifyOptiFineArtifacts(const QString &versionsRoot, const QString &librariesRoot,
                             const QString &fullId, QStringList *issues)
{
    QString build;
    const auto game = gameFromFullId(fullId, &build);
    if (game.isEmpty() || !safeProfileId(fullId)) {
        addIssue(issues, i18n::text("opti.common.invalid_version_id").arg(fullId));
        return false;
    }
    const QString expectedVersion = QStringLiteral("OptiFine_") + game + '_' + build;
    const QDir versions(versionsRoot);
    const QDir libraries(librariesRoot);
    const auto profileDirectory = versions.filePath(fullId);
    const auto profileJsonPath = QDir(profileDirectory).filePath(fullId + QStringLiteral(".json"));
    const auto profileJarPath = QDir(profileDirectory).filePath(fullId + QStringLiteral(".jar"));

    if (!QFileInfo(profileDirectory).isDir())
        addIssue(issues, i18n::text("opti.install.profile.missing_version_directory").arg(fullId));
    QJsonObject profile;
    QString profileError;
    if (!mcmeta::readObject(profileJsonPath, &profile, &profileError)) {
        addIssue(issues, i18n::text("opti.install.profile.missing_or_unreadable_json").arg(profileError));
        return false;
    }
    if (profile.value(QStringLiteral("id")).toString() != fullId)
        addIssue(issues, i18n::text("opti.install.profile.id_mismatch"));
    if (profile.value(QStringLiteral("inheritsFrom")).toString() != game)
        addIssue(issues, i18n::text("opti.install.profile.inherits_mismatch").arg(game));
    if (profile.value(QStringLiteral("mainClass")).toString()
        != QStringLiteral("net.minecraft.launchwrapper.Launch")) {
        addIssue(issues, i18n::text("opti.install.profile.main_class_invalid"));
    }
    const auto gameArguments = profile.value(QStringLiteral("arguments")).toObject()
                                   .value(QStringLiteral("game")).toArray();
    bool tweaker = false;
    for (int index = 0; index + 1 < gameArguments.size(); ++index) {
        if (gameArguments.at(index).toString() == QStringLiteral("--tweakClass")
            && gameArguments.at(index + 1).toString() == QStringLiteral("optifine.OptiFineTweaker")) {
            tweaker = true;
            break;
        }
    }
    if (!tweaker)
        addIssue(issues, i18n::text("opti.install.profile.missing_tweak_class"));

    QString launchwrapperVersion;
    bool hasOptiFineLibrary = false;
    for (const auto &entry : profile.value(QStringLiteral("libraries")).toArray()) {
        const auto name = entry.toObject().value(QStringLiteral("name")).toString();
        if (name == QStringLiteral("optifine:OptiFine:") + game + '_' + build)
            hasOptiFineLibrary = true;
        if (name.startsWith(QStringLiteral("optifine:launchwrapper-of:"))) {
            const auto version = name.mid(QStringLiteral("optifine:launchwrapper-of:").size());
            if (safeId(version)) launchwrapperVersion = version;
        }
    }
    if (!hasOptiFineLibrary)
        addIssue(issues, i18n::text("opti.install.profile.missing_optifine_library")
                             .arg(game, build));
    if (launchwrapperVersion.isEmpty())
        addIssue(issues, i18n::text("opti.install.profile.missing_launchwrapper_library"));

    if (!QFileInfo(profileJarPath).isFile() || QFileInfo(profileJarPath).size() <= 0)
        addIssue(issues, i18n::text("opti.install.profile.missing_client_jar").arg(fullId));

    const auto optifinePath = libraries.filePath(optiFineLibraryPath(game, build));
    if (!QFileInfo(optifinePath).isFile()) {
        addIssue(issues, i18n::text("opti.install.profile.missing_library_file")
                             .arg(optiFineLibraryPath(game, build)));
    } else {
        QStringList names;
        QString zipError;
        if (!listZipEntries(optifinePath, &names, &zipError, inspectLimits())) {
            addIssue(issues, i18n::text("opti.install.profile.invalid_library_jar").arg(zipError));
        } else {
            const QSet<QString> entries(names.begin(), names.end());
            if (!entries.contains(QStringLiteral("optifine/OptiFineTweaker.class")))
                addIssue(issues, i18n::text("opti.install.profile.missing_tweaker_class"));
            bool patchedGame = false;
            for (const auto &name : names) {
                if (name.startsWith(QStringLiteral("srg/com/mojang/"))
                    || name.startsWith(QStringLiteral("notch/com/mojang/"))
                    || name.startsWith(QStringLiteral("srg/net/minecraft/"))
                    || name.startsWith(QStringLiteral("notch/net/minecraft/"))) {
                    patchedGame = true;
                    break;
                }
            }
            if (!patchedGame)
                addIssue(issues, i18n::text("opti.install.profile.missing_patched_classes"));
            QString actualVersion;
            QString versionError;
            if (!readOptiFineVersionFromJar(optifinePath, &actualVersion, &versionError)) {
                addIssue(issues, i18n::text("opti.install.error.library_version_unconfirmed").arg(versionError));
            } else if (actualVersion != expectedVersion) {
                addIssue(issues, i18n::text("opti.install.error.library_version_mismatch")
                                     .arg(actualVersion, expectedVersion));
            }
        }
    }

    if (!launchwrapperVersion.isEmpty()) {
        const auto launchwrapperPath = libraries.filePath(launchwrapperLibraryPath(launchwrapperVersion));
        if (!QFileInfo(launchwrapperPath).isFile()) {
            addIssue(issues, i18n::text("opti.install.profile.missing_launchwrapper_file")
                                 .arg(launchwrapperLibraryPath(launchwrapperVersion)));
        } else {
            QByteArray body;
            bool found = false;
            QString readError;
            if (!readZipEntry(launchwrapperPath, QStringLiteral("net/minecraft/launchwrapper/Launch.class"),
                              &body, &found, &readError, inspectLimits())
                || !found) {
                addIssue(issues, i18n::text("opti.install.profile.invalid_launchwrapper_jar")
                                     .arg(readError.isEmpty() ? i18n::text("opti.install.profile.missing_launch_class")
                                                              : readError));
            }
        }
    }
    return issues->isEmpty();
}

struct BaseFacts {
    QJsonObject json;
    int javaMajor = 0;
    QString javaComponent;
    bool javaFromHint = false;
    QString jsonPath;
    QString jarPath;
    QString jsonSha1;
    qint64 jsonBytes = 0;
    qint64 jarBytes = 0;
    QString clientSha1;
    qint64 clientSize = -1;
};

// 核对准备安装 OptiFine 的原版游戏：版本描述、现代启动参数、客户端文件与 Java 要求。
bool checkBaseVersion(const QString &gameRoot, const QString &gameVersion, BaseFacts *facts,
                      QString *error)
{
    if (!safeId(gameVersion)) {
        *error = i18n::text("opti.common.invalid_game_version").arg(gameVersion);
        return false;
    }
    const QDir root(gameRoot);
    const auto jsonPath = root.filePath(QStringLiteral("versions/") + gameVersion + '/'
                                        + gameVersion + QStringLiteral(".json"));
    const auto jarPath = root.filePath(QStringLiteral("versions/") + gameVersion + '/'
                                       + gameVersion + QStringLiteral(".jar"));
    if (!QFileInfo(jsonPath).isFile()) {
        *error = i18n::text("opti.install.error.base_missing_json")
                     .arg(gameVersion, jsonPath);
        return false;
    }
    QJsonObject json;
    QString readError;
    if (!mcmeta::readObject(jsonPath, &json, &readError)) {
        *error = i18n::text("opti.install.error.base_json_unreadable").arg(readError);
        return false;
    }
    if (json.value(QStringLiteral("id")).toString() != gameVersion) {
        *error = i18n::text("opti.install.error.base_id_mismatch").arg(jsonPath);
        return false;
    }
    if (!json.value(QStringLiteral("arguments")).toObject().value(QStringLiteral("game")).isArray()) {
        *error = i18n::text("opti.install.error.legacy_arguments_unsupported")
                     .arg(gameVersion);
        return false;
    }
    const auto client = json.value(QStringLiteral("downloads")).toObject()
                            .value(QStringLiteral("client")).toObject();
    if (client.isEmpty()) {
        *error = i18n::text("opti.install.error.base_missing_client_download").arg(jsonPath);
        return false;
    }
    if (!QFileInfo(jarPath).isFile()) {
        *error = i18n::text("opti.install.error.base_missing_jar")
                     .arg(gameVersion, jarPath);
        return false;
    }
    const auto clientSha1 = client.value(QStringLiteral("sha1")).toString().trimmed().toLower();
    const auto clientSize = client.value(QStringLiteral("size")).toInteger(-1);
    if (!isHexSha1(clientSha1)) {
        *error = i18n::text("opti.install.error.base_invalid_client_sha1").arg(jsonPath);
        return false;
    }
    if (!fileMatches(jarPath, clientSha1, clientSize)) {
        *error = i18n::text("opti.install.error.base_client_mismatch")
                     .arg(jarPath);
        return false;
    }

    int javaMajor = json.value(QStringLiteral("javaVersion")).toObject()
                        .value(QStringLiteral("majorVersion")).toInt();
    const auto javaComponent = json.value(QStringLiteral("javaVersion")).toObject()
                                   .value(QStringLiteral("component")).toString();
    bool fromHint = false;
    if (javaMajor <= 0) {
        javaMajor = optiFineJavaMajorHint(gameVersion);
        fromHint = javaMajor > 0;
    }
    if (javaMajor <= 0) {
        *error = i18n::text("opti.install.error.base_java_unknown").arg(gameVersion);
        return false;
    }

    if (facts) {
        *facts = BaseFacts{};
        facts->json = json;
        facts->javaMajor = javaMajor;
        facts->javaComponent = javaComponent;
        facts->javaFromHint = fromHint;
        facts->jsonPath = jsonPath;
        facts->jarPath = jarPath;
        facts->jsonSha1 = sha1OfFile(jsonPath, &readError);
        facts->jsonBytes = QFileInfo(jsonPath).size();
        facts->jarBytes = QFileInfo(jarPath).size();
        facts->clientSha1 = clientSha1;
        facts->clientSize = clientSize;
    }
    if (error) error->clear();
    return true;
}

QString javaTextFor(int major, const QString &component)
{
    if (major <= 0) return {};
    return component.isEmpty() ? QStringLiteral("Java %1").arg(major)
                               : i18n::text("opti.install.java.with_component").arg(major).arg(component);
}

void addCategory(QVector<InstallCategory> *categories, const QString &name, int count, qint64 bytes,
                 int reusable, qint64 reusableBytes)
{
    InstallCategory category;
    category.name = name;
    category.count = count;
    category.bytes = bytes;
    category.reusable = reusable;
    category.reusableBytes = reusableBytes;
    categories->append(category);
}

} // namespace

bool validateOptiFineAutoSource(const OptiFineAutoSource &source, const OptiFineBuild &build,
                                QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (!build.isValid()) return fail(i18n::text("opti.common.no_release_selected"));
    if (source.url.isEmpty() || !source.url.isValid())
        return fail(i18n::text("opti.install.source.error.invalid_url"));
    if (source.url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0)
        return fail(i18n::text("opti.install.source.error.https_required").arg(source.url.toString()));
    if (source.url.host().trimmed().isEmpty() || !source.url.userInfo().isEmpty())
        return fail(i18n::text("opti.install.source.error.invalid_host_or_userinfo"));
    const auto path = source.url.path();
    if (path.contains(QStringLiteral("..")) || path.contains(QStringLiteral("//")))
        return fail(i18n::text("opti.install.source.error.invalid_path").arg(source.url.toString()));
    // 只接受直接指向已确认官方文件名的地址。官方页面 adloadx/downloadx 与广告跳转
    // 地址都不以文件名结尾，因此不会被当成自动来源，也就不会绕过发布方的下载页。
    if (!path.endsWith('/' + build.fileName))
        return fail(i18n::text("opti.install.source.error.must_point_to_file")
                        .arg(build.fileName, source.url.toString()));
    const auto sha1 = source.sha1.trimmed().toLower();
    if (!isHexSha1(sha1))
        return fail(i18n::text("opti.install.source.error.invalid_sha1"));
    if (source.size <= 0)
        return fail(i18n::text("opti.install.source.error.missing_size"));
    // 自动获取的前提是来源得到发布方许可；代码无法核验许可本身，至少要求登记许可依据/发布方，
    // 让调用方与玩家都能看到这次自动下载的依据，而不是一个匿名地址。
    if (source.publisher.trimmed().isEmpty())
        return fail(i18n::text("opti.install.source.error.missing_publisher"));
    if (error) error->clear();
    return true;
}

bool inspectOptiFinePackage(const QString &packagePath, OptiFinePackage *package, QString *error)
{
    if (!package) return false;
    *package = OptiFinePackage{};
    auto fail = [package, error](const QString &message) {
        package->error = message;
        addIssue(&package->issues, message);
        if (error) *error = message;
        return false;
    };
    const QFileInfo info(packagePath);
    if (packagePath.trimmed().isEmpty() || !info.isFile())
        return fail(i18n::text("opti.install.package.error.not_found").arg(packagePath));
    package->path = info.absoluteFilePath();
    package->size = info.size();
    if (package->size <= 0)
        return fail(i18n::text("opti.install.package.error.empty").arg(package->path));
    if (package->size > kMaxPackageBytes)
        return fail(i18n::text("opti.install.package.error.too_large").arg(package->size));
    QString readError;
    package->sha1 = sha1OfFile(package->path, &readError);
    if (package->sha1.isEmpty()) return fail(readError);

    QStringList names;
    QString zipError;
    if (!listZipEntries(package->path, &names, &zipError, inspectLimits()))
        return fail(i18n::text("opti.install.package.error.unreadable_jar").arg(zipError));
    const QSet<QString> entries(names.begin(), names.end());

    QByteArray manifest;
    bool found = false;
    if (!readZipEntry(package->path, QStringLiteral("META-INF/MANIFEST.MF"), &manifest, &found,
                      &readError, inspectLimits())
        || !found) {
        return fail(i18n::text("opti.install.package.error.missing_manifest"));
    }
    QString mainClass;
    if (!manifestValue(manifest, QStringLiteral("Main-Class"), &mainClass) || mainClass.isEmpty())
        return fail(i18n::text("opti.install.package.error.missing_main_class"));
    package->manifestMainClass = mainClass;
    if (mainClass != QStringLiteral("optifine.InstallerFrame"))
        return fail(i18n::text("opti.install.package.error.unsupported_main_class")
                        .arg(mainClass));

    const QStringList required = {
        QStringLiteral("optifine/Installer.class"),
        QStringLiteral("optifine/InstallerFrame.class"),
        QStringLiteral("optifine/Patcher.class"),
        QStringLiteral("optifine/OptiFineTweaker.class"),
        QStringLiteral("launchwrapper-of.txt"),
        QStringLiteral("patch.cfg"),
    };
    for (const auto &name : required) {
        if (!entries.contains(name))
            return fail(i18n::text("opti.install.package.error.missing_entry").arg(name));
    }
    for (const auto &name : names) {
        if (name.startsWith(QStringLiteral("patch/")) && name.endsWith(QStringLiteral(".xdelta")))
            ++package->patchEntries;
    }
    if (package->patchEntries <= 0)
        return fail(i18n::text("opti.install.package.error.missing_patches"));

    QByteArray launchwrapperBody;
    found = false;
    if (!readZipEntry(package->path, QStringLiteral("launchwrapper-of.txt"), &launchwrapperBody,
                      &found, &readError, inspectLimits())
        || !found) {
        return fail(i18n::text("opti.install.package.error.unreadable_launchwrapper_version"));
    }
    const auto launchwrapper = QString::fromLatin1(launchwrapperBody).trimmed();
    static const QRegularExpression launchwrapperPattern(QStringLiteral("^[0-9]+(\\.[0-9]+)*$"));
    if (!launchwrapperPattern.match(launchwrapper).hasMatch())
        return fail(i18n::text("opti.install.package.error.invalid_launchwrapper_version").arg(launchwrapper));
    if (!entries.contains(QStringLiteral("launchwrapper-of-") + launchwrapper + QStringLiteral(".jar")))
        return fail(i18n::text("opti.install.package.error.missing_launchwrapper_jar").arg(launchwrapper));
    package->launchwrapperVersion = launchwrapper;

    // 官方 JAR 同时带有 Forge 模组入口：META-INF/mods.toml、ITransformationService
    // 服务声明与清单里的 TweakClass: optifine.OptiFineForgeTweaker。Forge 组合安装
    // 要确认这些条目确实存在；独立安装不依赖它们，所以缺失时不判失败。
    if (entries.contains(QStringLiteral("META-INF/mods.toml"))
        && entries.contains(QStringLiteral(
            "META-INF/services/cpw.mods.modlauncher.api.ITransformationService"))) {
        QByteArray modsToml;
        bool modsFound = false;
        if (readZipEntry(package->path, QStringLiteral("META-INF/mods.toml"), &modsToml,
                         &modsFound, &readError, inspectLimits())
            && modsFound) {
            const auto text = QString::fromUtf8(modsToml);
            static const QRegularExpression modLoaderPattern(
                QStringLiteral("modLoader\\s*=\\s*\"([^\"]+)\""));
            static const QRegularExpression modIdPattern(
                QStringLiteral("modId\\s*=\\s*\"optifine\""));
            QString tweak;
            const bool forgeTweak = manifestValue(manifest, QStringLiteral("TweakClass"), &tweak)
                && tweak == QStringLiteral("optifine.OptiFineForgeTweaker");
            const auto loaderMatch = modLoaderPattern.match(text);
            if (loaderMatch.hasMatch() && modIdPattern.match(text).hasMatch() && forgeTweak) {
                package->forgeMod = true;
                package->forgeModLoader = loaderMatch.captured(1);
            }
        }
    }

    QString version;
    QString versionError;
    if (!readOptiFineVersionFromJar(package->path, &version, &versionError))
        return fail(i18n::text("opti.install.package.error.unsupported_package").arg(versionError));
    QString game;
    QString build;
    if (!splitOptiFineVersion(version, &game, &build))
        return fail(i18n::text("opti.install.package.error.invalid_embedded_version").arg(version));
    package->optiFineVersion = version;
    package->gameVersion = game;
    package->build = build;
    package->fullId = game + QStringLiteral("-OptiFine_") + build;
    package->installerClass = QStringLiteral("optifine.Installer");
    package->supported = true;
    if (error) error->clear();
    return true;
}

bool optiFinePackageMatches(const OptiFinePackage &package, const OptiFineBuild &expected,
                            QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (!expected.isValid()) return fail(i18n::text("opti.common.no_release_selected"));
    if (!package.supported)
        return fail(package.error.isEmpty() ? i18n::text("opti.install.package.error.selected_unsupported")
                                            : package.error);
    if (package.gameVersion != expected.gameVersion) {
        return fail(i18n::text("opti.install.package.error.game_mismatch")
                        .arg(package.gameVersion, package.optiFineVersion, expected.gameVersion));
    }
    if (package.build != expected.build) {
        return fail(i18n::text("opti.install.package.error.build_mismatch")
                        .arg(package.build, expected.build));
    }
    if (package.fullId != expected.fullId())
        return fail(i18n::text("opti.install.package.error.version_id_mismatch")
                        .arg(package.fullId, expected.fullId()));
    if (error) error->clear();
    return true;
}

bool buildOptiFineInstallPlan(const OptiFinePlanRequest &request, OptiFineInstallPlan *plan,
                              QString *error)
{
    auto fail = [plan, error](const QString &message) {
        if (plan) {
            plan->error = message;
            plan->loaded = false;
        }
        if (error) *error = message;
        return false;
    };
    if (plan) *plan = OptiFineInstallPlan{};
    if (error) error->clear();
    if (!request.build.isValid())
        return fail(i18n::text("opti.common.no_release_selected"));
    if (request.gameRoot.trimmed().isEmpty())
        return fail(i18n::text("opti.common.no_game_dir"));

    const QDir root(QFileInfo(request.gameRoot).absoluteFilePath());
    const auto gameRoot = root.absolutePath();
    BaseFacts facts;
    QString baseError;
    if (!checkBaseVersion(gameRoot, request.build.gameVersion, &facts, &baseError))
        return fail(baseError);

    const auto autoSource = request.autoSource;
    const bool hasAuto = !autoSource.isEmpty();
    if (hasAuto) {
        QString sourceError;
        if (!validateOptiFineAutoSource(autoSource, request.build, &sourceError))
            return fail(sourceError);
    }

    OptiFineInstallPlan result;
    result.gameVersion = request.build.gameVersion;
    result.build = request.build;
    result.optiFineVersion = request.build.optiFineVersion();
    result.fullId = request.build.fullId();
    result.gameRoot = gameRoot;
    result.cacheDirectory = request.cacheDirectory.isEmpty()
        ? root.filePath(QStringLiteral(".launcher/cache"))
        : QFileInfo(request.cacheDirectory).absoluteFilePath();
    result.stagingDirectory = request.stagingRoot.isEmpty()
        ? defaultOptiFineStagingRoot(gameRoot, result.fullId)
        : QFileInfo(request.stagingRoot).absoluteFilePath();
    result.requiredJavaMajor = facts.javaMajor;
    result.javaComponent = facts.javaComponent;
    result.javaText = javaTextFor(facts.javaMajor, facts.javaComponent);
    result.officialDownloadsUrl = optiFineDownloadsUrl();
    result.autoSource = autoSource;
    result.automaticAvailable = hasAuto;

    if (hasAuto) {
        result.manualPackageRequired = false;
        result.packageBytes = autoSource.size;
        const auto cached = QDir(result.cacheDirectory).filePath(QStringLiteral("optifine/")
                                                                 + request.build.fileName);
        if (QFileInfo(cached).isFile()) {
            OptiFinePackage package;
            QString inspectError;
            if (inspectOptiFinePackage(cached, &package, &inspectError)
                && optiFinePackageMatches(package, request.build)
                && package.sha1 == autoSource.sha1.trimmed().toLower()
                && package.size == autoSource.size) {
                result.packageCached = true;
                result.packagePath = cached;
            } else {
                result.notes << i18n::text("opti.install.plan.note.cached_package_invalid");
            }
        }
        result.downloadBytes = result.packageCached ? 0 : autoSource.size;
        result.reusableBytes = facts.jsonBytes + facts.jarBytes
            + (result.packageCached ? autoSource.size : 0);
        result.totalBytes = facts.jsonBytes + facts.jarBytes + autoSource.size;
        result.guidance = i18n::text("opti.install.plan.guidance.auto_source")
            .arg(autoSource.publisher.trimmed().isEmpty() ? i18n::text("opti.common.registered_license_source")
                                                           : autoSource.publisher,
                 request.build.fileName);
    } else {
        result.manualPackageRequired = true;
        result.packageBytes = -1;
        result.downloadBytes = 0;
        result.reusableBytes = facts.jsonBytes + facts.jarBytes;
        result.totalBytes = facts.jsonBytes + facts.jarBytes;
        result.guidance = i18n::text("opti.install.plan.guidance.manual_source")
            .arg(optiFineDownloadsUrl().toString(), request.build.gameVersion,
                 request.build.fileName);
    }

    addCategory(&result.categories, i18n::source("opti.install.category.base_game_reuse"), 2,
                facts.jsonBytes + facts.jarBytes, 2, facts.jsonBytes + facts.jarBytes);
    addCategory(&result.categories, i18n::source("opti.install.category.package"), 1,
                hasAuto ? autoSource.size : 0, result.packageCached ? 1 : 0,
                result.packageCached ? autoSource.size : 0);
    addCategory(&result.categories, i18n::source("opti.install.category.artifacts"), 4, 0, 0, 0);

    result.notes << i18n::text("opti.install.plan.note.standalone");
    result.notes << i18n::text("opti.install.plan.note.base_reuse")
                        .arg(request.build.gameVersion)
                        .arg(facts.jsonPath);
    result.notes << i18n::text("opti.install.plan.note.java_requirement")
                        .arg(result.javaText);
    if (facts.javaFromHint)
        result.notes << i18n::text("opti.install.plan.note.java_from_hint")
                            .arg(request.build.gameVersion)
                            .arg(facts.javaMajor);
    result.notes << i18n::text("opti.install.plan.note.artifacts");
    if (hasAuto) {
        result.notes << i18n::text("opti.install.plan.note.auto_source")
                            .arg(autoSource.url.toString(), autoSource.sha1.trimmed().toLower())
                            .arg(autoSource.size);
        if (result.packageCached)
            result.notes << i18n::text("opti.install.plan.note.using_cached_package");
    } else {
        result.notes << i18n::text("opti.install.plan.note.no_auto_download");
    }
    result.loaded = true;
    if (plan) *plan = result;
    if (error) error->clear();
    return true;
}

QString optiFineIsolatedUserHome(const QString &stagingRoot)
{
#if defined(Q_OS_MACOS)
    return QDir(stagingRoot).filePath(QStringLiteral("home"));
#else
    return QDir(stagingRoot).absolutePath();
#endif
}

QString optiFineIsolatedMinecraftDirectory(const QString &stagingRoot)
{
#if defined(Q_OS_MACOS)
    return QDir(optiFineIsolatedUserHome(stagingRoot))
        .filePath(QStringLiteral("Library/Application Support/minecraft"));
#else
    // Linux 写 <user.home>/.minecraft；Windows 优先写 %APPDATA%/.minecraft（见 runner）。
    return QDir(optiFineIsolatedUserHome(stagingRoot)).filePath(QStringLiteral(".minecraft"));
#endif
}

QString defaultOptiFineStagingRoot(const QString &gameRoot, const QString &fullId)
{
    return QDir(gameRoot).filePath(QStringLiteral(".launcher/optifine-staging/") + fullId);
}

OptiFineInstallerRunner optiFineProcessRunner()
{
    return [](const OptiFineInstallerInvocation &invocation,
              const std::function<void(const QString &)> &phase) -> OptiFineInstallerRun {
        OptiFineInstallerRun run;
        QProcess process;
        process.setProgram(invocation.javaExecutable);
        process.setArguments(invocation.arguments);
        process.setWorkingDirectory(invocation.stagingRoot);
        auto environment = QProcessEnvironment::systemEnvironment();
        for (auto it = invocation.environment.constBegin(); it != invocation.environment.constEnd();
             ++it) {
            environment.insert(it.key(), it.value());
        }
        process.setProcessEnvironment(environment);
        process.setProcessChannelMode(QProcess::MergedChannels);
        if (phase) phase(i18n::text("opti.install.phase.running_installer"));
        process.start();
        if (!process.waitForStarted(15000)) {
            run.started = false;
            run.error = process.errorString();
            return run;
        }
        QByteArray output;
        QElapsedTimer timer;
        timer.start();
        while (process.state() != QProcess::NotRunning) {
            if (timer.elapsed() > kInstallerTimeoutMs) {
                process.kill();
                process.waitForFinished(5000);
                output += process.readAllStandardOutput();
                run.exitCode = -1;
                run.output = output.right(kOutputTailBytes);
                run.error = i18n::text("opti.install.process.error.timeout")
                                .arg(kInstallerTimeoutMs / 60000);
                return run;
            }
            process.waitForFinished(500);
            output += process.readAllStandardOutput();
            if (output.size() > 2 * kOutputTailBytes) output = output.right(kOutputTailBytes);
        }
        output += process.readAllStandardOutput();
        run.exitCode = process.exitCode();
        run.output = output.right(kOutputTailBytes);
        return run;
    };
}

bool resolveOptiFinePackage(const OptiFineInstallPlan &plan, const OptiFineInstallSetup &setup,
                            OptiFinePackageResolution *resolved, QString *error)
{
    auto fail = [resolved, error](const QString &message) {
        if (resolved) *resolved = OptiFinePackageResolution{};
        if (error) *error = message;
        return false;
    };
    if (!resolved) return fail(i18n::text("opti.install.error.no_resolution_output"));
    *resolved = OptiFinePackageResolution{};
    if (error) error->clear();
    if (!plan.loaded)
        return fail(plan.error.isEmpty() ? i18n::text("opti.common.plan_not_ready")
                                         : plan.error);
    if (!plan.build.isValid()) return fail(i18n::text("opti.install.error.plan_missing_release"));

    const auto localPath = setup.packagePath.trimmed();
    if (!localPath.isEmpty()) {
        const QFileInfo info(localPath);
        if (!info.isFile())
            return fail(i18n::text("opti.install.package.error.selected_not_found").arg(localPath));
        OptiFinePackage package;
        QString inspectError;
        if (!inspectOptiFinePackage(info.absoluteFilePath(), &package, &inspectError))
            return fail(i18n::text("opti.install.package.error.selected_unusable").arg(inspectError));
        QString matchError;
        if (!optiFinePackageMatches(package, plan.build, &matchError)) return fail(matchError);
        resolved->package = package;
        resolved->sourcePath = package.path;
        return true;
    }

    if (!plan.automaticAvailable)
        return fail(i18n::text("opti.install.package.error.not_obtained").arg(plan.guidance));

    const auto autoSource = plan.autoSource;
    QString sourceError;
    if (!validateOptiFineAutoSource(autoSource, plan.build, &sourceError)) return fail(sourceError);
    const auto cacheDirectory = plan.cacheDirectory.isEmpty()
        ? QDir(plan.gameRoot).filePath(QStringLiteral(".launcher/cache"))
        : plan.cacheDirectory;
    const auto cached = QDir(cacheDirectory).filePath(QStringLiteral("optifine/")
                                                     + plan.build.fileName);
    if (QFileInfo(cached).isFile()) {
        OptiFinePackage cachedPackage;
        QString inspectError;
        if (inspectOptiFinePackage(cached, &cachedPackage, &inspectError)
            && optiFinePackageMatches(cachedPackage, plan.build)
            && cachedPackage.sha1 == autoSource.sha1.trimmed().toLower()
            && cachedPackage.size == autoSource.size) {
            resolved->package = cachedPackage;
            resolved->sourcePath = cachedPackage.path;
            resolved->reused = true;
            return true;
        }
    }
    if (!setup.download)
        return fail(i18n::text("opti.install.download.error.not_configured"));
    DownloadItem item;
    item.relativePath = QStringLiteral("optifine/") + plan.build.fileName;
    item.url = autoSource.url;
    item.sha1 = autoSource.sha1.trimmed().toLower();
    item.size = autoSource.size;
    item.category = i18n::source("opti.install.category.package");
    item.label = i18n::text("opti.install.download.package_label").arg(plan.build.build);
    DownloadOptions options;
    options.concurrency = 1;
    options.retries = 2;
    options.allowSourceSwitch = false; // 只使用登记的许可来源，不换到别处
    const auto progress = setup.progress;
    const auto downloads = downloadFiles(
        {item}, cacheDirectory, setup.download, DownloadSource::Official,
        [progress](const DownloadProgress &state) {
            if (!progress) return;
            progress(i18n::text("opti.install.phase.downloading_package")
                         .arg(state.completed)
                         .arg(state.total));
        },
        options);
    resolved->issues = downloads.failures;
    if (!downloads.ok()) {
        return fail(i18n::text("opti.install.download.error.failed")
                        .arg(downloads.error.isEmpty()
                                 ? downloads.failures.join(i18n::text("opti.install.separator.semicolon"))
                                 : downloads.error));
    }
    if (!fileMatches(cached, autoSource.sha1.trimmed().toLower(), autoSource.size))
        return fail(i18n::text("opti.install.package.error.download_checksum_failed"));
    OptiFinePackage package;
    QString inspectError;
    if (!inspectOptiFinePackage(cached, &package, &inspectError))
        return fail(i18n::text("opti.install.package.error.auto_package_invalid").arg(inspectError));
    QString matchError;
    if (!optiFinePackageMatches(package, plan.build, &matchError)) return fail(matchError);
    resolved->package = package;
    resolved->sourcePath = package.path;
    resolved->downloaded = true;
    return true;
}

bool cacheOptiFinePackage(const QString &sourceJar, const QString &sha1, qint64 size,
                          const QString &cacheDirectory, const QString &fileName,
                          QString *cachedPath, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (!safeId(fileName) || fileName.contains('/'))
        return fail(i18n::text("opti.install.package.error.unsafe_filename").arg(fileName));
    const QFileInfo source(sourceJar);
    if (!source.isFile()) return fail(i18n::text("opti.install.package.error.verified_package_not_found").arg(sourceJar));
    if (!isHexSha1(sha1) || size <= 0) return fail(i18n::text("opti.install.package.error.missing_checksum"));
    const auto cacheRoot = cacheDirectory.trimmed().isEmpty()
        ? QString()
        : QFileInfo(cacheDirectory).absoluteFilePath();
    if (cacheRoot.isEmpty()) return fail(i18n::text("opti.install.package.error.no_cache_directory"));
    const auto target = QDir(cacheRoot).filePath(QStringLiteral("optifine/") + fileName);
    if (fileMatches(target, sha1, size) && source.absoluteFilePath() == QFileInfo(target).absoluteFilePath()) {
        if (cachedPath) *cachedPath = QFileInfo(target).absoluteFilePath();
        if (error) error->clear();
        return true;
    }
    QString writeError;
    if (!QDir().mkpath(QFileInfo(target).absolutePath()))
        return fail(i18n::text("opti.install.package.error.cache_mkdir").arg(QFileInfo(target).absolutePath()));
    if (!copyFile(source.absoluteFilePath(), target, &writeError)) return fail(writeError);
    if (!fileMatches(target, sha1, size))
        return fail(i18n::text("opti.install.package.error.cached_content_mismatch"));
    if (cachedPath) *cachedPath = QFileInfo(target).absoluteFilePath();
    if (error) error->clear();
    return true;
}

bool placeOptiFineMod(const QString &sourceJar, const QString &sha1, qint64 size,
                      const QString &modsDirectory, const QString &fileName,
                      QString *placedPath, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (!safeId(fileName) || fileName.contains('/'))
        return fail(i18n::text("opti.install.package.error.unsafe_filename").arg(fileName));
    if (!isHexSha1(sha1) || size <= 0) return fail(i18n::text("opti.install.package.error.missing_checksum"));
    const QFileInfo source(sourceJar);
    if (!source.isFile()) return fail(i18n::text("opti.install.package.error.verified_package_not_found").arg(sourceJar));
    if (!fileMatches(source.absoluteFilePath(), sha1, size))
        return fail(i18n::text("opti.install.mod.error.source_changed"));
    if (modsDirectory.trimmed().isEmpty()) return fail(i18n::text("opti.install.mod.error.no_mods_directory"));
    const auto mods = QFileInfo(modsDirectory).absoluteFilePath();
    const auto target = QDir(mods).filePath(fileName);

    // 写入前保护现有实例：不覆盖不同内容的同名文件，也不在同一模组目录里再放
    // 第二个 OptiFine 安装包（Forge 会同时加载它们，等于引入未说明的冲突）。
    const QDir modsDir(mods);
    if (modsDir.exists()) {
        const auto existing = modsDir.entryList(QDir::Files | QDir::Hidden);
        for (const auto &name : existing) {
            const bool isOptiFine = name.startsWith(QStringLiteral("OptiFine"), Qt::CaseInsensitive)
                && name.endsWith(QStringLiteral(".jar"), Qt::CaseInsensitive);
            // 先看有没有另一个 OptiFine 安装包：即使目标文件本身已存在且一致，
            // 也不能在已有第二个 OptiFine 的实例上继续追加。
            if (isOptiFine && name != fileName)
                return fail(i18n::text("opti.install.mod.error.another_package_exists").arg(name));
        }
        for (const auto &name : existing) {
            if (name != fileName) continue;
            if (fileMatches(target, sha1, size)) {
                if (placedPath) *placedPath = target;
                if (error) error->clear();
                return true;
            }
            return fail(i18n::text("opti.install.mod.error.different_content").arg(name));
        }
    }

    QString writeError;
    if (!QDir().mkpath(mods))
        return fail(i18n::text("opti.install.mod.error.mkdir").arg(mods));
    // 先写到同目录临时文件并核对，再一次性改名；中途失败不留下半成品 jar。
    const auto temp = QDir(mods).filePath(QStringLiteral(".optifine-") + fileName
                                          + QStringLiteral(".part"));
    QFile::remove(temp);
    if (!copyFile(source.absoluteFilePath(), temp, &writeError)) return fail(writeError);
    if (!fileMatches(temp, sha1, size)) {
        QFile::remove(temp);
        return fail(i18n::text("opti.install.mod.error.write_checksum_failed"));
    }
    if (QFileInfo::exists(target)) {
        QFile::remove(temp);
        return fail(i18n::text("opti.install.mod.error.different_content_short").arg(fileName));
    }
    if (!QFile::rename(temp, target)) {
        QFile::remove(temp);
        return fail(i18n::text("opti.install.mod.error.place_failed").arg(target));
    }
    if (!fileMatches(target, sha1, size)) {
        QFile::remove(target);
        return fail(i18n::text("opti.install.mod.error.placed_checksum_failed"));
    }
    if (placedPath) *placedPath = target;
    if (error) error->clear();
    return true;
}

bool installOptiFineForForge(const OptiFineForgeInstallRequest &request,
                             OptiFineForgeInstallResult *result, QString *error)
{
    auto fail = [result, error](const QString &message) {
        if (result) {
            result->ok = false;
            result->error = message;
        }
        if (error) *error = message;
        return false;
    };
    if (!result) {
        OptiFineForgeInstallResult local;
        return installOptiFineForForge(request, &local, error);
    }
    *result = OptiFineForgeInstallResult{};
    if (error) error->clear();
    result->gameVersion = request.build.gameVersion;
    result->build = request.build.build;
    result->fullId = request.build.fullId();
    const auto family = request.loaderName.trimmed().isEmpty() ? QStringLiteral("Forge")
                                                               : request.loaderName.trimmed();

    if (!request.build.isValid()) return fail(i18n::text("opti.common.no_release_selected"));
    if (request.gameRoot.trimmed().isEmpty())
        return fail(i18n::text("opti.common.no_game_dir"));
    if (request.javaExecutable.trimmed().isEmpty())
        return fail(i18n::text("opti.install.combo.error.java_required")
                        .arg(family));

    // 清单同时核对原版 1.20.1、Java 要求与取得方式；此时不写游戏文件、不运行安装器。
    OptiFinePlanRequest planRequest;
    planRequest.gameRoot = request.gameRoot;
    planRequest.build = request.build;
    planRequest.autoSource = request.autoSource;
    planRequest.cacheDirectory = request.cacheDirectory;
    OptiFineInstallPlan plan;
    QString planError;
    if (!buildOptiFineInstallPlan(planRequest, &plan, &planError)) return fail(planError);

    const auto fileName = QStringLiteral("OptiFine-") + request.build.gameVersion
        + QLatin1Char('_') + request.build.build + QStringLiteral(".jar");
    // 先看实例模组目录：已有另一个 OptiFine 模组时在运行安装器、写入任何文件前停止。
    if (!request.modsDirectory.trimmed().isEmpty()) {
        const QDir modsDir(QFileInfo(request.modsDirectory).absoluteFilePath());
        if (modsDir.exists()) {
            for (const auto &name : modsDir.entryList(QDir::Files | QDir::Hidden)) {
                const bool isOptiFine = name.startsWith(QStringLiteral("OptiFine"), Qt::CaseInsensitive)
                    && name.endsWith(QStringLiteral(".jar"), Qt::CaseInsensitive);
                if (isOptiFine && name != fileName)
                    return fail(i18n::text("opti.install.combo.error.another_package_exists").arg(name));
            }
        }
    }

    // 已通过核对的 OptiFine 独立安装（版本目录、复制的客户端、OptiFine 库与 launchwrapper）
    // 直接复用：官方安装器每次生成的库字节（时间戳/条目顺序）可能不同，重跑会与共享库的
    // 内容保护冲突；玩家已选了新的本地包时仍先核对它。
    bool reuseReady = optiFineProfileReady(plan.gameRoot, plan.fullId, nullptr, nullptr);
    if (reuseReady && !request.packagePath.trimmed().isEmpty()) {
        const QFileInfo info(request.packagePath.trimmed());
        OptiFinePackage package;
        QString inspectError;
        if (!info.isFile()
            || !inspectOptiFinePackage(info.absoluteFilePath(), &package, &inspectError)
            || !optiFinePackageMatches(package, request.build, &inspectError))
            reuseReady = false;  // 选错文件时走常规路径，由它说明原因并拒绝
    }
    if (reuseReady) {
        result->reusedPackage = true;
        result->versionDirectory = QDir(plan.gameRoot).filePath(
            QStringLiteral("versions/") + plan.fullId);
        result->notes = plan.notes;
        result->notes << i18n::text("opti.install.combo.note.reuse_standalone")
                             .arg(request.build.build);
    } else {
        OptiFineInstallSetup setup;
        setup.javaExecutable = request.javaExecutable;
        setup.packagePath = request.packagePath;
        setup.download = request.download;
        setup.runInstaller = request.runInstaller;
        setup.progress = request.progress;
        OptiFinePackageResolution resolved;
        QString resolveError;
        if (!resolveOptiFinePackage(plan, setup, &resolved, &resolveError)) {
            result->issues = resolved.issues;
            result->notes = plan.notes;
            return fail(resolveError);
        }
        result->installerPackagePath = resolved.package.path;
        result->installerPackageSha1 = resolved.package.sha1;
        if (request.progress)
            request.progress(i18n::text("opti.install.phase.checking_combo_package")
                                 .arg(family));
        if (!resolved.package.forgeMod) {
            return fail(i18n::text("opti.install.combo.error.not_forge_compatible"));
        }

        // 运行官方安装器（隔离目录）：它生成独立的 OptiFine 版本目录与已打补丁的 OptiFine 库。
        // 组合启动实际交给 Forge 的是这份 OptiFine 库，而不是下载到的安装器包。
        if (request.progress)
            request.progress(i18n::text("opti.install.phase.generating_combo_library")
                                 .arg(family));
        OptiFineInstallResult installed;
        QString installError;
        if (!installOptiFine(plan, setup, &installed, &installError)) {
            result->issues = installed.issues;
            result->notes = plan.notes;
            result->notes << installed.notes;
            return fail(installError);
        }
        result->downloaded = installed.downloaded;
        result->reusedPackage = installed.reusedPackage;
        result->versionDirectory = installed.versionDirectory;
        result->notes = plan.notes;
        result->notes << installed.notes;
    }

    const auto libraryPath = QDir(plan.gameRoot).filePath(
        QStringLiteral("libraries/") + optiFineLibraryPath(request.build.gameVersion, request.build.build));
    const QFileInfo libraryInfo(libraryPath);
    if (!libraryInfo.isFile()) {
        result->notes << i18n::text("opti.install.combo.note.version_directory").arg(result->versionDirectory);
        return fail(i18n::text("opti.install.combo.error.library_missing").arg(libraryPath));
    }
    QString readError;
    const auto librarySha1 = sha1OfFile(libraryPath, &readError);
    if (librarySha1.isEmpty()) return fail(readError);
    const auto libraryBytes = libraryInfo.size();
    QString libraryVersion;
    QString versionError;
    if (!readOptiFineVersionFromJar(libraryPath, &libraryVersion, &versionError))
        return fail(i18n::text("opti.install.error.library_version_unconfirmed").arg(versionError));
    if (libraryVersion != request.build.optiFineVersion())
        return fail(i18n::text("opti.install.error.library_version_mismatch")
                        .arg(libraryVersion, request.build.optiFineVersion()));
    // 组合加载依赖 OptiFine 库里的 Forge 入口与已补丁类；缺任何一项都不算可用的组合。
    for (const auto &name : {QStringLiteral("optifine/OptiFineForgeTweaker.class"),
                             QStringLiteral("META-INF/mods.toml"),
                             QStringLiteral("META-INF/services/cpw.mods.modlauncher.api."
                                            "ITransformationService")}) {
        QByteArray body;
        bool found = false;
        if (!readZipEntry(libraryPath, name, &body, &found, &readError, inspectLimits())
            || !found) {
            return fail(i18n::text("opti.install.combo.error.library_missing_entry").arg(family, name));
        }
    }
    result->libraryPath = libraryPath;

    if (request.progress)
        request.progress(i18n::text("opti.install.phase.caching_combo_mod").arg(family));
    QString cached;
    QString cacheError;
    if (!cacheOptiFinePackage(libraryPath, librarySha1, libraryBytes, plan.cacheDirectory,
                              fileName, &cached, &cacheError))
        return fail(cacheError);
    result->packagePath = cached;
    result->packageSha1 = librarySha1;
    result->packageBytes = libraryBytes;
    result->fileName = fileName;
    result->notes << i18n::text("opti.install.combo.note.library_summary")
                         .arg(family, fileName, librarySha1, QString::number(libraryBytes), family);
    result->notes << i18n::text("opti.install.combo.note.why_not_direct_mod");
    result->generatedFiles << libraryPath;
    if (request.modsDirectory.trimmed().isEmpty()) {
        result->placed = false;
        result->modPath = cached;
        result->notes << i18n::text("opti.install.combo.note.deferred_mod_placement");
        result->ok = true;
        if (error) error->clear();
        return true;
    }
    if (request.progress)
        request.progress(i18n::text("opti.install.phase.placing_mod"));
    QString placed;
    QString placeError;
    if (!placeOptiFineMod(cached, librarySha1, libraryBytes, request.modsDirectory, fileName,
                          &placed, &placeError)) {
        result->notes << placeError;
        return fail(placeError);
    }
    result->placed = true;
    result->modPath = placed;
    result->generatedFiles << placed;
    result->notes << i18n::text("opti.install.combo.note.mod_placed")
                         .arg(QDir::toNativeSeparators(placed));
    result->ok = true;
    if (error) error->clear();
    return true;
}

bool installOptiFine(const OptiFineInstallPlan &plan, const OptiFineInstallSetup &setup,
                     OptiFineInstallResult *result, QString *error)
{
    auto fail = [result, error](const QString &message) {
        if (result) {
            result->ok = false;
            result->error = message;
        }
        if (error) *error = message;
        return false;
    };
    if (!result) {
        OptiFineInstallResult local;
        return installOptiFine(plan, setup, &local, error);
    }
    *result = OptiFineInstallResult{};
    if (error) error->clear();
    result->gameVersion = plan.gameVersion;
    result->optiFineVersion = plan.optiFineVersion;
    result->fullId = plan.fullId;
    result->stagingDirectory = plan.stagingDirectory;

    if (!plan.loaded) return fail(plan.error.isEmpty() ? i18n::text("opti.common.plan_not_ready")
                                                       : plan.error);
    if (!plan.build.isValid() || plan.gameRoot.isEmpty() || !safeProfileId(plan.fullId))
        return fail(i18n::text("opti.install.error.plan_incomplete"));
    if (plan.fullId != plan.build.fullId() || plan.optiFineVersion != plan.build.optiFineVersion())
        return fail(i18n::text("opti.install.error.plan_version_mismatch"));

    // 安装前重新核对原版与 Java：清单确认后环境可能已经变化，不能沿用旧结论。
    BaseFacts facts;
    QString baseError;
    if (!checkBaseVersion(plan.gameRoot, plan.gameVersion, &facts, &baseError))
        return fail(baseError);
    if (facts.javaMajor != plan.requiredJavaMajor
        || facts.javaComponent != plan.javaComponent) {
        return fail(i18n::text("opti.install.error.java_requirement_changed")
                        .arg(plan.gameVersion));
    }

    QString javaError;
    const auto java = inspectJava(setup.javaExecutable, &javaError);
    if (!java.isValid())
        return fail(i18n::text("opti.install.error.java_runtime_unusable")
                        .arg(setup.javaExecutable, javaError.isEmpty() ? i18n::text("opti.install.java.unrecognized")
                                                                       : javaError));
    if (!javaSatisfies(java, plan.requiredJavaMajor)) {
        return fail(i18n::text("opti.install.error.java_version_insufficient")
                        .arg(plan.build.build, plan.gameVersion)
                        .arg(plan.requiredJavaMajor)
                        .arg(java.major));
    }
    // inspectJava 既接受可执行文件也接受运行时目录；运行安装器要的是其中的可执行文件。
    const auto javaExecutable = java.executable.isEmpty()
        ? QFileInfo(setup.javaExecutable).absoluteFilePath()
        : java.executable;

    // 解析本次要使用的原始官方安装包：玩家选择的本地文件优先，否则只使用清单登记的许可来源。
    OptiFinePackageResolution packageResolution;
    QString resolutionError;
    if (!resolveOptiFinePackage(plan, setup, &packageResolution, &resolutionError)) {
        result->issues = packageResolution.issues;
        return fail(resolutionError);
    }
    const auto package = packageResolution.package;
    const auto stagedSourcePath = packageResolution.sourcePath;
    result->packagePath = package.path;
    result->packageSha1 = package.sha1;
    result->packageBytes = package.size;
    result->downloaded = packageResolution.downloaded;
    result->reusedPackage = packageResolution.reused;
    result->issues = packageResolution.issues;

    if (stagedSourcePath.isEmpty() || !QFileInfo(stagedSourcePath).isFile())
        return fail(i18n::text("opti.install.error.package_missing_after_resolve"));

    const auto gameRoot = plan.gameRoot;
    const QDir root(gameRoot);
    const auto staging = plan.stagingDirectory;
    if (staging.isEmpty()) return fail(i18n::text("opti.install.error.no_staging_directory"));
    if (QFileInfo(staging).exists() && !QDir(staging).removeRecursively())
        return fail(i18n::text("opti.install.error.clean_staging_failed").arg(staging));
    QString writeError;
    if (!QDir().mkpath(staging)) return fail(i18n::text("opti.install.error.mkdir_staging").arg(staging));

    struct StagingCleanup {
        QString path;
        ~StagingCleanup()
        {
            if (path.isEmpty()) return;
            const auto parent = QFileInfo(path).absolutePath();
            QDir(path).removeRecursively();
            if (QDir(parent).isEmpty()) QDir().rmdir(parent);
        }
    } cleanup;
    cleanup.path = staging;

    // 1) 把原始官方安装包放进隔离目录，之后的安装器只运行这份暂存副本。
    const auto stagedPackage = QDir(staging).filePath(QStringLiteral("package/")
                                                      + plan.build.fileName);
    if (!copyFile(stagedSourcePath, stagedPackage, &writeError)) return fail(writeError);
    if (!fileMatches(stagedPackage, package.sha1, package.size))
        return fail(i18n::text("opti.install.error.staged_package_mismatch"));

    // 2) 在隔离目录里准备原版与启动器配置标记；官方安装器只会写这里。
    const auto userHome = optiFineIsolatedUserHome(staging);
    const auto minecraftDir = optiFineIsolatedMinecraftDirectory(staging);
    const auto stagedBaseDir = QDir(minecraftDir).filePath(QStringLiteral("versions/")
                                                           + plan.gameVersion);
    const auto stagedBaseJson = QDir(stagedBaseDir).filePath(plan.gameVersion
                                                             + QStringLiteral(".json"));
    const auto stagedBaseJar = QDir(stagedBaseDir).filePath(plan.gameVersion
                                                            + QStringLiteral(".jar"));
    if (!copyFile(facts.jsonPath, stagedBaseJson, &writeError)) return fail(writeError);
    if (!copyFile(facts.jarPath, stagedBaseJar, &writeError)) return fail(writeError);
    if (!fileMatches(stagedBaseJson, facts.jsonSha1, facts.jsonBytes))
        return fail(i18n::text("opti.install.error.staged_base_json_mismatch"));
    if (!fileMatches(stagedBaseJar, facts.clientSha1, facts.clientSize))
        return fail(i18n::text("opti.install.error.staged_base_jar_mismatch"));
    if (!writeFile(QDir(minecraftDir).filePath(QStringLiteral("launcher_profiles.json")),
                   QByteArrayLiteral("{\"profiles\":{},\"settings\":{},\"version\":3}\n"),
                   &writeError))
        return fail(writeError);
    if (!QDir().mkpath(QDir(minecraftDir).filePath(QStringLiteral("libraries"))))
        return fail(i18n::text("opti.install.error.mkdir_isolated_libraries"));

    // 3) 用官方安装包自带的 optifine.Installer 无界面安装。官方安装器不接受目标目录
    // 参数，只按 user.home / APPDATA 定位 .minecraft；因此把它指向隔离目录。
    OptiFineInstallerInvocation invocation;
    invocation.javaExecutable = javaExecutable;
    invocation.packagePath = stagedPackage;
    invocation.stagingRoot = staging;
    invocation.userHome = userHome;
    invocation.minecraftDirectory = minecraftDir;
    invocation.arguments << QStringLiteral("-Djava.awt.headless=true")
                         << QStringLiteral("-Duser.home=") + userHome
                         << QStringLiteral("-cp") << stagedPackage << package.installerClass;
    invocation.environment.insert(QStringLiteral("APPDATA"), staging);
    const auto runner = setup.runInstaller ? setup.runInstaller : optiFineProcessRunner();
    const auto executed = runner(invocation, setup.progress ? setup.progress
                                                             : [](const QString &) {});
    result->installerExitCode = executed.exitCode;
    result->installerOutput = executed.output.right(kOutputTailBytes);
    if (!executed.started) {
        return fail(i18n::text("opti.install.process.error.start_failed")
                        .arg(executed.error.isEmpty() ? i18n::text("opti.install.process.error.not_started") : executed.error));
    }
    if (!executed.error.isEmpty()) {
        return fail(i18n::text("opti.install.process.error.incomplete").arg(executed.error));
    }
    if (executed.exitCode != 0) {
        const auto detail = tailText(executed.output, kErrorTailBytes);
        return fail(i18n::text("opti.install.process.error.exit_code")
                        .arg(executed.exitCode)
                        .arg(detail.isEmpty() ? i18n::text("opti.install.process.no_output") : detail));
    }

    // 4) 核对暂存目录里的全部产物；官方安装器在缺少原版或配置时可能以 0 退出，
    // 所以不能只看退出码，必须确认版本目录与库完整且版本一致。
    const auto versionsRoot = QDir(minecraftDir).filePath(QStringLiteral("versions"));
    const auto librariesRoot = QDir(minecraftDir).filePath(QStringLiteral("libraries"));
    const auto expectedId = plan.fullId;
    const auto versionDirs = QDir(versionsRoot).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    QStringList unexpected;
    for (const auto &name : versionDirs) {
        if (name != plan.gameVersion && name != expectedId) unexpected << name;
    }
    if (!versionDirs.contains(expectedId)) {
        return fail(i18n::text("opti.install.process.error.missing_version_directory")
                        .arg(expectedId, plan.gameVersion,
                             tailText(executed.output, kErrorTailBytes)));
    }
    if (!unexpected.isEmpty()) {
        return fail(i18n::text("opti.install.process.error.unexpected_version_directory")
                        .arg(unexpected.join(i18n::text("opti.install.separator.list"))));
    }
    QStringList issues;
    verifyOptiFineArtifacts(versionsRoot, librariesRoot, expectedId, &issues);
    if (!issues.isEmpty()) {
        result->issues = issues;
        return fail(i18n::text("opti.install.process.error.artifacts_incomplete")
                        .arg(issues.join(i18n::text("opti.install.separator.semicolon"))));
    }
    const auto stagedProfileJar = QDir(versionsRoot).filePath(expectedId + '/' + expectedId
                                                             + QStringLiteral(".jar"));
    if (!fileMatches(stagedProfileJar, facts.clientSha1, facts.clientSize)) {
        return fail(i18n::text("opti.install.publish.error.client_mismatch"));
    }

    // 5) 发布：只发布核对过的版本文件与两个库；共享库已有不同内容时在任何写入前停止。
    const auto optifineRel = optiFineLibraryPath(plan.gameVersion, plan.build.build);
    const auto launchwrapperRel = launchwrapperLibraryPath(package.launchwrapperVersion);
    struct PublishFile {
        QString source;
        QString relative;
        bool shared;
    };
    const QVector<PublishFile> files = {
        {QDir(versionsRoot).filePath(expectedId + '/' + expectedId + QStringLiteral(".json")),
         QStringLiteral("versions/") + expectedId + '/' + expectedId + QStringLiteral(".json"), false},
        {stagedProfileJar,
         QStringLiteral("versions/") + expectedId + '/' + expectedId + QStringLiteral(".jar"), false},
        {QDir(librariesRoot).filePath(optifineRel), QStringLiteral("libraries/") + optifineRel, true},
        {QDir(librariesRoot).filePath(launchwrapperRel),
         QStringLiteral("libraries/") + launchwrapperRel, true},
    };
    for (const auto &file : files) {
        if (!QFileInfo(file.source).isFile())
            return fail(i18n::text("opti.install.publish.error.missing_artifact").arg(file.relative));
    }
    for (const auto &file : files) {
        if (!file.shared) continue;
        const auto target = root.filePath(file.relative);
        if (!QFileInfo(target).isFile()) continue;
        const auto sourceSha1 = sha1OfFile(file.source, &writeError);
        if (sourceSha1.isEmpty()) return fail(writeError);
        if (!fileMatches(target, sourceSha1, QFileInfo(file.source).size())) {
            return fail(i18n::text("opti.install.publish.error.shared_library_conflict").arg(file.relative));
        }
    }

    const auto markerDir = root.filePath(QStringLiteral(".launcher/optifine"));
    const auto marker = QDir(markerDir).filePath(expectedId + QStringLiteral(".promoting"));
    if (!writeFile(marker, QByteArray::number(QDateTime::currentMSecsSinceEpoch()), &writeError))
        return fail(writeError);
    const auto targetVersionDir = root.filePath(QStringLiteral("versions/") + expectedId);
    auto backup = QString();
    bool backedUp = false;
    if (QFileInfo(targetVersionDir).exists()) {
        backup = QDir(markerDir).filePath(expectedId + QStringLiteral(".old-")
                                          + QString::number(QDateTime::currentMSecsSinceEpoch()));
        if (!QDir().rename(targetVersionDir, backup)) {
            QFile::remove(marker);
            return fail(i18n::text("opti.install.publish.error.replace_version_directory").arg(targetVersionDir));
        }
        backedUp = true;
    }
    QStringList moved;
    auto failRollback = [&](const QString &message) {
        if (!backedUp) QDir(targetVersionDir).removeRecursively();
        for (const auto &relative : moved) QFile::remove(root.filePath(relative));
        if (backedUp && QFileInfo(backup).exists()) {
            QDir(targetVersionDir).removeRecursively();
            if (QDir().rename(backup, targetVersionDir)) backup.clear();
            else return fail(message + i18n::text("opti.install.publish.error.rollback_restore_failed"));
        }
        QFile::remove(marker);
        return fail(message);
    };
    for (const auto &file : files) {
        const auto target = root.filePath(file.relative);
        const auto sourceSha1 = sha1OfFile(file.source, &writeError);
        if (sourceSha1.isEmpty()) return failRollback(writeError);
        if (QFileInfo(target).isFile()) {
            if (!fileMatches(target, sourceSha1, QFileInfo(file.source).size()))
                return failRollback(i18n::text("opti.install.publish.error.target_content_changed").arg(file.relative));
            continue; // 内容一致，直接复用已有文件
        }
        if (!QDir().mkpath(QFileInfo(target).absolutePath()))
            return failRollback(i18n::text("opti.install.error.mkdir").arg(QFileInfo(target).absolutePath()));
        if (!QFile::rename(file.source, target)) {
            // 跨设备时退回到复制；失败则不留下半成品。
            if (!QFile::copy(file.source, target)) {
                QFile::remove(target);
                return failRollback(i18n::text("opti.install.publish.error.publish_failed").arg(file.relative));
            }
            QFile::remove(file.source);
        }
        moved << file.relative;
    }
    if (!backup.isEmpty()) QDir(backup).removeRecursively();
    QFile::remove(marker);
    if (QDir(markerDir).isEmpty()) QDir().rmdir(markerDir);
    const auto stagingParent = QFileInfo(staging).absolutePath();
    cleanup.path.clear();
    QDir(staging).removeRecursively();
    if (QDir(stagingParent).isEmpty()) QDir().rmdir(stagingParent);

    result->versionDirectory = targetVersionDir;
    result->generatedFiles = {
        QStringLiteral("versions/") + expectedId + '/' + expectedId + QStringLiteral(".json"),
        QStringLiteral("versions/") + expectedId + '/' + expectedId + QStringLiteral(".jar"),
        QStringLiteral("libraries/") + optifineRel,
        QStringLiteral("libraries/") + launchwrapperRel,
    };
    const bool fromLocal = !setup.packagePath.trimmed().isEmpty();
    result->notes << i18n::text("opti.install.note.installed")
                         .arg(plan.build.build, plan.optiFineVersion, expectedId);
    if (fromLocal) {
        result->notes << i18n::text("opti.install.note.local_package")
                             .arg(package.sha1)
                             .arg(package.size);
    } else {
        result->notes << i18n::text("opti.install.note.licensed_source_package")
                             .arg(plan.autoSource.publisher.trimmed().isEmpty()
                                      ? i18n::text("opti.common.registered_license_source")
                                      : plan.autoSource.publisher,
                                  plan.autoSource.url.toString(), package.sha1);
    }
    result->notes << i18n::text("opti.install.note.isolated_publish")
                         .arg(staging, gameRoot);
    result->notes << i18n::text("opti.install.note.standalone_no_loader");
    result->ok = true;
    if (error) error->clear();
    return true;
}

bool optiFineProfileReady(const QString &gameRoot, const QString &fullId, QStringList *issues,
                          QString *error)
{
    if (issues) issues->clear();
    if (error) error->clear();
    auto bad = [issues, error](const QString &message) {
        if (issues && !issues->contains(message)) issues->append(message);
        if (error) *error = message;
        return false;
    };
    if (gameRoot.trimmed().isEmpty()) return bad(i18n::text("opti.install.error.no_game_root"));
    QString build;
    const auto game = gameFromFullId(fullId, &build);
    if (game.isEmpty() || !safeProfileId(fullId))
        return bad(i18n::text("opti.common.invalid_version_id").arg(fullId));
    const QDir root(QFileInfo(gameRoot).absoluteFilePath());
    const auto marker = root.filePath(QStringLiteral(".launcher/optifine/") + fullId
                                      + QStringLiteral(".promoting"));
    if (QFileInfo::exists(marker))
        return bad(i18n::text("opti.install.error.interrupted_install"));
    QStringList found;
    const auto baseJson = root.filePath(QStringLiteral("versions/") + game + '/' + game
                                        + QStringLiteral(".json"));
    const auto baseJar = root.filePath(QStringLiteral("versions/") + game + '/' + game
                                       + QStringLiteral(".jar"));
    if (!QFileInfo(baseJson).isFile())
        addIssue(&found, i18n::text("opti.install.profile.missing_base_json").arg(game));
    if (!QFileInfo(baseJar).isFile())
        addIssue(&found, i18n::text("opti.install.profile.missing_base_jar").arg(game));
    verifyOptiFineArtifacts(root.filePath(QStringLiteral("versions")),
                            root.filePath(QStringLiteral("libraries")), fullId, &found);
    if (issues) *issues = found;
    if (!found.isEmpty()) {
        if (error) *error = found.first();
        return false;
    }
    return true;
}
