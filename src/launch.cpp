#include "launch.h"

#include "gameruntime.h"
#include "legacy.h"
#include "versionmeta.h"
#include "zip.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSet>
#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

namespace {
// 旧格式版本（minecraftArguments）不能用 Setting user:/LWJGL Version 判断运行成功：
// 这些前置行在窗口与资源初始化失败前就会出现（见工单 14 的 1.12.2/1.6.4/13w41a
// 与工单 15 的 Alpha a1.2.6、Beta b1.7.3 真实日志）。已确认的旧版在资源重载和
// 窗口/输入初始化之后都会输出 Starting up SoundSystem...；只认这个初始化后的信号。
// 没有命中它的未知旧版按启动失败保守报告，不用纯前置标记触发隐藏或退出。
const QStringList legacyStartMarkers = {
    QStringLiteral("Starting up SoundSystem..."),
};

// 现代版本在窗口、GL 上下文与资源重载完成之后才创建方块图集；这行日志意味着
// 渲染初始化已通过，此后进程退出才按「游戏已退出」而不是「启动失败」处理。
// `Setting user:` 等早期行不能在初始化失败时被当成运行信号。
const QStringList modernStartMarkers = {
    QStringLiteral("textures/atlas/blocks.png-atlas"),
};

const QString hiddenMarker = QStringLiteral("[已隐藏]");

QString expand(QString value, const QHash<QString, QString> &context)
{
    static const QRegularExpression placeholder("\\$\\{([A-Za-z_][A-Za-z0-9_]*)\\}");
    auto match = placeholder.globalMatch(value);
    QList<QRegularExpressionMatch> found;
    while (match.hasNext()) found << match.next();
    for (const auto &item : found)
        value.replace(item.captured(0), context.value(item.captured(1)));
    return value;
}

QStringList flatten(const QJsonValue &value)
{
    if (value.isString()) return {value.toString()};
    QStringList result;
    for (const auto &item : value.toArray()) result << item.toString();
    return result;
}

QStringList arguments(const QJsonArray &array, const QHash<QString, QString> &context)
{
    QStringList result;
    for (const auto &item : array) {
        if (item.isString()) {
            result << expand(item.toString(), context);
            continue;
        }
        const auto entry = item.toObject();
        // 规则判定与依赖库筛选共用 mcmeta 的实现，启动只在通过后展开 value 数组。
        if (!mcmeta::appliesToThisPlatform(entry)) continue;
        for (const auto &value : flatten(entry.value("value")))
            result << expand(value, context);
    }
    return result;
}

// Forge/NeoForge 的官方启动器配置使用 BootstrapLauncher，并从 library_directory
// 读取 patched 客户端；原版客户端 jar 若同时在 classpath，会和 patched 客户端
// 争用 net.minecraft.* 包而导致 Java 模块解析冲突。Fabric 不做这种 patched 启动。
bool usesInstallerBootstrapper(const QJsonObject &data)
{
    if (data.value(QStringLiteral("mainClass")).toString().contains(
            QStringLiteral("bootstraplauncher"), Qt::CaseInsensitive))
        return true;
    for (const auto &entry : data.value(QStringLiteral("libraries")).toArray()) {
        const auto name = entry.toObject().value(QStringLiteral("name")).toString();
        if (name.startsWith(QStringLiteral("net.minecraftforge:forge:"))
            || name.startsWith(QStringLiteral("net.neoforged:neoforge:"))
            || name.startsWith(QStringLiteral("net.neoforged:forge:")))
            return true;
    }
    return false;
}

enum class NativesPreparation { Ready, Failed, Cancelled };

// 把原生库解压到同级的临时目录，全部成功后才替换实例的原生库目录。
// 解压失败或取消时只清掉半成品，保留上一次可用的原生库；实例的存档与配置
// 从不参与替换。取消令牌会在压缩包内逐条目检查，避免关闭窗口还要等完整解压。
NativesPreparation prepareNatives(const QStringList &archives, const QString &nativesDirectory,
                                  const LaunchCancelToken &cancel, QString *error)
{
    const auto cancelled = [&cancel] { return cancel && cancel->isCancelled(); };
    if (cancelled()) return NativesPreparation::Cancelled;
    const auto staging = nativesDirectory + QStringLiteral(".new");
    const auto backup = nativesDirectory + QStringLiteral(".old");
    QDir(staging).removeRecursively();
    QDir(backup).removeRecursively();
    if (!QDir().mkpath(staging)) {
        *error = QStringLiteral("无法建立原生库临时目录 %1").arg(staging);
        return NativesPreparation::Failed;
    }
    for (const auto &archive : archives) {
        if (cancelled()) {
            QDir(staging).removeRecursively();
            return NativesPreparation::Cancelled;
        }
        QString extractionError;
        if (!extractZip(archive, staging, &extractionError, {}, cancelled)) {
            QDir(staging).removeRecursively();
            if (cancelled()) return NativesPreparation::Cancelled;
            *error = extractionError;
            return NativesPreparation::Failed;
        }
    }
    // 提交前最后检查一次：取消时旧的原生库仍保持原样，暂存目录被清掉。
    if (cancelled()) {
        QDir(staging).removeRecursively();
        return NativesPreparation::Cancelled;
    }
    const bool hadPrevious = QFileInfo(nativesDirectory).isDir();
    if (hadPrevious && !QDir().rename(nativesDirectory, backup)) {
        QDir(staging).removeRecursively();
        *error = QStringLiteral("无法暂存原有原生库 %1").arg(nativesDirectory);
        return NativesPreparation::Failed;
    }
    if (cancelled()) {
        if (hadPrevious) QDir().rename(backup, nativesDirectory);
        QDir(staging).removeRecursively();
        return NativesPreparation::Cancelled;
    }
    if (!QDir().rename(staging, nativesDirectory)) {
        if (hadPrevious) QDir().rename(backup, nativesDirectory);
        QDir(staging).removeRecursively();
        *error = QStringLiteral("无法把原生库放入 %1").arg(nativesDirectory);
        return NativesPreparation::Failed;
    }
    QDir(backup).removeRecursively();
    return NativesPreparation::Ready;
}

QString timestamp()
{
    return QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
}

// 把 pattern 匹配到的值分组替换成脱敏占位，保留键名和分隔符等可识别上下文。
QString replaceValues(const QString &text, const QRegularExpression &pattern, int valueGroup)
{
    QString result;
    int last = 0;
    auto matches = pattern.globalMatch(text);
    while (matches.hasNext()) {
        const auto match = matches.next();
        const auto valueStart = match.capturedStart(valueGroup);
        if (valueStart < 0) continue;
        result += text.mid(last, match.capturedStart() - last);
        result += text.mid(match.capturedStart(), valueStart - match.capturedStart());
        result += hiddenMarker;
        last = match.capturedEnd();
    }
    result += text.mid(last);
    return result;
}

// 旧资源布局把哈希存储的对象按索引里的名字摆到游戏读取的位置。
// virtual: assets/virtual/<索引>/<名字>；map_to_resources: <实例>/resources/<名字>。
// 现代索引不含这两个标记，直接使用 assets 根目录。
QString prepareLegacyAssets(const QString &gameRoot, const QString &instanceDirectory,
                            const QJsonObject &data, const LaunchCancelToken &cancel,
                            bool *wasCancelled, QString *error)
{
    if (wasCancelled) *wasCancelled = false;
    const auto cancelled = [&cancel] { return cancel && cancel->isCancelled(); };
    const auto assets = gameRoot + "/assets";
    const auto assetIndex = data.value("assetIndex").toObject();
    const auto id = assetIndex.value("id").toString();
    if (id.isEmpty() || !mcmeta::safeRelative(id) || id.contains('/')) return assets;
    QJsonObject index;
    QString readError;
    if (!mcmeta::readObject(assets + "/indexes/" + id + ".json", &index, &readError)) return assets;
    const bool virtualLayout = legacy::virtualAssets(index);
    const bool mappedLayout = legacy::mappedResources(index);
    if (!virtualLayout && !mappedLayout) return assets;
    const auto target = virtualLayout ? assets + "/virtual/" + id
                                      : instanceDirectory + "/resources";
    static const QRegularExpression validHash(QStringLiteral("^[a-f0-9]{40}$"));
    QStringList missing;
    QStringList failed;
    const auto objects = index.value("objects").toObject();
    for (auto it = objects.constBegin(); it != objects.constEnd(); ++it) {
        if (cancelled()) {
            if (wasCancelled) *wasCancelled = true;
            return {};
        }
        const auto name = it.key();
        const auto hash = it.value().toObject().value("hash").toString();
        if (!mcmeta::safeRelative(name) || !validHash.match(hash).hasMatch()) {
            missing << name;
            continue;
        }
        const auto source = assets + "/objects/" + hash.left(2) + '/' + hash;
        if (!QFileInfo(source).isFile()) {
            missing << name;
            continue;
        }
        const auto destination = target + '/' + name;
        if (QFileInfo::exists(destination)) continue;
        if (!QDir().mkpath(QFileInfo(destination).absolutePath())
            || (!QFile::link(source, destination) && !QFile::copy(source, destination)))
            failed << name;
    }
    if (!missing.isEmpty()) {
        *error = QStringLiteral("旧版资源对象缺失：%1").arg(missing.mid(0, 8).join("、"));
        return {};
    }
    if (!failed.isEmpty()) {
        *error = QStringLiteral("无法建立旧版资源目录 %1：%2")
                     .arg(target, failed.mid(0, 8).join("、"));
        return {};
    }
    return target;
}

// 1.6 之前的旧版忽略 --gameDir，把存档与配置写到默认 home 下的 .minecraft/
// （macOS 为 Library/Application Support/minecraft/，Windows 读取 %APPDATA%）。
// 启动器把旧版进程的 home 指向实例内的 .launcher/legacy-home，并让旧版会读取的
// 两个默认目录都指向实例根目录，使存档、配置与资源都留在各自实例里；符号链接
// 不可用时（例如无权限的 Windows）退回到实例内的真实目录，仍然与其他实例隔离。
bool prepareLegacyHome(const QString &instanceDirectory, QString *home, QString *error)
{
    const QString root = QDir(instanceDirectory).filePath(QStringLiteral(".launcher/legacy-home"));
    if (!QDir().mkpath(root)) {
        *error = QStringLiteral("无法创建旧版实例数据目录 %1").arg(root);
        return false;
    }
    const QString target = QFileInfo(instanceDirectory).absoluteFilePath();
    const QStringList redirects{root + "/.minecraft",
                                root + "/Library/Application Support/minecraft"};
    for (const auto &path : redirects) {
        if (QFileInfo(path).isDir()) continue;
        if (QFileInfo(path).exists() || QFileInfo(path).isSymLink()) QFile::remove(path);
        QDir().mkpath(QFileInfo(path).absolutePath());
        bool ready = false;
#ifndef Q_OS_WIN
        ready = QFile::link(target, path) && QFileInfo(path).isDir();
#else
        // Windows 上 QFile::link 生成 .lnk 快捷方式，Java 不会把它当成目录。
        ready = QDir().mkpath(path);
#endif
        if (!ready && !QDir().mkpath(path)) {
            *error = QStringLiteral("无法准备旧版实例目录 %1").arg(path);
            return false;
        }
    }
    *home = root;
    return true;
}
}

