#include "launch.h"
#include "i18n.h"

#include "componentjars.h"
#include "componentstate.h"
#include "gameruntime.h"
#include "legacy.h"
#include "lwjglcomponents.h"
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
#include <QSaveFile>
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

// 受管组合 OptiFine 模组（Forge/NeoForge 组合）：组件缓存 blobs/<optiFineHash>.jar 是
// 权威内容，mods/<optiFineMod> 是加载器实际读取的位置。启用的 OptiFine 必须让 mods 里
// 存在内容一致的受管文件，否则 OptiFine 会静默不生效；禁用或未启用时，受管文件不能
// 继续留在 mods 里被加载器加载。只动当前实例自己的 mods 与缓存，不碰其他实例与
// 玩家自己的模组；同名不同内容的文件视为冲突，不覆盖。
QString fileSha256(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file)) return {};
    return QString::fromLatin1(hash.result().toHex());
}

bool syncManagedOptiFineMod(const components::Plan &plan, const QString &instanceDirectory,
                            QString *error)
{
    if (plan.optiFineMod.size() == 0 || plan.optiFineHash.size() == 0) return true;
    const auto pureName = !plan.optiFineMod.contains('/') && !plan.optiFineMod.contains('\\')
        && plan.optiFineMod != QStringLiteral(".") && plan.optiFineMod != QStringLiteral("..");
    static const QRegularExpression lowerHex64(QStringLiteral("^[a-f0-9]{64}$"));
    if (!pureName || plan.optiFineMod != QFileInfo(plan.optiFineMod).fileName()
        || !lowerHex64.match(plan.optiFineHash).hasMatch()) {
        *error = i18n::text("launch.managed_mod.error.invalid_record");
        return false;
    }
    // 路径边界：只写、只删本实例目录内的普通文件。实例目录、mods、组件缓存目录或
    // 受管文件任何一层是符号链接/非目录/非普通文件时拒绝，避免借链接写到或删到实例外。
    const auto instanceRoot = QDir::cleanPath(instanceDirectory);
    if (instanceDirectory.size() == 0 || instanceRoot.size() == 0) {
        *error = i18n::text("launch.managed_mod.error.instance_dir_unavailable");
        return false;
    }
    const QFileInfo instanceInfo(instanceRoot);
    if (!instanceInfo.isDir() || instanceInfo.isSymLink()) {
        *error = i18n::text("launch.managed_mod.error.instance_dir_unavailable_detail")
                     .arg(instanceDirectory);
        return false;
    }
    const auto modsDir = QDir(instanceRoot).filePath(QStringLiteral("mods"));
    const QFileInfo modsInfo(modsDir);
    if (modsInfo.isSymLink() || (modsInfo.exists() && !modsInfo.isDir())) {
        *error = i18n::text("launch.managed_mod.error.mods_dir_unavailable")
                     .arg(modsDir);
        return false;
    }
    for (const auto &relative : {QStringLiteral(".launcher"),
                                 QStringLiteral(".launcher/components"),
                                 QStringLiteral(".launcher/components/blobs")}) {
        const auto path = QDir(instanceRoot).filePath(relative);
        const QFileInfo info(path);
        if (info.isSymLink() || (info.exists() && !info.isDir())) {
            *error = i18n::text("launch.managed_mod.error.component_cache_unavailable")
                         .arg(path);
            return false;
        }
    }
    const auto target = QDir(modsDir).filePath(plan.optiFineMod);
    const QFileInfo targetInfo(target);
    if (targetInfo.isSymLink()) {
        *error = i18n::text("launch.managed_mod.error.target_is_symlink").arg(plan.optiFineMod);
        return false;
    }
    const auto blob = components::artifactPath(instanceRoot, plan.optiFineHash);
    const QFileInfo blobInfo(blob);
    if (blobInfo.isSymLink() || (blobInfo.exists() && !blobInfo.isFile())) {
        *error = i18n::text("launch.managed_mod.error.cache_not_regular_file");
        return false;
    }
    const auto enabled = plan.optiFine.size() > 0 && plan.disabledOptiFine != plan.optiFine;
    if (enabled) {
        if (targetInfo.exists()) {
            if (!targetInfo.isFile()) {
                *error = i18n::text("launch.managed_mod.error.target_not_regular_file")
                             .arg(plan.optiFineMod);
                return false;
            }
            if (fileSha256(target) == plan.optiFineHash) return true;
            *error = i18n::text("launch.managed_mod.error.existing_file_conflict")
                         .arg(plan.optiFine, plan.optiFineMod);
            return false;
        }
        if (blob.size() == 0 || !blobInfo.isFile()) {
            *error = i18n::text("launch.managed_mod.error.cache_missing")
                         .arg(plan.optiFine, plan.optiFineHash.left(12));
            return false;
        }
        if (fileSha256(blob) != plan.optiFineHash) {
            *error = i18n::text("launch.managed_mod.error.cache_corrupted");
            return false;
        }
        if (!QDir().mkpath(modsDir) || QFileInfo(modsDir).isSymLink()) {
            *error = i18n::text("launch.managed_mod.error.create_mods_dir_failed").arg(modsDir);
            return false;
        }
        QFile input(blob);
        if (!input.open(QIODevice::ReadOnly)) {
            *error = i18n::text("launch.managed_mod.error.read_cache_failed").arg(blob, input.errorString());
            return false;
        }
        QSaveFile output(target);
        if (!output.open(QIODevice::WriteOnly)) {
            *error = i18n::text("launch.managed_mod.error.write_mod_failed").arg(target, output.errorString());
            return false;
        }
        // 分块复制，不把整份模组读入内存；按实际写入的字节累计 SHA256，提交前核对
        // 写入内容与记录的受管哈希一致，失败时 QSaveFile 不替换目标文件。
        const auto sourceSize = input.size();
        QCryptographicHash copied(QCryptographicHash::Sha256);
        QByteArray buffer;
        buffer.resize(64 * 1024);
        qint64 total = 0;
        bool copyOk = sourceSize >= 0;
        while (copyOk) {
            const auto got = input.read(buffer.data(), buffer.size());
            if (got < 0 || (got == 0 && input.error() != QFileDevice::NoError)) {
                copyOk = false;
                break;
            }
            if (got == 0) break;
            qint64 offset = 0;
            while (offset < got) {
                const auto wrote = output.write(buffer.constData() + offset, got - offset);
                if (wrote <= 0) {
                    copyOk = false;
                    break;
                }
                offset += wrote;
            }
            if (!copyOk) break;
            copied.addData(buffer.constData(), got);
            total += got;
        }
        const auto copiedHash = QString::fromLatin1(copied.result().toHex());
        if (!copyOk || total != sourceSize || copiedHash != plan.optiFineHash) {
            const auto reason = output.errorString();
            output.cancelWriting();
            *error = i18n::text("launch.managed_mod.error.write_verify_failed")
                         .arg(target, reason);
            return false;
        }
        if (!output.commit()) {
            const auto reason = output.errorString();
            output.cancelWriting();
            *error = i18n::text("launch.managed_mod.error.write_mod_failed").arg(target, reason);
            return false;
        }
        if (fileSha256(target) != plan.optiFineHash) {
            QFile::remove(target);
            *error = i18n::text("launch.managed_mod.error.post_write_verify_failed")
                         .arg(target);
            return false;
        }
        return true;
    }
    // 未启用或已禁用：受管文件若仍在 mods 里会被加载器加载，需要移出；缓存保留供再次启用。
    // 只删除内容哈希与受管记录一致的普通文件；玩家自己的同名文件、符号链接和实例外文件不动。
    if (targetInfo.exists() && targetInfo.isFile() && fileSha256(target) == plan.optiFineHash) {
        if (!QFile::remove(target)) {
            *error = i18n::text("launch.managed_mod.error.remove_disabled_mod_failed")
                         .arg(target);
            return false;
        }
    }
    return true;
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
        *error = i18n::text("launch.natives.error.create_staging_failed").arg(staging);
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
        *error = i18n::text("launch.natives.error.stash_previous_failed").arg(nativesDirectory);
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
        *error = i18n::text("launch.natives.error.move_into_place_failed").arg(nativesDirectory);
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
        result += i18n::text("launch.redact.hidden");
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
        *error = i18n::text("launch.legacy_assets.error.objects_missing").arg(missing.mid(0, 8).join(i18n::text("launch.separator.list")));
        return {};
    }
    if (!failed.isEmpty()) {
        *error = i18n::text("launch.legacy_assets.error.create_dir_failed")
                     .arg(target, failed.mid(0, 8).join(i18n::text("launch.separator.list")));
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
        *error = i18n::text("launch.legacy_home.error.create_data_dir_failed").arg(root);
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
            *error = i18n::text("launch.legacy_home.error.prepare_dir_failed").arg(path);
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
        fail(i18n::text("launch.start.error.java_launch_failed").arg(process->errorString()),
             LaunchFailureKind::JavaStartFailed);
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

void GameLauncher::fail(const QString &detail, LaunchFailureKind kind)
{
    if (reported) return;
    reported = true;
    starting = false;
    startingReported = false;
    sawStartMarker = false;
    lastFailureKind = kind;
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

    // 版本组件方案：方案里的版本目录是应用组件后的生效目录；旧调用没有方案时
    // 退回请求里的版本目录，原版启动行为保持不变。
    const auto componentPlan = request.components;
    const auto versionDirectory = componentPlan.versionDirectory.size() == 0
        ? request.versionDirectory
        : componentPlan.versionDirectory;
    const QDir version(versionDirectory);
    if (!version.exists())
        return failed(i18n::text("launch.prepare.error.version_dir_missing").arg(versionDirectory));
    const auto versionId = version.dirName();
    mcmeta::LayeredVersion layered;
    QString error;
    if (!mcmeta::resolveVersion(version.absolutePath(), &layered, &error))
        return failed(error);
    if (cancelled()) return aborted();
    const auto gameRoot = mcmeta::gameRootFor(version.absolutePath());
    if (gameRoot.isEmpty())
        return failed(i18n::text("launch.error.game_root_unknown"));
    // 应用 LWJGL 组件：在运行架构与依赖库计算之前把版本元数据里的 LWJGL 换成目标
    // 版本库（空 = 随版本，不改动）；之后重新计算架构与依赖，原生库也按新结果解压。
    auto data = layered.data;
    // 目标版本与版本当前生效的 LWJGL 相同时无需替换（例如记录里仍写着当前版本）。
    if (componentPlan.lwjgl.trimmed().size() > 0
        && componentPlan.lwjgl.trimmed() != components::lwjglVersion(data)) {
        QString lwjglError;
        if (!components::applyLwjgl(&data, gameRoot, componentPlan.lwjgl.trimmed(), &lwjglError)) {
            if (cancelled()) return aborted();
            return failed(i18n::text("launch.prepare.error.apply_lwjgl_failed")
                              .arg(componentPlan.lwjgl.trimmed(),
                                   lwjglError.size() == 0
                                       ? i18n::text("launch.prepare.error.no_compatible_lwjgl")
                                       : lwjglError));
        }
        if (cancelled()) return aborted();
    }
    // 现代版本只在渲染初始化完成后把图集创建写入日志；旧格式版本只认资源与窗口
    // 初始化之后才会出现的信号，未知旧版没有命中时保守按启动失败处理。
    const auto startMarkers = legacy::usesLegacyArguments(data) ? legacyStartMarkers
                                                                : modernStartMarkers;
    // resolveVersion 已把继承层合并成可启动的元数据（工单 20），无需再拒绝继承版本。
    // 先确定游戏运行架构：Java、依赖库与原生库都按它核对，同一进程内不混用架构。
    // 应用 LWJGL 之后重新计算：换入的库参与架构与依赖选择。
    const auto plan = planGameRuntime(data, environment);
    if (!plan.usable())
        return failed(i18n::text("launch.prepare.error.no_usable_runtime_architecture")
                          .arg(plan.missing.join('\n'), plan.notes.join('\n')));
    if (cancelled()) return aborted();
    const QDir instance(request.instanceDirectory);
    if (!instance.exists() && !QDir().mkpath(request.instanceDirectory))
        return failed(i18n::text("launch.prepare.error.create_instance_dir_failed").arg(request.instanceDirectory));
    {
        // 受管组合 OptiFine 模组：按方案补齐或移出实例 mods 下的受管文件，不静默失效或生效。
        QString modError;
        if (!syncManagedOptiFineMod(componentPlan, instance.absolutePath(), &modError))
            return failed(modError);
        if (cancelled()) return aborted();
    }
    if (!QFileInfo(request.javaExecutable).isFile())
        return failed(i18n::text("launch.prepare.error.java_runtime_missing").arg(request.javaExecutable));
    {
        // Java 与原生库必须属于同一架构；未知架构不能当成已核对。
        const auto javaArch = javaRuntimeArchitecture(request.javaExecutable);
        if (plan.translated) {
            if (javaArch.isEmpty())
                return failed(
                    i18n::text("launch.error.java_arch_x86_64_unconfirmed"));
            if (javaArch != QStringLiteral("x86_64"))
                return failed(i18n::text("launch.prepare.error.translated_java_arch_mismatch")
                                  .arg(javaArch));
        } else if (!javaArch.isEmpty() && javaArch != plan.gameArchitecture) {
            return failed(i18n::text("launch.error.java_arch_mismatch")
                              .arg(plan.gameArchitecture, javaArch));
        }
    }
    if (request.username.trimmed().isEmpty())
        return failed(i18n::text("launch.prepare.error.offline_username_missing"));
    if (cancelled()) return aborted();

    QStringList classpath;
    QStringList natives;
    QStringList missing;
    // 客户端 jar 与版本目录同名（旧导入目录的目录名可能与描述里的 id 不同）。
    const auto baseJarName = QFileInfo(layered.baseDirectory).fileName();
    const auto baseJar = layered.baseDirectory + '/' + baseJarName + ".jar";
    // patched 启动器（Forge/NeoForge）由 BootstrapLauncher 从 library_directory 取
    // 自己的客户端，原版 jar 不进入 classpath；Fabric、Quilt 与 LiteLoader
    // 仍需要原版 jar。
    const bool bootstrap = usesInstallerBootstrapper(data);
    const bool mergeClient = components::hasCoreChange(componentPlan);
    // 声明的核心补丁/替换要合并进原版客户端：BootstrapLauncher 不使用原版客户端，
    // 合并结果不会进入实际启动，不能静默当作已生效；报明原因并提示切换加载器或移除。
    if (mergeClient && bootstrap) {
        const auto loaderName = componentPlan.loader == QStringLiteral("neoforge")
            ? QStringLiteral("NeoForge")
            : componentPlan.loader == QStringLiteral("forge")
                ? QStringLiteral("Forge")
                : (layered.loaderName.size() > 0 ? layered.loaderName
                                                 : QStringLiteral("Forge/NeoForge"));
        return failed(i18n::text("launch.prepare.error.bootstrap_core_change_unsupported")
                          .arg(loaderName));
    }
    if (!bootstrap) {
        if (!QFileInfo(baseJar).isFile()) missing << baseJarName + ".jar";
        classpath << baseJar;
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
        return failed(i18n::text("launch.prepare.error.required_files_missing").arg(missing.join(i18n::text("launch.separator.list"))));
    if (cancelled()) return aborted();
    // 核心补丁与核心替换：合并结果必须取代 classpath 中原有的客户端 JAR（原版或替换），
    // 共享的原版客户端 JAR 只读不改；合成缓存只写在实例自己的 .launcher/components 下。
    if (mergeClient) {
        QString mergedJar;
        QString mergeError;
        const auto isCancelled = [&cancel] { return cancel && cancel->isCancelled(); };
        if (!components::prepareClient(componentPlan, instance.absolutePath(), baseJar, &mergedJar,
                                       &mergeError, isCancelled)) {
            if (cancelled()) return aborted();
            return failed(i18n::text("launch.prepare.error.prepare_client_patch_failed")
                              .arg(mergeError.size() == 0 ? i18n::text("launch.prepare.error.client_merge_failed")
                                                          : mergeError));
        }
        if (cancelled()) return aborted();
        if (mergedJar.size() == 0 || !QFileInfo(mergedJar).isFile())
            return failed(i18n::text("launch.prepare.error.merged_client_jar_missing"));
        if (classpath.size() == 0 || classpath.first() != baseJar)
            return failed(i18n::text("launch.prepare.error.merged_client_not_primary"));
        classpath[0] = mergedJar;
    }

    // 原生库按游戏运行架构分目录解压，避免上一次不同架构的 .so/.dll 被混入。
    // 解压先进同级临时目录，全部成功后才替换；失败或取消时保留上一次的原生库与存档。
    const auto nativesDir =
        instance.filePath(".launcher/natives/" + versionId + "-" + plan.gameArchitecture);
    QString extractionError;
    const auto nativesResult = prepareNatives(natives, nativesDir, cancel, &extractionError);
    if (nativesResult == NativesPreparation::Cancelled) return aborted();
    if (nativesResult == NativesPreparation::Failed) {
        return failed(i18n::text("launch.prepare.error.natives_extract_failed")
                          .arg(extractionError));
    }
    if (cancelled()) return aborted();

    const auto legacyArguments = legacy::usesLegacyArguments(data);
    const bool modernArguments = data.value("arguments").toObject().value("game").isArray();
    if (!legacyArguments && !modernArguments)
        return failed(
            i18n::text("launch.prepare.error.arguments_missing"));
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
            return failed(i18n::text("launch.prepare.error.logging_config_missing").arg(id));
        context.insert("path", QDir::toNativeSeparators(path));
        jvm << expand(logging.value("argument").toString(), context);
    }
    if (legacyArguments) {
        jvm << QStringLiteral("-cp") << context.value("classpath");
    } else {
        jvm << arguments(data.value("arguments").toObject().value("jvm").toArray(), context);
    }
    const auto mainClass = data.value("mainClass").toString();
    if (mainClass.isEmpty()) return failed(i18n::text("launch.prepare.error.main_class_missing"));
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
    lastFailureKind = LaunchFailureKind::None;
    emit phaseChanged(LaunchPhase::Preparing, i18n::text("launch.phase.preparing"));
}

void GameLauncher::startPrepared(const LaunchPreparation &preparation)
{
    startPrepared(preparation, false);
}

void GameLauncher::startPrepared(const LaunchPreparation &preparation, bool waitForStarted)
{
    if (!preparation.ready) {
        // 外部准备错误不是 Java 进程失败：类别保持 None，界面沿用原因文本兜底。
        if (!preparation.cancelled) fail(preparation.error, LaunchFailureKind::None);
        return;
    }
    if (running()) {
        fail(i18n::text("launch.start.error.already_running"), LaunchFailureKind::None);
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
        fail(i18n::text("launch.start.error.java_launch_failed").arg(process->errorString()),
             LaunchFailureKind::JavaStartFailed);
        return;
    }
    emitStartingOnce();
}

void GameLauncher::start(const LaunchRequest &request)
{
    if (running()) {
        fail(i18n::text("launch.start.error.already_running"), LaunchFailureKind::None);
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
                      i18n::text("launch.phase.starting"));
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
                emit phaseChanged(LaunchPhase::Running, i18n::text("launch.phase.running"));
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
                          i18n::text("launch.phase.exited").arg(exitCode));
        return;
    }
    const auto text = redactSecrets(QString::fromUtf8(tail)).trimmed();
    const auto reason = status == QProcess::CrashExit
        ? i18n::text("launch.phase.crashed")
        : i18n::text("launch.phase.exited_early").arg(exitCode);
    sawStartMarker = false;
    // 类别由进程退出方式决定，不受日志内容影响；日志只用于补充可读原因。
    lastFailureKind = status == QProcess::CrashExit ? LaunchFailureKind::Crashed
                                                     : LaunchFailureKind::ExitedEarly;
    emit phaseChanged(LaunchPhase::Failed,
                      text.isEmpty() ? reason : reason + "\n" + text.right(600));
}
