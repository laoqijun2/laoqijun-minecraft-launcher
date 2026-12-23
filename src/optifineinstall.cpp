#include "optifineinstall.h"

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
        if (error) *error = QStringLiteral("无法读取 %1").arg(path);
        return {};
    }
    QCryptographicHash digest(QCryptographicHash::Sha1);
    if (!digest.addData(&file)) {
        if (error) *error = QStringLiteral("读取失败 %1").arg(path);
        return {};
    }
    return QString::fromLatin1(digest.result().toHex());
}

bool writeFile(const QString &path, const QByteArray &body, QString *error)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        *error = QStringLiteral("无法建立目录 %1").arg(QFileInfo(path).absolutePath());
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(body) != body.size() || !file.commit()) {
        *error = QStringLiteral("无法写入 %1：%2").arg(path, file.errorString());
        return false;
    }
    return true;
}

bool copyFile(const QString &source, const QString &target, QString *error)
{
    if (!QDir().mkpath(QFileInfo(target).absolutePath())) {
        *error = QStringLiteral("无法建立目录 %1").arg(QFileInfo(target).absolutePath());
        return false;
    }
    QFile::remove(target);
    if (!QFile::copy(source, target)) {
        *error = QStringLiteral("无法复制 %1 到 %2").arg(source, target);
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
            *error = QStringLiteral("无法读取 %1 中的 %2：%3").arg(jarPath, name, readError);
            return false;
        }
        if (!found) continue;
        QString extracted;
        if (!embeddedVersion(body, &extracted)) continue;
        if (!splitOptiFineVersion(extracted, nullptr, nullptr)) {
            *error = QStringLiteral("%1 内的 OptiFine 版本标识无效：%2").arg(jarPath, extracted);
            return false;
        }
        *version = extracted;
        return true;
    }
    *error = QStringLiteral("%1 中找不到 OptiFine 版本标记").arg(jarPath);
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
        addIssue(issues, QStringLiteral("OptiFine 版本标识无效：%1").arg(fullId));
        return false;
    }
    const QString expectedVersion = QStringLiteral("OptiFine_") + game + '_' + build;
    const QDir versions(versionsRoot);
    const QDir libraries(librariesRoot);
    const auto profileDirectory = versions.filePath(fullId);
    const auto profileJsonPath = QDir(profileDirectory).filePath(fullId + QStringLiteral(".json"));
    const auto profileJarPath = QDir(profileDirectory).filePath(fullId + QStringLiteral(".jar"));

    if (!QFileInfo(profileDirectory).isDir())
        addIssue(issues, QStringLiteral("缺少 OptiFine 版本目录 versions/%1").arg(fullId));
    QJsonObject profile;
    QString profileError;
    if (!mcmeta::readObject(profileJsonPath, &profile, &profileError)) {
        addIssue(issues, QStringLiteral("缺少或无法读取 OptiFine 版本描述：%1").arg(profileError));
        return false;
    }
    if (profile.value(QStringLiteral("id")).toString() != fullId)
        addIssue(issues, QStringLiteral("OptiFine 版本描述里的标识与目录名不一致"));
    if (profile.value(QStringLiteral("inheritsFrom")).toString() != game)
        addIssue(issues, QStringLiteral("OptiFine 版本描述没有继承目标游戏版本 %1").arg(game));
    if (profile.value(QStringLiteral("mainClass")).toString()
        != QStringLiteral("net.minecraft.launchwrapper.Launch")) {
        addIssue(issues, QStringLiteral("OptiFine 版本描述的主类不是 net.minecraft.launchwrapper.Launch"));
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
        addIssue(issues, QStringLiteral("OptiFine 版本描述缺少 --tweakClass optifine.OptiFineTweaker"));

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
        addIssue(issues, QStringLiteral("OptiFine 版本描述缺少 optifine:OptiFine:%1_%2 依赖库")
                             .arg(game, build));
    if (launchwrapperVersion.isEmpty())
        addIssue(issues, QStringLiteral("OptiFine 版本描述缺少 launchwrapper-of 依赖库"));

    if (!QFileInfo(profileJarPath).isFile() || QFileInfo(profileJarPath).size() <= 0)
        addIssue(issues, QStringLiteral("缺少 OptiFine 版本目录里的客户端文件 %1.jar").arg(fullId));

    const auto optifinePath = libraries.filePath(optiFineLibraryPath(game, build));
    if (!QFileInfo(optifinePath).isFile()) {
        addIssue(issues, QStringLiteral("缺少 OptiFine 库 libraries/%1")
                             .arg(optiFineLibraryPath(game, build)));
    } else {
        QStringList names;
        QString zipError;
        if (!listZipEntries(optifinePath, &names, &zipError, inspectLimits())) {
            addIssue(issues, QStringLiteral("OptiFine 库不是有效的 JAR：%1").arg(zipError));
        } else {
            const QSet<QString> entries(names.begin(), names.end());
            if (!entries.contains(QStringLiteral("optifine/OptiFineTweaker.class")))
                addIssue(issues, QStringLiteral("OptiFine 库缺少 OptiFineTweaker 类"));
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
                addIssue(issues, QStringLiteral("OptiFine 库中缺少已打补丁的游戏类"));
            QString actualVersion;
            QString versionError;
            if (!readOptiFineVersionFromJar(optifinePath, &actualVersion, &versionError)) {
                addIssue(issues, QStringLiteral("OptiFine 库版本无法确认：%1").arg(versionError));
            } else if (actualVersion != expectedVersion) {
                addIssue(issues, QStringLiteral("OptiFine 库内嵌版本 %1 与已确认版本 %2 不一致")
                                     .arg(actualVersion, expectedVersion));
            }
        }
    }

    if (!launchwrapperVersion.isEmpty()) {
        const auto launchwrapperPath = libraries.filePath(launchwrapperLibraryPath(launchwrapperVersion));
        if (!QFileInfo(launchwrapperPath).isFile()) {
            addIssue(issues, QStringLiteral("缺少 launchwrapper 库 libraries/%1")
                                 .arg(launchwrapperLibraryPath(launchwrapperVersion)));
        } else {
            QByteArray body;
            bool found = false;
            QString readError;
            if (!readZipEntry(launchwrapperPath, QStringLiteral("net/minecraft/launchwrapper/Launch.class"),
                              &body, &found, &readError, inspectLimits())
                || !found) {
                addIssue(issues, QStringLiteral("launchwrapper 库不是可用的 JAR：%1")
                                     .arg(readError.isEmpty() ? QStringLiteral("缺少 Launch 类")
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
        *error = QStringLiteral("游戏版本标识无效：%1").arg(gameVersion);
        return false;
    }
    const QDir root(gameRoot);
    const auto jsonPath = root.filePath(QStringLiteral("versions/") + gameVersion + '/'
                                        + gameVersion + QStringLiteral(".json"));
    const auto jarPath = root.filePath(QStringLiteral("versions/") + gameVersion + '/'
                                       + gameVersion + QStringLiteral(".jar"));
    if (!QFileInfo(jsonPath).isFile()) {
        *error = QStringLiteral("安装 OptiFine 前需要先准备好原版 %1：缺少版本描述 %2")
                     .arg(gameVersion, jsonPath);
        return false;
    }
    QJsonObject json;
    QString readError;
    if (!mcmeta::readObject(jsonPath, &json, &readError)) {
        *error = QStringLiteral("原版版本描述不可用：%1").arg(readError);
        return false;
    }
    if (json.value(QStringLiteral("id")).toString() != gameVersion) {
        *error = QStringLiteral("原版版本描述与目标游戏版本不一致：%1").arg(jsonPath);
        return false;
    }
    if (!json.value(QStringLiteral("arguments")).toObject().value(QStringLiteral("game")).isArray()) {
        *error = QStringLiteral("当前只支持使用 arguments 启动参数的游戏版本（1.13 及以后）；"
                                "Minecraft %1 的旧版参数格式尚未接入 OptiFine 安装")
                     .arg(gameVersion);
        return false;
    }
    const auto client = json.value(QStringLiteral("downloads")).toObject()
                            .value(QStringLiteral("client")).toObject();
    if (client.isEmpty()) {
        *error = QStringLiteral("原版版本描述缺少客户端下载信息：%1").arg(jsonPath);
        return false;
    }
    if (!QFileInfo(jarPath).isFile()) {
        *error = QStringLiteral("安装 OptiFine 前需要先准备好原版 %1：缺少客户端文件 %2")
                     .arg(gameVersion, jarPath);
        return false;
    }
    const auto clientSha1 = client.value(QStringLiteral("sha1")).toString().trimmed().toLower();
    const auto clientSize = client.value(QStringLiteral("size")).toInteger(-1);
    if (!isHexSha1(clientSha1)) {
        *error = QStringLiteral("原版版本描述缺少可用的客户端 SHA1 校验值：%1").arg(jsonPath);
        return false;
    }
    if (!fileMatches(jarPath, clientSha1, clientSize)) {
        *error = QStringLiteral("原版客户端文件与版本描述不一致，无法在其上安装 OptiFine：%1")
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
        *error = QStringLiteral("无法确定原版 %1 需要的 Java 版本").arg(gameVersion);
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
                               : QStringLiteral("Java %1（%2）").arg(major).arg(component);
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
    if (!build.isValid()) return fail(QStringLiteral("没有选择有效的 OptiFine 发行版"));
    if (source.url.isEmpty() || !source.url.isValid())
        return fail(QStringLiteral("自动获取来源需要完整的 HTTPS 地址"));
    if (source.url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0)
        return fail(QStringLiteral("自动获取来源必须使用 HTTPS：%1").arg(source.url.toString()));
    if (source.url.host().trimmed().isEmpty() || !source.url.userInfo().isEmpty())
        return fail(QStringLiteral("自动获取来源的地址无效或包含登录信息"));
    const auto path = source.url.path();
    if (path.contains(QStringLiteral("..")) || path.contains(QStringLiteral("//")))
        return fail(QStringLiteral("自动获取来源的路径无效：%1").arg(source.url.toString()));
    // 只接受直接指向已确认官方文件名的地址。官方页面 adloadx/downloadx 与广告跳转
    // 地址都不以文件名结尾，因此不会被当成自动来源，也就不会绕过发布方的下载页。
    if (!path.endsWith('/' + build.fileName))
        return fail(QStringLiteral("自动获取地址必须直接指向 %1，不能是下载页或广告跳转地址：%2")
                        .arg(build.fileName, source.url.toString()));
    const auto sha1 = source.sha1.trimmed().toLower();
    if (!isHexSha1(sha1))
        return fail(QStringLiteral("自动获取来源必须提供 40 位十六进制 SHA1 校验值"));
    if (source.size <= 0)
        return fail(QStringLiteral("自动获取来源必须声明安装包大小，才能在清单中显示待下载量"));
    // 自动获取的前提是来源得到发布方许可；代码无法核验许可本身，至少要求登记许可依据/发布方，
    // 让调用方与玩家都能看到这次自动下载的依据，而不是一个匿名地址。
    if (source.publisher.trimmed().isEmpty())
        return fail(QStringLiteral("自动获取来源必须登记发布方或许可依据说明"));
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
        return fail(QStringLiteral("找不到 OptiFine 安装包文件：%1").arg(packagePath));
    package->path = info.absoluteFilePath();
    package->size = info.size();
    if (package->size <= 0)
        return fail(QStringLiteral("OptiFine 安装包为空：%1").arg(package->path));
    if (package->size > kMaxPackageBytes)
        return fail(QStringLiteral("OptiFine 安装包过大（%1 字节），不像官方安装包").arg(package->size));
    QString readError;
    package->sha1 = sha1OfFile(package->path, &readError);
    if (package->sha1.isEmpty()) return fail(readError);

    QStringList names;
    QString zipError;
    if (!listZipEntries(package->path, &names, &zipError, inspectLimits()))
        return fail(QStringLiteral("无法读取 OptiFine 安装包（不是有效的 JAR）：%1").arg(zipError));
    const QSet<QString> entries(names.begin(), names.end());

    QByteArray manifest;
    bool found = false;
    if (!readZipEntry(package->path, QStringLiteral("META-INF/MANIFEST.MF"), &manifest, &found,
                      &readError, inspectLimits())
        || !found) {
        return fail(QStringLiteral("不是 OptiFine 安装包：缺少 META-INF/MANIFEST.MF"));
    }
    QString mainClass;
    if (!manifestValue(manifest, QStringLiteral("Main-Class"), &mainClass) || mainClass.isEmpty())
        return fail(QStringLiteral("不是 OptiFine 安装包：清单缺少 Main-Class"));
    package->manifestMainClass = mainClass;
    if (mainClass != QStringLiteral("optifine.InstallerFrame"))
        return fail(QStringLiteral("不支持的 OptiFine 安装器 Main-Class：%1（只支持官方 InstallerFrame 安装器）")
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
            return fail(QStringLiteral("不是受支持的 OptiFine 安装包：缺少 %1").arg(name));
    }
    for (const auto &name : names) {
        if (name.startsWith(QStringLiteral("patch/")) && name.endsWith(QStringLiteral(".xdelta")))
            ++package->patchEntries;
    }
    if (package->patchEntries <= 0)
        return fail(QStringLiteral("OptiFine 安装包不包含客户端补丁（patch/ 下的 .xdelta）"));

    QByteArray launchwrapperBody;
    found = false;
    if (!readZipEntry(package->path, QStringLiteral("launchwrapper-of.txt"), &launchwrapperBody,
                      &found, &readError, inspectLimits())
        || !found) {
        return fail(QStringLiteral("无法读取 OptiFine 安装包的 launchwrapper 版本"));
    }
    const auto launchwrapper = QString::fromLatin1(launchwrapperBody).trimmed();
    static const QRegularExpression launchwrapperPattern(QStringLiteral("^[0-9]+(\\.[0-9]+)*$"));
    if (!launchwrapperPattern.match(launchwrapper).hasMatch())
        return fail(QStringLiteral("OptiFine 安装包的 launchwrapper 版本无效：%1").arg(launchwrapper));
    if (!entries.contains(QStringLiteral("launchwrapper-of-") + launchwrapper + QStringLiteral(".jar")))
        return fail(QStringLiteral("OptiFine 安装包缺少 launchwrapper-of-%1.jar").arg(launchwrapper));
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
        return fail(QStringLiteral("不是受支持的 OptiFine 安装包：%1").arg(versionError));
    QString game;
    QString build;
    if (!splitOptiFineVersion(version, &game, &build))
        return fail(QStringLiteral("OptiFine 安装包内嵌的版本标识无效：%1").arg(version));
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
    if (!expected.isValid()) return fail(QStringLiteral("没有选择有效的 OptiFine 发行版"));
    if (!package.supported)
        return fail(package.error.isEmpty() ? QStringLiteral("所选安装包不是受支持的 OptiFine 安装包")
                                            : package.error);
    if (package.gameVersion != expected.gameVersion) {
        return fail(QStringLiteral("所选安装包是 Minecraft %1 的 %2，与已确认的游戏版本 %3 不匹配；"
                                   "请重新选择对应版本")
                        .arg(package.gameVersion, package.optiFineVersion, expected.gameVersion));
    }
    if (package.build != expected.build) {
        return fail(QStringLiteral("所选安装包是 OptiFine %1，与已确认的 %2 不匹配；请重新选择")
                        .arg(package.build, expected.build));
    }
    if (package.fullId != expected.fullId())
        return fail(QStringLiteral("所选安装包的版本标识 %1 与已确认的 %2 不一致")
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
        return fail(QStringLiteral("没有选择有效的 OptiFine 发行版"));
    if (request.gameRoot.trimmed().isEmpty())
        return fail(QStringLiteral("没有指定启动器管理的游戏目录"));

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
                result.notes << QStringLiteral("缓存中的 OptiFine 安装包未通过核对，将在安装时重新获取。");
            }
        }
        result.downloadBytes = result.packageCached ? 0 : autoSource.size;
        result.reusableBytes = facts.jsonBytes + facts.jarBytes
            + (result.packageCached ? autoSource.size : 0);
        result.totalBytes = facts.jsonBytes + facts.jarBytes + autoSource.size;
        result.guidance = QStringLiteral(
            "将从已登记的发布方许可来源（%1）自动获取 %2；安装前核对 SHA1 与内嵌版本，"
            "不经过广告跳转页或第三方转载站。")
            .arg(autoSource.publisher.trimmed().isEmpty() ? QStringLiteral("已登记的许可来源")
                                                           : autoSource.publisher,
                 request.build.fileName);
    } else {
        result.manualPackageRequired = true;
        result.packageBytes = -1;
        result.downloadBytes = 0;
        result.reusableBytes = facts.jsonBytes + facts.jarBytes;
        result.totalBytes = facts.jsonBytes + facts.jarBytes;
        result.guidance = QStringLiteral(
            "未登记允许自动获取 OptiFine 安装包的发布来源。请前往官方下载页 %1 下载与 Minecraft %2 "
            "匹配的 %3，然后选择该本地安装包继续；已确认的游戏、OptiFine 版本、Java 与目标目录会保留。")
            .arg(optiFineDownloadsUrl().toString(), request.build.gameVersion,
                 request.build.fileName);
    }

    addCategory(&result.categories, QStringLiteral("原版游戏（复用）"), 2,
                facts.jsonBytes + facts.jarBytes, 2, facts.jsonBytes + facts.jarBytes);
    addCategory(&result.categories, QStringLiteral("OptiFine 安装包"), 1,
                hasAuto ? autoSource.size : 0, result.packageCached ? 1 : 0,
                result.packageCached ? autoSource.size : 0);
    addCategory(&result.categories, QStringLiteral("OptiFine 安装产物"), 4, 0, 0, 0);

    result.notes << QStringLiteral("独立安装：不需要选择 Forge、Fabric 等模组加载器。");
    result.notes << QStringLiteral("基于已准备好的原版 %1；原版版本描述 %2 与客户端文件会被核对后复用，不会改写原版。")
                        .arg(request.build.gameVersion)
                        .arg(facts.jsonPath);
    result.notes << QStringLiteral("Java：%1；运行官方安装器与启动游戏都需要满足该要求的 Java。")
                        .arg(result.javaText);
    if (facts.javaFromHint)
        result.notes << QStringLiteral("原版版本描述未声明 Java，按已知的 Minecraft %1 要求使用 Java %2。")
                            .arg(request.build.gameVersion)
                            .arg(facts.javaMajor);
    result.notes << QStringLiteral("OptiFine 安装产物（版本描述、复制的客户端、OptiFine 库、launchwrapper 库）"
                                   "由官方安装器生成，大小以实际安装为准。");
    if (hasAuto) {
        result.notes << QStringLiteral("自动获取来源：%1；SHA1 %2；大小 %3 字节。")
                            .arg(autoSource.url.toString(), autoSource.sha1.trimmed().toLower())
                            .arg(autoSource.size);
        if (result.packageCached)
            result.notes << QStringLiteral("使用缓存中已核对的安装包，无需重新下载。");
    } else {
        result.notes << QStringLiteral("不会通过广告跳转页、第三方转载站或未经许可的镜像自动下载 OptiFine 安装包。");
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
        if (phase) phase(QStringLiteral("正在运行官方 OptiFine 安装器…"));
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
                run.error = QStringLiteral("安装器运行超过 %1 分钟，已停止")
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
    if (!resolved) return fail(QStringLiteral("没有提供安装包解析结果"));
    *resolved = OptiFinePackageResolution{};
    if (error) error->clear();
    if (!plan.loaded)
        return fail(plan.error.isEmpty() ? QStringLiteral("OptiFine 安装清单尚未准备好")
                                         : plan.error);
    if (!plan.build.isValid()) return fail(QStringLiteral("OptiFine 安装清单缺少发行版"));

    const auto localPath = setup.packagePath.trimmed();
    if (!localPath.isEmpty()) {
        const QFileInfo info(localPath);
        if (!info.isFile())
            return fail(QStringLiteral("找不到所选的 OptiFine 安装包：%1").arg(localPath));
        OptiFinePackage package;
        QString inspectError;
        if (!inspectOptiFinePackage(info.absoluteFilePath(), &package, &inspectError))
            return fail(QStringLiteral("无法使用所选安装包：%1").arg(inspectError));
        QString matchError;
        if (!optiFinePackageMatches(package, plan.build, &matchError)) return fail(matchError);
        resolved->package = package;
        resolved->sourcePath = package.path;
        return true;
    }

    if (!plan.automaticAvailable)
        return fail(QStringLiteral("尚未取得 OptiFine 安装包：%1").arg(plan.guidance));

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
        return fail(QStringLiteral("未配置下载实现，无法从登记的许可来源获取 OptiFine 安装包"));
    DownloadItem item;
    item.relativePath = QStringLiteral("optifine/") + plan.build.fileName;
    item.url = autoSource.url;
    item.sha1 = autoSource.sha1.trimmed().toLower();
    item.size = autoSource.size;
    item.category = QStringLiteral("OptiFine 安装包");
    item.label = QStringLiteral("OptiFine %1 安装包").arg(plan.build.build);
    DownloadOptions options;
    options.concurrency = 1;
    options.retries = 2;
    options.allowSourceSwitch = false; // 只使用登记的许可来源，不换到别处
    const auto progress = setup.progress;
    const auto downloads = downloadFiles(
        {item}, cacheDirectory, setup.download, DownloadSource::Official,
        [progress](const DownloadProgress &state) {
            if (!progress) return;
            progress(QStringLiteral("正在获取 OptiFine 安装包：%1/%2 个文件")
                         .arg(state.completed)
                         .arg(state.total));
        },
        options);
    resolved->issues = downloads.failures;
    if (!downloads.ok()) {
        return fail(QStringLiteral("无法从登记的许可来源取得 OptiFine 安装包：%1")
                        .arg(downloads.error.isEmpty()
                                 ? downloads.failures.join(QStringLiteral("；"))
                                 : downloads.error));
    }
    if (!fileMatches(cached, autoSource.sha1.trimmed().toLower(), autoSource.size))
        return fail(QStringLiteral("下载的 OptiFine 安装包校验未通过，已拒绝运行"));
    OptiFinePackage package;
    QString inspectError;
    if (!inspectOptiFinePackage(cached, &package, &inspectError))
        return fail(QStringLiteral("自动获取的安装包未通过检查：%1").arg(inspectError));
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
        return fail(QStringLiteral("OptiFine 安装包文件名不能安全地用作路径：%1").arg(fileName));
    const QFileInfo source(sourceJar);
    if (!source.isFile()) return fail(QStringLiteral("找不到已核对的 OptiFine 安装包：%1").arg(sourceJar));
    if (!isHexSha1(sha1) || size <= 0) return fail(QStringLiteral("缺少可用的安装包校验值"));
    const auto cacheRoot = cacheDirectory.trimmed().isEmpty()
        ? QString()
        : QFileInfo(cacheDirectory).absoluteFilePath();
    if (cacheRoot.isEmpty()) return fail(QStringLiteral("没有指定 OptiFine 安装包缓存目录"));
    const auto target = QDir(cacheRoot).filePath(QStringLiteral("optifine/") + fileName);
    if (fileMatches(target, sha1, size) && source.absoluteFilePath() == QFileInfo(target).absoluteFilePath()) {
        if (cachedPath) *cachedPath = QFileInfo(target).absoluteFilePath();
        if (error) error->clear();
        return true;
    }
    QString writeError;
    if (!QDir().mkpath(QFileInfo(target).absolutePath()))
        return fail(QStringLiteral("无法建立 OptiFine 缓存目录 %1").arg(QFileInfo(target).absolutePath()));
    if (!copyFile(source.absoluteFilePath(), target, &writeError)) return fail(writeError);
    if (!fileMatches(target, sha1, size))
        return fail(QStringLiteral("缓存中的 OptiFine 安装包与已核对内容不一致，已停止"));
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
        return fail(QStringLiteral("OptiFine 安装包文件名不能安全地用作路径：%1").arg(fileName));
    if (!isHexSha1(sha1) || size <= 0) return fail(QStringLiteral("缺少可用的安装包校验值"));
    const QFileInfo source(sourceJar);
    if (!source.isFile()) return fail(QStringLiteral("找不到已核对的 OptiFine 安装包：%1").arg(sourceJar));
    if (!fileMatches(source.absoluteFilePath(), sha1, size))
        return fail(QStringLiteral("待放入模组目录的 OptiFine 安装包与已核对内容不一致，已停止"));
    if (modsDirectory.trimmed().isEmpty()) return fail(QStringLiteral("没有指定实例的模组目录"));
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
                return fail(QStringLiteral("模组目录中已有另一个 OptiFine 安装包 %1；"
                                           "同时放置两个可能冲突，未写入任何文件").arg(name));
        }
        for (const auto &name : existing) {
            if (name != fileName) continue;
            if (fileMatches(target, sha1, size)) {
                if (placedPath) *placedPath = target;
                if (error) error->clear();
                return true;
            }
            return fail(QStringLiteral("模组目录中已有不同内容的 %1；为保留现有实例，未覆盖。"
                                       "请核对后移除或改选 OptiFine 版本").arg(name));
        }
    }

    QString writeError;
    if (!QDir().mkpath(mods))
        return fail(QStringLiteral("无法建立模组目录 %1").arg(mods));
    // 先写到同目录临时文件并核对，再一次性改名；中途失败不留下半成品 jar。
    const auto temp = QDir(mods).filePath(QStringLiteral(".optifine-") + fileName
                                          + QStringLiteral(".part"));
    QFile::remove(temp);
    if (!copyFile(source.absoluteFilePath(), temp, &writeError)) return fail(writeError);
    if (!fileMatches(temp, sha1, size)) {
        QFile::remove(temp);
        return fail(QStringLiteral("写入模组目录的 OptiFine 安装包校验未通过，已清理并停止"));
    }
    if (QFileInfo::exists(target)) {
        QFile::remove(temp);
        return fail(QStringLiteral("模组目录中已有不同内容的 %1；为保留现有实例，未覆盖").arg(fileName));
    }
    if (!QFile::rename(temp, target)) {
        QFile::remove(temp);
        return fail(QStringLiteral("无法把 OptiFine 安装包放入模组目录 %1").arg(target));
    }
    if (!fileMatches(target, sha1, size)) {
        QFile::remove(target);
        return fail(QStringLiteral("放入模组目录的 OptiFine 安装包校验未通过，已清理"));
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

    if (!request.build.isValid()) return fail(QStringLiteral("没有选择有效的 OptiFine 发行版"));
    if (request.gameRoot.trimmed().isEmpty())
        return fail(QStringLiteral("没有指定启动器管理的游戏目录"));
    if (request.javaExecutable.trimmed().isEmpty())
        return fail(QStringLiteral("%1 组合需要可用的 Java 运行时来运行官方 OptiFine 安装器")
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
                    return fail(QStringLiteral("模组目录中已有另一个 OptiFine 安装包 %1；同时放置两个可能冲突，"
                                               "未改动原实例").arg(name));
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
        result->notes << QStringLiteral(
            "已有 OptiFine %1 独立安装与库通过核对，复用现有产物，不重复运行官方安装器")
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
            request.progress(QStringLiteral("正在核对 %1 组合所需的官方 OptiFine 安装包…")
                                 .arg(family));
        if (!resolved.package.forgeMod) {
            return fail(QStringLiteral(
                "所选 OptiFine 安装包没有 Forge 整合入口（META-INF/mods.toml、"
                "ITransformationService 与 OptiFineForgeTweaker），不是官方 Forge 兼容包；"
                "请使用官方安装包或改选独立安装"));
        }

        // 运行官方安装器（隔离目录）：它生成独立的 OptiFine 版本目录与已打补丁的 OptiFine 库。
        // 组合启动实际交给 Forge 的是这份 OptiFine 库，而不是下载到的安装器包。
        if (request.progress)
            request.progress(QStringLiteral("正在用官方安装器生成 %1 组合所需的 OptiFine 库…")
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
        result->notes << QStringLiteral("OptiFine 版本目录：%1").arg(result->versionDirectory);
        return fail(QStringLiteral("没有可用的 OptiFine 库：%1").arg(libraryPath));
    }
    QString readError;
    const auto librarySha1 = sha1OfFile(libraryPath, &readError);
    if (librarySha1.isEmpty()) return fail(readError);
    const auto libraryBytes = libraryInfo.size();
    QString libraryVersion;
    QString versionError;
    if (!readOptiFineVersionFromJar(libraryPath, &libraryVersion, &versionError))
        return fail(QStringLiteral("OptiFine 库版本无法确认：%1").arg(versionError));
    if (libraryVersion != request.build.optiFineVersion())
        return fail(QStringLiteral("OptiFine 库内嵌版本 %1 与已确认版本 %2 不一致")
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
            return fail(QStringLiteral("OptiFine 库缺少 %1 兼容组合所需的 %2").arg(family, name));
        }
    }
    result->libraryPath = libraryPath;

    if (request.progress)
        request.progress(QStringLiteral("正在缓存并放置 %1 兼容组合的 OptiFine 模组…").arg(family));
    QString cached;
    QString cacheError;
    if (!cacheOptiFinePackage(libraryPath, librarySha1, libraryBytes, plan.cacheDirectory,
                              fileName, &cached, &cacheError))
        return fail(cacheError);
    result->packagePath = cached;
    result->packageSha1 = librarySha1;
    result->packageBytes = libraryBytes;
    result->fileName = fileName;
    result->notes << QStringLiteral(
        "%1 兼容组合：官方 OptiFine 安装器已在隔离目录生成 OptiFine 库（%2，SHA1 %3，%4 字节），"
        "组合启动把这份带已补丁类与 Forge 入口（%1 兼容模组入口）的库放入实例 mods/ 由 %5 加载。")
                         .arg(family, fileName, librarySha1, QString::number(libraryBytes), family);
    result->notes << QStringLiteral(
        "下载到的安装器包不直接放进 mods/：带 ITransformationService 的 jar 会被 Forge 系加载器的 "
        "ModDirTransformerDiscoverer 排除出模组扫描，且它没有已打补丁的基类（实测会出现大量 "
        "Base resource not found，OptiFine 界面不生效）；独立 OptiFine 版本目录由官方安装器写好，"
        "组合启动不使用它。");
    result->generatedFiles << libraryPath;
    if (request.modsDirectory.trimmed().isEmpty()) {
        result->placed = false;
        result->modPath = cached;
        result->notes << QStringLiteral("实例创建后把这份已核对的 OptiFine 库放入实例 mods/；本次未改实例。");
        result->ok = true;
        if (error) error->clear();
        return true;
    }
    if (request.progress)
        request.progress(QStringLiteral("正在把 OptiFine 模组放入实例模组目录…"));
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
    result->notes << QStringLiteral("OptiFine 模组已放入 %1；原实例的存档、配置与其他模组保持不变。")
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

    if (!plan.loaded) return fail(plan.error.isEmpty() ? QStringLiteral("OptiFine 安装清单尚未准备好")
                                                       : plan.error);
    if (!plan.build.isValid() || plan.gameRoot.isEmpty() || !safeProfileId(plan.fullId))
        return fail(QStringLiteral("OptiFine 安装清单不完整"));
    if (plan.fullId != plan.build.fullId() || plan.optiFineVersion != plan.build.optiFineVersion())
        return fail(QStringLiteral("OptiFine 安装清单的版本信息不一致"));

    // 安装前重新核对原版与 Java：清单确认后环境可能已经变化，不能沿用旧结论。
    BaseFacts facts;
    QString baseError;
    if (!checkBaseVersion(plan.gameRoot, plan.gameVersion, &facts, &baseError))
        return fail(baseError);
    if (facts.javaMajor != plan.requiredJavaMajor
        || facts.javaComponent != plan.javaComponent) {
        return fail(QStringLiteral("原版 %1 的 Java 要求与已确认的清单不一致；请重新生成安装清单")
                        .arg(plan.gameVersion));
    }

    QString javaError;
    const auto java = inspectJava(setup.javaExecutable, &javaError);
    if (!java.isValid())
        return fail(QStringLiteral("找不到可用的 Java 运行时 %1：%2")
                        .arg(setup.javaExecutable, javaError.isEmpty() ? QStringLiteral("无法识别")
                                                                       : javaError));
    if (!javaSatisfies(java, plan.requiredJavaMajor)) {
        return fail(QStringLiteral("OptiFine %1 对应 Minecraft %2，需要 Java %3，当前为 Java %4")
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
        return fail(QStringLiteral("找不到 OptiFine 安装包"));

    const auto gameRoot = plan.gameRoot;
    const QDir root(gameRoot);
    const auto staging = plan.stagingDirectory;
    if (staging.isEmpty()) return fail(QStringLiteral("没有指定 OptiFine 安装的隔离目录"));
    if (QFileInfo(staging).exists() && !QDir(staging).removeRecursively())
        return fail(QStringLiteral("无法清理上次安装留下的隔离目录 %1").arg(staging));
    QString writeError;
    if (!QDir().mkpath(staging)) return fail(QStringLiteral("无法建立隔离目录 %1").arg(staging));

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
        return fail(QStringLiteral("暂存后的安装包与已核对的原始文件不一致，已停止"));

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
        return fail(QStringLiteral("隔离目录中的原版版本描述与原文件不一致"));
    if (!fileMatches(stagedBaseJar, facts.clientSha1, facts.clientSize))
        return fail(QStringLiteral("隔离目录中的原版客户端与原文件不一致"));
    if (!writeFile(QDir(minecraftDir).filePath(QStringLiteral("launcher_profiles.json")),
                   QByteArrayLiteral("{\"profiles\":{},\"settings\":{},\"version\":3}\n"),
                   &writeError))
        return fail(writeError);
    if (!QDir().mkpath(QDir(minecraftDir).filePath(QStringLiteral("libraries"))))
        return fail(QStringLiteral("无法建立隔离的依赖库目录"));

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
        return fail(QStringLiteral("无法启动 OptiFine 安装器：%1")
                        .arg(executed.error.isEmpty() ? QStringLiteral("进程未创建") : executed.error));
    }
    if (!executed.error.isEmpty()) {
        return fail(QStringLiteral("OptiFine 安装器未正常完成：%1").arg(executed.error));
    }
    if (executed.exitCode != 0) {
        const auto detail = tailText(executed.output, kErrorTailBytes);
        return fail(QStringLiteral("OptiFine 安装器失败（退出码 %1）：%2")
                        .arg(executed.exitCode)
                        .arg(detail.isEmpty() ? QStringLiteral("没有输出") : detail));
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
        return fail(QStringLiteral("官方安装器没有写出 OptiFine 版本目录 %1；安装器可能没有找到原版 %2 "
                                   "或启动器配置。安装器输出：%3")
                        .arg(expectedId, plan.gameVersion,
                             tailText(executed.output, kErrorTailBytes)));
    }
    if (!unexpected.isEmpty()) {
        return fail(QStringLiteral("官方安装器写出了预期之外的版本目录：%1")
                        .arg(unexpected.join(QStringLiteral("、"))));
    }
    QStringList issues;
    verifyOptiFineArtifacts(versionsRoot, librariesRoot, expectedId, &issues);
    if (!issues.isEmpty()) {
        result->issues = issues;
        return fail(QStringLiteral("官方安装器写出的 OptiFine 安装不完整：%1")
                        .arg(issues.join(QStringLiteral("；"))));
    }
    const auto stagedProfileJar = QDir(versionsRoot).filePath(expectedId + '/' + expectedId
                                                             + QStringLiteral(".jar"));
    if (!fileMatches(stagedProfileJar, facts.clientSha1, facts.clientSize)) {
        return fail(QStringLiteral("官方安装器复制的客户端文件与原版不一致，已停止发布"));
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
            return fail(QStringLiteral("缺少待发布的安装产物 %1").arg(file.relative));
    }
    for (const auto &file : files) {
        if (!file.shared) continue;
        const auto target = root.filePath(file.relative);
        if (!QFileInfo(target).isFile()) continue;
        const auto sourceSha1 = sha1OfFile(file.source, &writeError);
        if (sourceSha1.isEmpty()) return fail(writeError);
        if (!fileMatches(target, sourceSha1, QFileInfo(file.source).size())) {
            return fail(QStringLiteral("共享依赖库已存在且内容不同，未覆盖：%1").arg(file.relative));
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
            return fail(QStringLiteral("无法替换已有的 OptiFine 版本目录 %1").arg(targetVersionDir));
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
            else return fail(message + QStringLiteral("；恢复原有版本目录失败，已保留安装标记"));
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
                return failRollback(QStringLiteral("发布时发现目标文件内容不同，未覆盖：%1").arg(file.relative));
            continue; // 内容一致，直接复用已有文件
        }
        if (!QDir().mkpath(QFileInfo(target).absolutePath()))
            return failRollback(QStringLiteral("无法建立目录 %1").arg(QFileInfo(target).absolutePath()));
        if (!QFile::rename(file.source, target)) {
            // 跨设备时退回到复制；失败则不留下半成品。
            if (!QFile::copy(file.source, target)) {
                QFile::remove(target);
                return failRollback(QStringLiteral("无法发布 %1").arg(file.relative));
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
    result->notes << QStringLiteral("OptiFine %1（%2）已安装：版本目录 versions/%3")
                         .arg(plan.build.build, plan.optiFineVersion, expectedId);
    if (fromLocal) {
        result->notes << QStringLiteral("使用玩家从官网取得的本地安装包（SHA1 %1，%2 字节）；"
                                        "原始文件被暂存副本运行，未改动所选文件。")
                             .arg(package.sha1)
                             .arg(package.size);
    } else {
        result->notes << QStringLiteral("安装包来自已登记的发布方许可来源（%1，%2），已核对 SHA1 %3。")
                             .arg(plan.autoSource.publisher.trimmed().isEmpty()
                                      ? QStringLiteral("已登记的许可来源")
                                      : plan.autoSource.publisher,
                                  plan.autoSource.url.toString(), package.sha1);
    }
    result->notes << QStringLiteral("官方安装器只在隔离目录 %1 内运行；发布到 %2 与共享 OptiFine 库，"
                                    "未改写原版客户端或已有实例的存档、配置与模组。")
                         .arg(staging, gameRoot);
    result->notes << QStringLiteral("独立安装：未引入 Forge、Fabric 等模组加载器。");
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
    if (gameRoot.trimmed().isEmpty()) return bad(QStringLiteral("没有指定游戏目录"));
    QString build;
    const auto game = gameFromFullId(fullId, &build);
    if (game.isEmpty() || !safeProfileId(fullId))
        return bad(QStringLiteral("OptiFine 版本标识无效：%1").arg(fullId));
    const QDir root(QFileInfo(gameRoot).absoluteFilePath());
    const auto marker = root.filePath(QStringLiteral(".launcher/optifine/") + fullId
                                      + QStringLiteral(".promoting"));
    if (QFileInfo::exists(marker))
        return bad(QStringLiteral("上次 OptiFine 安装没有完成（发布中断），请重新安装"));
    QStringList found;
    const auto baseJson = root.filePath(QStringLiteral("versions/") + game + '/' + game
                                        + QStringLiteral(".json"));
    const auto baseJar = root.filePath(QStringLiteral("versions/") + game + '/' + game
                                       + QStringLiteral(".jar"));
    if (!QFileInfo(baseJson).isFile())
        addIssue(&found, QStringLiteral("缺少 OptiFine 继承的原版版本描述 versions/%1/%1.json").arg(game));
    if (!QFileInfo(baseJar).isFile())
        addIssue(&found, QStringLiteral("缺少 OptiFine 继承的原版客户端 versions/%1/%1.jar").arg(game));
    verifyOptiFineArtifacts(root.filePath(QStringLiteral("versions")),
                            root.filePath(QStringLiteral("libraries")), fullId, &found);
    if (issues) *issues = found;
    if (!found.isEmpty()) {
        if (error) *error = found.first();
        return false;
    }
    return true;
}