QString redactSecrets(const QString &text)
{
    // 认证头：Authorization: Bearer <凭据> 或 Authorization: <凭据>。
    static const QRegularExpression authorization(QStringLiteral(
        "(?i)(authorization)(\\s*[=:]\\s*)(?:[A-Za-z]+\\s+)?(\"[^\"]*\"|'[^']*'|\\S+)"));
    // 单独出现的 Bearer 凭据。
    static const QRegularExpression bearer(QStringLiteral(
        "(?i)\\b(bearer)\\s+([A-Za-z0-9._~+/=:-]+)"));
    // 命令行形式：--accessToken <凭据>。
    static const QRegularExpression option(QStringLiteral(
        "(?i)(--(?:access[_-]?token|client[_-]?token|refresh[_-]?token))\\s+(\\S+)"));
    // 键值形式：accessToken=…、"refresh_token": "…"、pwd/passwd/密码字段=…、api_key=…、credential=…。
    static const QRegularExpression keyed(QStringLiteral(
        "(?i)((?:access[_-]?token|refresh[_-]?token|client[_-]?(?:secret|token)|session[_-]?id|"
        "passw(?:or)?d|api[_-]?key|secret|token|credentials?)"
        "[A-Za-z0-9_-]*)[\"']?(\\s*[=:]\\s*)(\"[^\"]*\"|'[^']*'|[^\\s,;&}]+)"));

    QString result = replaceValues(text, authorization, 3);
    result = replaceValues(result, bearer, 2);
    result = replaceValues(result, option, 2);
    return replaceValues(result, keyed, 3);
}

QString offlineUuid(const QString &username)
{
    // Same derivation as java.util.UUID.nameUUIDFromBytes for "OfflinePlayer:<name>".
    auto bytes = QCryptographicHash::hash(("OfflinePlayer:" + username).toUtf8(),
                                          QCryptographicHash::Md5);
    bytes[6] = char((bytes.at(6) & 0x0f) | 0x30);
    bytes[8] = char((bytes.at(8) & 0x3f) | 0x80);
    const auto hex = bytes.toHex();
    return QStringLiteral("%1-%2-%3-%4-%5")
        .arg(QString::fromLatin1(hex.mid(0, 8)), QString::fromLatin1(hex.mid(8, 4)),
             QString::fromLatin1(hex.mid(12, 4)), QString::fromLatin1(hex.mid(16, 4)),
             QString::fromLatin1(hex.mid(20, 12)));
}

void GameLauncher::setRuntimeEnvironment(const RuntimeEnvironment &environment)
{
    runtimeEnvironment = environment;
    runtimeEnvironmentInjected = true;
}

GameLauncher::GameLauncher(QObject *parent) : QObject(parent)
{
    process = new QProcess(this);
    connect(process, &QProcess::readyReadStandardOutput, this, &GameLauncher::handleOutput);
    connect(process, &QProcess::readyReadStandardError, this, &GameLauncher::handleOutput);
    connect(process, &QProcess::started, this, &GameLauncher::handleStarted);
    connect(process, &QProcess::finished, this, &GameLauncher::handleFinished);
    connect(process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (!starting) return;
        // 运行中崩溃也由 finished 的 CrashExit 报告，这里只处理进程根本没有起来的情况。
        if (error == QProcess::Crashed) return;
        fail(QStringLiteral("无法启动 Java：%1").arg(process->errorString()));
    });
}

GameLauncher::~GameLauncher()
{
    if (process && process->state() != QProcess::NotRunning) {
        process->terminate();
        process->waitForFinished(3000);
    }
}

bool GameLauncher::running() const
{
    return process && process->state() != QProcess::NotRunning;
}

qint64 GameLauncher::processId() const
{
    return process ? process->processId() : 0;
}

void GameLauncher::stop()
{
    if (!process || process->state() == QProcess::NotRunning) return;
    process->terminate();
    if (!process->waitForFinished(3000)) process->kill();
}

void GameLauncher::detach()
{
    if (!running()) return;
    // 交出所有权而不是结束进程：启动器退出后由系统接管运行中的游戏。
    // 泄漏这个 QProcess 是刻意的，析构会结束仍在运行的子进程。
    flushLog();
    process->disconnect(this);
    process->setParent(nullptr);
    process = nullptr;
    pendingLog.clear();
    starting = false;
    startingReported = false;
    sawStartMarker = false;
}

QString GameLauncher::logExcerpt() const
{
    return redactSecrets(QString::fromUtf8(tail)).trimmed();
}

void GameLauncher::writeLog(const QByteArray &bytes)
{
    if (logFilePath.isEmpty() || bytes.isEmpty()) return;
    QFile log(logFilePath);
    if (log.open(QIODevice::WriteOnly | QIODevice::Append)) log.write(bytes);
}

void GameLauncher::appendOutput(const QByteArray &bytes)
{
    pendingLog.append(bytes);
    const auto newline = pendingLog.lastIndexOf('\n');
    if (newline < 0) return;
    const auto complete = pendingLog.left(newline + 1);
    pendingLog.remove(0, newline + 1);
    writeLog(redactSecrets(QString::fromUtf8(complete)).toUtf8());
}

void GameLauncher::flushLog()
{
    if (pendingLog.isEmpty()) return;
    writeLog(redactSecrets(QString::fromUtf8(pendingLog)).toUtf8());
    pendingLog.clear();
}

void GameLauncher::fail(const QString &detail)
{
    if (reported) return;
    reported = true;
    starting = false;
    startingReported = false;
    sawStartMarker = false;
    emit phaseChanged(LaunchPhase::Failed, detail);
}

// 启动准备（可在后台线程运行）：只读取请求、运行环境与磁盘，不访问界面或 QProcess。
// 成功时返回拼好的命令行与可跨线程回传的值；失败或取消时保留实例原有的原生库与存档。
LaunchPreparation prepareLaunch(const LaunchRequest &request, const RuntimeEnvironment &environment,
                                const LaunchCancelToken &cancel)
{
    const auto cancelled = [&cancel] { return cancel && cancel->isCancelled(); };
    const auto failed = [](const QString &error) {
        LaunchPreparation result;
        result.error = error;
        return result;
    };
    const auto aborted = [] {
        LaunchPreparation result;
        result.cancelled = true;
        return result;
    };
    if (cancelled()) return aborted();

    const QDir version(request.versionDirectory);
    if (!version.exists())
        return failed(QStringLiteral("找不到版本文件夹 %1").arg(request.versionDirectory));
    const auto versionId = version.dirName();
    mcmeta::LayeredVersion layered;
    QString error;
    if (!mcmeta::resolveVersion(version.absolutePath(), &layered, &error))
        return failed(error);
    if (cancelled()) return aborted();
    const auto data = layered.data;
    // 现代版本只在渲染初始化完成后把图集创建写入日志；旧格式版本只认资源与窗口
    // 初始化之后才会出现的信号，未知旧版没有命中时保守按启动失败处理。
    const auto startMarkers = legacy::usesLegacyArguments(data) ? legacyStartMarkers
                                                                : modernStartMarkers;
    // resolveVersion 已把继承层合并成可启动的元数据（工单 20），无需再拒绝继承版本。
    // 先确定游戏运行架构：Java、依赖库与原生库都按它核对，同一进程内不混用架构。
    const auto plan = planGameRuntime(data, environment);
    if (!plan.usable())
        return failed(QStringLiteral("没有可用的游戏运行架构：\n%1\n%2")
                          .arg(plan.missing.join('\n'), plan.notes.join('\n')));
    if (cancelled()) return aborted();
    const auto gameRoot = mcmeta::gameRootFor(version.absolutePath());
    if (gameRoot.isEmpty())
        return failed(QStringLiteral("无法确定游戏根目录，请选择 versions 目录下的版本文件夹"));
    const QDir instance(request.instanceDirectory);
    if (!instance.exists() && !QDir().mkpath(request.instanceDirectory))
        return failed(QStringLiteral("无法创建游戏实例目录 %1").arg(request.instanceDirectory));
    if (!QFileInfo(request.javaExecutable).isFile())
        return failed(QStringLiteral("找不到 Java 运行时 %1").arg(request.javaExecutable));
    {
        // Java 与原生库必须属于同一架构；未知架构不能当成已核对。
        const auto javaArch = javaRuntimeArchitecture(request.javaExecutable);
        if (plan.translated) {
            if (javaArch.isEmpty())
                return failed(
                    QStringLiteral("无法确认 Java 架构为 x86_64，不能确认整套 x86_64 转译"));
            if (javaArch != QStringLiteral("x86_64"))
                return failed(QStringLiteral("游戏运行架构为 x86_64（转译），当前 Java 为 %1 架构")
                                  .arg(javaArch));
        } else if (!javaArch.isEmpty() && javaArch != plan.gameArchitecture) {
            return failed(QStringLiteral("游戏运行架构为 %1，当前 Java 为 %2 架构")
                              .arg(plan.gameArchitecture, javaArch));
        }
    }
    if (request.username.trimmed().isEmpty())
        return failed(QStringLiteral("请先填写离线玩家名"));
    if (cancelled()) return aborted();

    QStringList classpath;
    QStringList natives;
    QStringList missing;
    // 客户端 jar 与版本目录同名（旧导入目录的目录名可能与描述里的 id 不同）。
    const auto baseJarName = QFileInfo(layered.baseDirectory).fileName();
    const auto clientJar = layered.baseDirectory + '/' + baseJarName + ".jar";
    // patched 启动器（Forge/NeoForge）由 BootstrapLauncher 从 library_directory 取
    // 自己的客户端，原版 jar 不进入 classpath；Fabric、Quilt 与 LiteLoader
    // 仍需要原版 jar。
    if (!usesInstallerBootstrapper(data)) {
        if (!QFileInfo(clientJar).isFile()) missing << baseJarName + ".jar";
        classpath << clientJar;
    }
    // 依赖库与原生库都来自同一次架构选择（plan），避免各模块自行解释平台与架构；
    // 旧格式的 natives 映射与 classifiers 也由同一次选择产出。
    // 旧式 classifier 原生库只有压缩包、没有可加载的 artifact，按官方启动器行为
    // 只解压到原生库目录，不放进 classpath；现代带 artifact 的 natives 条目保留。
    QSet<QString> nativeOnlyPaths;
    for (const auto &item : data.value("libraries").toArray()) {
        const auto library = item.toObject();
        // 优先取 downloads.classifiers 的声明；加载器层（Legacy Fabric 的 LWJGL 2
        // 兼容条目）只有 Maven 坐标、url 与 natives 映射，按坐标与 classifier 推导。
        const auto native =
            legacy::nativeArtifactPath(library, mcmeta::platformName(), plan.gameArchitecture);
        if (!native.isEmpty()) nativeOnlyPaths.insert(native);
    }
    for (const auto &entry : plan.libraries.libraries) {
        if (!mcmeta::safeRelative(entry.path)) {
            missing << (entry.name.isEmpty() ? entry.path : entry.name);
            continue;
        }
        const auto full = gameRoot + "/libraries/" + entry.path;
        if (!QFileInfo(full).isFile())
            missing << (entry.name.isEmpty() ? entry.path : entry.name);
        if (!nativeOnlyPaths.contains(entry.path)) classpath << full;
        if (entry.native) natives << full;
    }
    if (!missing.isEmpty())
        return failed(QStringLiteral("启动所需文件缺失：%1").arg(missing.join("、")));
    if (cancelled()) return aborted();

    // 原生库按游戏运行架构分目录解压，避免上一次不同架构的 .so/.dll 被混入。
    // 解压先进同级临时目录，全部成功后才替换；失败或取消时保留上一次的原生库与存档。
    const auto nativesDir =
        instance.filePath(".launcher/natives/" + versionId + "-" + plan.gameArchitecture);
    QString extractionError;
    const auto nativesResult = prepareNatives(natives, nativesDir, cancel, &extractionError);
    if (nativesResult == NativesPreparation::Cancelled) return aborted();
    if (nativesResult == NativesPreparation::Failed) {
        return failed(QStringLiteral("%1。已保留原有实例的原生库与存档；请检查磁盘空间后重试启动，"
                                     "或重新安装该版本后再试。")
                          .arg(extractionError));
    }
    if (cancelled()) return aborted();

    const auto legacyArguments = legacy::usesLegacyArguments(data);
    const bool modernArguments = data.value("arguments").toObject().value("game").isArray();
    if (!legacyArguments && !modernArguments)
        return failed(
            QStringLiteral("版本描述缺少启动参数（minecraftArguments 或 arguments.game）"));
    QString legacyHome;
    const bool legacyHomeIsolation = legacyArguments && legacy::usesPre16Assets(data);
    if (legacyHomeIsolation) {
        if (cancelled()) return aborted();
        QString homeError;
        if (!prepareLegacyHome(instance.absolutePath(), &legacyHome, &homeError))
            return failed(homeError);
        if (cancelled()) return aborted();
    }
    const auto assets = gameRoot + "/assets";
    QString assetError;
    bool assetsCancelled = false;
    const auto gameAssets = prepareLegacyAssets(gameRoot, instance.absolutePath(), data, cancel,
                                                &assetsCancelled, &assetError);
    if (assetsCancelled || cancelled()) return aborted();
    if (gameAssets.isEmpty()) return failed(assetError);
    QHash<QString, QString> context{
        {"natives_directory", QDir::toNativeSeparators(nativesDir)},
        {"classpath", classpath.join(QDir::listSeparator())},
        {"launcher_name", QStringLiteral("local-launcher")},
        {"launcher_version", QStringLiteral("0.1")},
        {"auth_player_name", request.username},
        {"version_name", data.value("id").toString(versionId)},
        {"game_directory", QDir::toNativeSeparators(instance.absolutePath())},
        {"assets_root", QDir::toNativeSeparators(assets)},
        {"library_directory", QDir::toNativeSeparators(gameRoot + "/libraries")},
        {"classpath_separator", QString(QDir::listSeparator())},
        {"assets_index_name", data.value("assetIndex").toObject().value("id").toString()},
        // 在线身份由微软登录提供；离线身份沿用玩家名推导的 UUID 与占位令牌。
        {"auth_uuid", request.uuid.isEmpty() ? offlineUuid(request.username) : request.uuid},
        {"auth_access_token",
         request.accessToken.isEmpty() ? QStringLiteral("0") : request.accessToken},
        {"auth_session", QStringLiteral("0")},
        {"clientid", request.clientId},
        {"auth_xuid", request.xuid},
        {"user_properties", QStringLiteral("{}")},
        {"user_type", request.userType.isEmpty() ? QStringLiteral("legacy") : request.userType},
        {"version_type", data.value("type").toString(QStringLiteral("release"))},
    };
    // 旧版把 assetsDir 指向虚拟资源目录（<assets>/virtual/<id>）或实例的
    // resources/，现代版本直接使用 <assets>。
    context.insert("game_assets", QDir::toNativeSeparators(gameAssets));
    const auto logging = data.value("logging").toObject().value("client").toObject();
    QStringList jvm;
    // 1.13 之前的描述没有 arguments.jvm：旧启动器提供的 JVM 参数由启动器补齐。
    if (legacyArguments) {
        jvm << QStringLiteral("-Djava.library.path=") + context.value("natives_directory");
        jvm << QStringLiteral("-Dminecraft.launcher.brand=") + context.value("launcher_name");
        jvm << QStringLiteral("-Dminecraft.launcher.version=") + context.value("launcher_version");
        if (legacyHomeIsolation)
            jvm << QStringLiteral("-Duser.home=") + QDir::toNativeSeparators(legacyHome);
    }
    if (!logging.isEmpty()) {
        const auto id = logging.value("file").toObject().value("id").toString();
        const auto path = assets + "/log_configs/" + id;
        if (!mcmeta::safeRelative(id) || id.contains('/') || !QFileInfo(path).isFile())
            return failed(QStringLiteral("缺少日志配置 %1").arg(id));
        context.insert("path", QDir::toNativeSeparators(path));
        jvm << expand(logging.value("argument").toString(), context);
    }
    if (legacyArguments) {
        jvm << QStringLiteral("-cp") << context.value("classpath");
    } else {
        jvm << arguments(data.value("arguments").toObject().value("jvm").toArray(), context);
    }
    const auto mainClass = data.value("mainClass").toString();
    if (mainClass.isEmpty()) return failed(QStringLiteral("版本描述缺少主类"));
    QStringList gameArgs;
    if (legacyArguments) {
        for (const auto &token :
             legacy::splitArguments(data.value("minecraftArguments").toString()))
            gameArgs << expand(token, context);
    } else {
        gameArgs = arguments(data.value("arguments").toObject().value("game").toArray(), context);
    }
    QStringList commandLine = jvm;
    commandLine << mainClass;
    commandLine << gameArgs;
    commandLine << request.extraArguments;
    if (cancelled()) return aborted();

    const auto logDir = instance.filePath("logs");
    QDir().mkpath(logDir);
    LaunchPreparation preparation;
    preparation.ready = true;
    preparation.javaExecutable = request.javaExecutable;
    preparation.arguments = commandLine;
    preparation.workingDirectory = instance.absolutePath();
    preparation.commandLine = request.javaExecutable + ' ' + commandLine.join(' ');
    preparation.logFilePath = logDir + "/launcher-" + timestamp() + ".log";
    preparation.startMarkers = startMarkers;
    // 旧版在 Windows 读 %APPDATA%，其余平台读 user.home；一起指向实例内的 home。
    // 环境在准备线程按值快照，由拥有 QProcess 的线程应用。
    auto processEnvironment = QProcessEnvironment::systemEnvironment();
    if (legacyHomeIsolation) {
        processEnvironment.insert(QStringLiteral("APPDATA"),
                                  QDir::toNativeSeparators(legacyHome));
        processEnvironment.insert(QStringLiteral("HOME"), QDir::toNativeSeparators(legacyHome));
    }
    preparation.processEnvironment = processEnvironment;
    preparation.gameArchitecture = plan.gameArchitecture;
    preparation.runtimeChoice = gameRuntimeChoiceName(plan.choice);
    preparation.translated = plan.translated;
    return preparation;
}

void GameLauncher::beginPreparation()
{
    // 新一次准备开始时清空上一轮的阶段与日志状态：失败诊断不会看到上一轮的日志路径
    // 或输出。QProcess 不在这里创建或触碰。
    starting = false;
    startingReported = false;
    sawStartMarker = false;
    reported = false;
    tail.clear();
    pendingLog.clear();
    activeStartMarkers.clear();
    plannedArchitecture.clear();
    runtimeChoiceName.clear();
    translatedLaunch = false;
    command.clear();
    logFilePath.clear();
    emit phaseChanged(LaunchPhase::Preparing, QStringLiteral("正在准备启动参数"));
}

void GameLauncher::startPrepared(const LaunchPreparation &preparation)
{
    startPrepared(preparation, false);
}

void GameLauncher::startPrepared(const LaunchPreparation &preparation, bool waitForStarted)
{
    if (!preparation.ready) {
        if (!preparation.cancelled) fail(preparation.error);
        return;
    }
    if (running()) {
        fail(QStringLiteral("游戏已经在运行"));
        return;
    }
    activeStartMarkers = preparation.startMarkers;
    plannedArchitecture = preparation.gameArchitecture;
    runtimeChoiceName = preparation.runtimeChoice;
    translatedLaunch = preparation.translated;
    logFilePath = preparation.logFilePath;
    command = preparation.commandLine;
    process->setProgram(preparation.javaExecutable);
    process->setArguments(preparation.arguments);
    process->setWorkingDirectory(preparation.workingDirectory);
    process->setProcessChannelMode(QProcess::MergedChannels);
    process->setProcessEnvironment(preparation.processEnvironment);
#ifdef Q_OS_UNIX
    // 让游戏进程自成一个会话：完全退出模式交还进程后，它不依赖启动器的终端与会话。
    process->setChildProcessModifier([] { ::setsid(); });
#endif
    starting = true;
    startingReported = false;
    process->start();
    // 界面路径不等待进程开始：QProcess 的 started/finished/errorOccurred 都由事件循环
    // 在拥有 QProcess 的线程上送达，界面线程不会被慢启动卡住。
    if (!waitForStarted) return;
    if (!process->waitForStarted(10000)) {
        fail(QStringLiteral("无法启动 Java：%1").arg(process->errorString()));
        return;
    }
    emitStartingOnce();
}

void GameLauncher::start(const LaunchRequest &request)
{
    if (running()) {
        fail(QStringLiteral("游戏已经在运行"));
        return;
    }
    beginPreparation();
    const auto environment = runtimeEnvironmentInjected ? runtimeEnvironment
                                                        : RuntimeEnvironment::detected();
    startPrepared(prepareLaunch(request, environment, {}), true);
}

void GameLauncher::handleStarted()
{
    emitStartingOnce();
}

void GameLauncher::emitStartingOnce()
{
    if (!starting || reported || startingReported) return;
    startingReported = true;
    emit phaseChanged(LaunchPhase::Starting,
                      QStringLiteral("游戏进程已创建，等待运行信号"));
}

void GameLauncher::handleOutput()
{
    if (!process) return;
    const auto bytes = process->readAllStandardOutput();
    if (bytes.isEmpty()) return;
    tail.append(bytes);
    appendOutput(bytes);
    if (!sawStartMarker) {
        // 在累计的 tail 上匹配：运行标记可能正好被两次读取的边界切开。
        const auto text = QString::fromUtf8(tail);
        for (const auto &marker : activeStartMarkers) {
            if (text.contains(marker)) {
                sawStartMarker = true;
                emit phaseChanged(LaunchPhase::Running, QStringLiteral("游戏已启动"));
                break;
            }
        }
    }
    if (tail.size() > 16 * 1024) tail = tail.right(16 * 1024);
}

void GameLauncher::handleFinished(int exitCode, QProcess::ExitStatus status)
{
    handleOutput();
    flushLog();
    starting = false;
    startingReported = false;
    if (reported) return;
    if (sawStartMarker) {
        sawStartMarker = false;
        emit phaseChanged(LaunchPhase::Exited,
                          QStringLiteral("游戏已退出（代码 %1）").arg(exitCode));
        return;
    }
    const auto text = redactSecrets(QString::fromUtf8(tail)).trimmed();
    const auto reason = status == QProcess::CrashExit
        ? QStringLiteral("游戏进程异常结束")
        : QStringLiteral("游戏提前退出（代码 %1）").arg(exitCode);
    sawStartMarker = false;
    emit phaseChanged(LaunchPhase::Failed,
                      text.isEmpty() ? reason : reason + "\n" + text.right(600));
}
