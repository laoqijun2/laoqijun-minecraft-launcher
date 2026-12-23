#include "forgeinstall.h"

#include "install.h"
#include "java.h"
#include "loader.h"
#include "neoforgeinstall.h"
#include "neoforgemeta.h"
#include "versionmeta.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSaveFile>
#include <QSet>
#include <QCryptographicHash>

namespace {

constexpr int kInstallerTimeoutMs = 20 * 60 * 1000;
constexpr int kOutputTailBytes = 64 * 1024;
constexpr int kErrorTailBytes = 4000;

bool safeProfileId(const QString &id)
{
    if (id.isEmpty() || id.size() > 160) return false;
    for (const auto ch : id) {
        const auto c = ch.toLatin1();
        const bool allowed = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!allowed) return false;
    }
    return !id.contains(QStringLiteral("..")) && !id.startsWith(QLatin1Char('-'));
}

QString timestampKey()
{
    return QString::number(QDateTime::currentMSecsSinceEpoch());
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

bool sha1OfFile(const QString &path, QByteArray *sha1)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    QCryptographicHash hash(QCryptographicHash::Sha1);
    if (!hash.addData(&file)) return false;
    *sha1 = hash.result().toHex();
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

// Forge 的版本描述继承原版：主类被替换、依赖库追加、启动参数按层追加。
// 这里只核对 Forge 安装器应当写出的结构，启动时的合并由版本描述读取方负责。
bool verifyForgeLayer(const QString &profilePath, const QString &expectedGameVersion,
                      const QString &librariesRoot, QJsonObject *profile, QStringList *issues)
{
    QJsonObject data;
    QString readError;
    if (!mcmeta::readObject(profilePath, &data, &readError)) {
        addIssue(issues, readError);
        return false;
    }
    if (profile) *profile = data;
    if (data.value(QStringLiteral("mainClass")).toString().trimmed().isEmpty())
        addIssue(issues, QStringLiteral("版本描述缺少主类"));
    const auto inherits = data.value(QStringLiteral("inheritsFrom")).toString();
    if (inherits.isEmpty())
        addIssue(issues, QStringLiteral("Forge 版本描述没有继承原版游戏版本"));
    else if (!expectedGameVersion.isEmpty() && inherits != expectedGameVersion)
        addIssue(issues, QStringLiteral("Forge 版本描述继承 %1，与目标游戏版本 %2 不匹配")
                             .arg(inherits, expectedGameVersion));
    const auto arguments = data.value(QStringLiteral("arguments")).toObject();
    if (!arguments.value(QStringLiteral("game")).isArray()
        || !arguments.value(QStringLiteral("jvm")).isArray())
        addIssue(issues, QStringLiteral("版本描述缺少游戏或 JVM 启动参数"));
    const auto libraries = data.value(QStringLiteral("libraries")).toArray();
    if (libraries.isEmpty())
        addIssue(issues, QStringLiteral("版本描述没有依赖库"));
    for (const auto &entry : libraries) {
        const auto library = entry.toObject();
        if (!mcmeta::appliesToThisPlatform(library)) continue;
        const auto artifact = library.value(QStringLiteral("downloads")).toObject()
                                  .value(QStringLiteral("artifact")).toObject();
        const auto path = artifact.value(QStringLiteral("path")).toString();
        if (path.isEmpty() || !mcmeta::safeRelative(path)) {
            addIssue(issues, QStringLiteral("依赖库 %1 的路径无效")
                                 .arg(library.value(QStringLiteral("name")).toString()));
            continue;
        }
        const auto full = QDir(librariesRoot).filePath(path);
        if (!QFileInfo(full).isFile()) {
            addIssue(issues, QStringLiteral("缺少依赖库 %1").arg(path));
            continue;
        }
        if (!fileMatches(full, artifact.value(QStringLiteral("sha1")).toString(),
                         artifact.value(QStringLiteral("size")).toInteger(-1)))
            addIssue(issues, QStringLiteral("依赖库内容校验未通过 %1").arg(path));
    }
    return issues->isEmpty();
}

QString stagingVersionDirectory(const QString &staging)
{
    return QDir(staging).filePath(QStringLiteral("versions"));
}

// 官方安装器要求目标目录里已有一个启动器配置，否则拒绝安装。
QByteArray launcherProfileMarker()
{
    return QByteArrayLiteral("{\"profiles\":{},\"settings\":{},\"version\":3}\n");
}

bool promoteStagedVersion(const QString &staging, const QString &gameRoot,
                          const QString &profileId, LoaderKind kind, QString *error)
{
    QDir root(gameRoot);
    const auto markerDir = root.filePath(QStringLiteral(".launcher/")
                                         + loaderKindKey(kind));
    if (!QDir().mkpath(markerDir)) {
        *error = QStringLiteral("无法建立安装标记目录 %1").arg(markerDir);
        return false;
    }
    const auto marker = QDir(markerDir).filePath(profileId + QStringLiteral(".promoting"));

    const auto stagedVersion = QDir(staging).filePath(QStringLiteral("versions/") + profileId);
    const auto stagedLibraries = QDir(staging).filePath(QStringLiteral("libraries"));
    const auto targetVersion = root.filePath(QStringLiteral("versions/") + profileId);
    const auto targetLibraries = root.filePath(QStringLiteral("libraries"));

    // 发布前先核对全部共享依赖库：已存在且 SHA1 相同才复用，SHA1 不同则视为
    // 冲突。发现任何冲突时一个文件都不动，现有实例保持可用；不能只比大小，
    // 同大小不同内容同样会破坏已有加载器实例。
    struct StagedLibrary {
        QString relative;
        QByteArray sha1;
        qint64 size = -1;
        bool reuse = false;
    };
    QVector<StagedLibrary> stagedFiles;
    QSet<QString> seen;
    if (QFileInfo(stagedLibraries).isDir()) {
        QDirIterator it(stagedLibraries, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            const auto relative = QDir(stagedLibraries).relativeFilePath(it.filePath());
            if (relative.isEmpty() || !mcmeta::safeRelative(relative)) {
                *error = QStringLiteral("安装器写出的依赖库路径无效：%1").arg(relative);
                return false;
            }
            if (seen.contains(relative)) continue;
            seen.insert(relative);
            const auto source = QDir(stagedLibraries).filePath(relative);
            QByteArray expected;
            if (!sha1OfFile(source, &expected)) {
                *error = QStringLiteral("无法读取暂存依赖库 %1").arg(relative);
                return false;
            }
            const auto target = QDir(targetLibraries).filePath(relative);
            bool reuse = false;
            if (QFileInfo::exists(target) || QFileInfo(target).isSymLink()) {
                if (!QFileInfo(target).isFile()) {
                    *error = QStringLiteral("共享依赖库路径已存在且不是普通文件，未覆盖：%1")
                                 .arg(relative);
                    return false;
                }
                QByteArray actual;
                if (!sha1OfFile(target, &actual)
                    || actual.compare(expected, Qt::CaseInsensitive) != 0) {
                    *error = QStringLiteral("共享依赖库已存在且内容不同，未覆盖：%1").arg(relative);
                    return false;
                }
                reuse = true;
            }
            stagedFiles.append(StagedLibrary{relative, expected, QFileInfo(source).size(), reuse});
        }
    }

    if (!writeFile(marker, QByteArray::number(QDateTime::currentMSecsSinceEpoch()), error))
        return false;

    // 版本目录整体替换：旧目录先移到安装标记目录，发布失败时恢复。
    QString backup;
    QDir().mkpath(root.filePath(QStringLiteral("versions")));
    if (QFileInfo(targetVersion).exists()) {
        backup = QDir(markerDir).filePath(profileId + QStringLiteral(".old-") + timestampKey());
        if (!QDir().rename(targetVersion, backup)) {
            QFile::remove(marker);
            *error = QStringLiteral("无法替换已有的版本目录 %1").arg(targetVersion);
            return false;
        }
    }
    if (!QDir().rename(stagedVersion, targetVersion)) {
        if (!backup.isEmpty()) QDir().rename(backup, targetVersion);
        QFile::remove(marker);
        *error = QStringLiteral("无法发布版本目录 %1").arg(targetVersion);
        return false;
    }

    QString moveError;
    QStringList published;
    for (const auto &library : stagedFiles) {
        const auto source = QDir(stagedLibraries).filePath(library.relative);
        const auto target = QDir(targetLibraries).filePath(library.relative);
        if (library.reuse) {
            // 预检后内容又被改动时同样不能覆盖未知库；保持旧库并安全失败。
            if (!fileMatches(target, QString::fromLatin1(library.sha1), library.size)) {
                moveError = QStringLiteral("共享依赖库已存在且内容不同，未覆盖：%1")
                                .arg(library.relative);
                break;
            }
            QFile::remove(source);
            continue;
        }
        if (!QDir().mkpath(QFileInfo(target).absolutePath())
            || !QFile::rename(source, target)) {
            moveError = QStringLiteral("无法发布依赖库 %1").arg(library.relative);
            break;
        }
        published << library.relative;
        if (!fileMatches(target, QString::fromLatin1(library.sha1), library.size)) {
            moveError = QStringLiteral("已发布依赖库校验未通过 %1").arg(library.relative);
            break;
        }
    }
    if (!moveError.isEmpty()) {
        // 撤销本次已发布的库（移回暂存目录，旧库从未被覆盖），恢复旧版本目录，
        // 再清理标记。旧 Forge/NeoForge 版本及其依赖保持不变，仍可启动。
        for (auto it = published.crbegin(); it != published.crend(); ++it) {
            const auto source = QDir(stagedLibraries).filePath(*it);
            const auto target = QDir(targetLibraries).filePath(*it);
            if (!QFileInfo::exists(target)) continue;
            if (!QDir().mkpath(QFileInfo(source).absolutePath())
                || !QFile::rename(target, source))
                QFile::remove(target);
        }
        QDir(targetVersion).removeRecursively();
        if (!backup.isEmpty()) QDir().rename(backup, targetVersion);
        QFile::remove(marker);
        *error = moveError;
        return false;
    }
    // 全部库已发布并校验通过，旧的版本目录备份现在才可以删除。
    if (!backup.isEmpty()) QDir(backup).removeRecursively();
    QFile::remove(marker);
    return true;
}

} // namespace

QString defaultForgeStagingRoot(const QString &gameRoot, const QString &mavenVersion,
                                LoaderKind kind)
{
    return QDir(gameRoot).filePath(QStringLiteral(".launcher/") + loaderKindKey(kind)
                                   + QStringLiteral("-staging/") + mavenVersion);
}

ForgeInstallerRunner forgeProcessRunner()
{
    return [](const QString &javaExecutable, const QString &installerJar,
              const QString &stagingDirectory, const QStringList &extraArguments,
              const std::function<void(const QString &)> &phase) -> ForgeInstallerRun {
        ForgeInstallerRun run;
        run.workingDirectory = stagingDirectory;
        QProcess process;
        process.setProgram(javaExecutable);
        process.setArguments(QStringList{QStringLiteral("-jar"), installerJar,
                                         QStringLiteral("--installClient"), stagingDirectory}
                             + extraArguments);
        process.setWorkingDirectory(stagingDirectory);
        process.setProcessChannelMode(QProcess::MergedChannels);
        if (phase) phase(QStringLiteral("正在运行官方 Forge 安装器…"));
        process.start();
        if (!process.waitForStarted(15000)) {
            run.started = false;
            run.error = process.errorString();
            return run;
        }
        QByteArray output;
        QElapsedTimer timer;
        timer.start();
        QString lastLine;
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
            const auto newline = output.lastIndexOf('\n');
            if (newline > 0 && phase) {
                const auto start = output.lastIndexOf('\n', newline - 1);
                const auto line = QString::fromUtf8(output.mid(start + 1, newline - start - 1))
                                      .trimmed();
                if (!line.isEmpty() && line != lastLine && line.size() < 200) {
                    lastLine = line;
                    phase(QStringLiteral("官方安装器：%1").arg(line));
                }
            }
        }
        output += process.readAllStandardOutput();
        run.exitCode = process.exitCode();
        run.output = output.right(kOutputTailBytes);
        return run;
    };
}

bool installForgeBuild(const ForgeBuild &build, const ForgeInstallSetup &setup,
                       ForgeInstallResult *result, QString *error)
{
    auto fail = [result, error](const QString &message) {
        result->ok = false;
        result->error = message;
        if (error) *error = message;
        return false;
    };
    *result = ForgeInstallResult{};
    if (error) error->clear();

    if (build.kind != LoaderKind::Forge && build.kind != LoaderKind::NeoForge)
        return fail(QStringLiteral("不是 Forge 或 NeoForge 的安装器构建，无法安装"));
    const auto family = loaderKindName(build.kind);
    if (!build.isValid()) return fail(QStringLiteral("%1 构建信息不完整，无法安装").arg(family));
    if (!build.modernInstaller)
        return fail(QStringLiteral("%1 %2 使用旧版安装流程（1.12.2 及更早），当前版本尚未验证")
                        .arg(family, build.mavenVersion));
    if (!forgeInstallerUrlTrusted(build.installerUrl, build.kind, build.gameVersion))
        return fail(QStringLiteral("只接受 %1 官方 Maven 提供的安装器，已拒绝：%2")
                        .arg(family, build.installerUrl.toString()));
    QString sha1Error;
    const auto declaredSha1 = parseForgeInstallerSha1(build.installerSha1.toLatin1(), &sha1Error);
    if (declaredSha1.isEmpty() && build.kind == LoaderKind::Forge)
        return fail(QStringLiteral("官方 %1 安装器缺少可用的 SHA1 校验值：%2")
                        .arg(family, sha1Error));
    if (declaredSha1.isEmpty() && !build.installerSha1.trimmed().isEmpty())
        return fail(QStringLiteral("%1 安装器提供了格式无效的 SHA1 校验值：%2")
                        .arg(family, sha1Error));
    if (setup.gameRoot.isEmpty()) return fail(QStringLiteral("没有指定启动器管理的游戏目录"));
    if (!setup.download) return fail(QStringLiteral("未配置下载实现"));

    const QDir root(setup.gameRoot);
    const auto vanillaJson = root.filePath(QStringLiteral("versions/") + build.gameVersion
                                           + QLatin1Char('/') + build.gameVersion
                                           + QStringLiteral(".json"));
    const auto vanillaJar = root.filePath(QStringLiteral("versions/") + build.gameVersion
                                          + QLatin1Char('/') + build.gameVersion
                                          + QStringLiteral(".jar"));
    if (!QFileInfo(vanillaJson).isFile())
        return fail(QStringLiteral("安装 %1 前需要先准备好原版 %2：缺少版本描述 %3")
                        .arg(family, build.gameVersion, vanillaJson));
    if (!QFileInfo(vanillaJar).isFile())
        return fail(QStringLiteral("安装 %1 前需要先准备好原版 %2：缺少客户端文件 %3")
                        .arg(family, build.gameVersion, vanillaJar));
    {
        QJsonObject vanilla;
        QString vanillaError;
        if (!mcmeta::readObject(vanillaJson, &vanilla, &vanillaError))
            return fail(QStringLiteral("原版版本描述不可用：%1").arg(vanillaError));
        if (vanilla.value(QStringLiteral("id")).toString() != build.gameVersion)
            return fail(QStringLiteral("原版版本描述与目标游戏版本不一致：%1")
                            .arg(vanillaJson));
    }

    int javaMajor = setup.javaMajor;
    if (javaMajor <= 0) {
        QString javaError;
        const auto runtime = inspectJava(setup.javaExecutable, &javaError);
        if (!runtime.isValid())
            return fail(QStringLiteral("找不到可用的 Java 运行时 %1：%2")
                            .arg(setup.javaExecutable, javaError));
        javaMajor = runtime.major;
    }
    if (build.requiredJavaMajor > 0) {
        JavaRuntime runtime;
        runtime.major = javaMajor;
        runtime.executable = setup.javaExecutable;
        if (!javaSatisfies(runtime, build.requiredJavaMajor))
            return fail(QStringLiteral("%1 %2 需要 Java %3，当前为 Java %4")
                            .arg(family, build.mavenVersion)
                            .arg(build.requiredJavaMajor)
                            .arg(javaMajor));
    }

    const auto staging = setup.stagingRoot.isEmpty()
        ? defaultForgeStagingRoot(setup.gameRoot, build.mavenVersion, build.kind)
        : setup.stagingRoot;
    result->stagingDirectory = staging;
    if (QFileInfo(staging).exists() && !QDir(staging).removeRecursively())
        return fail(QStringLiteral("无法清理上次安装留下的暂存目录 %1").arg(staging));
    QString writeError;
    const auto stagedVanilla = QDir(staging).filePath(QStringLiteral("versions/")
                                                     + build.gameVersion);
    if (!copyFile(vanillaJson, QDir(stagedVanilla).filePath(build.gameVersion
                                                           + QStringLiteral(".json")),
                  &writeError))
        return fail(writeError);
    if (!copyFile(vanillaJar, QDir(stagedVanilla).filePath(build.gameVersion
                                                          + QStringLiteral(".jar")),
                  &writeError))
        return fail(writeError);
    if (!writeFile(QDir(staging).filePath(QStringLiteral("launcher_profiles.json")),
                   launcherProfileMarker(), &writeError))
        return fail(writeError);

    const auto cacheDirectory = setup.cacheDirectory.isEmpty()
        ? root.filePath(QStringLiteral(".launcher/cache"))
        : setup.cacheDirectory;
    if (!QDir().mkpath(cacheDirectory))
        return fail(QStringLiteral("无法建立安装器缓存目录 %1").arg(cacheDirectory));
    DownloadItem installer;
    const auto artifact = build.kind == LoaderKind::NeoForge
        ? neoforgeArtifact(build.gameVersion)
        : QStringLiteral("forge");
    installer.relativePath = artifact + QLatin1Char('-') + build.mavenVersion
        + QStringLiteral("-installer.jar");
    installer.url = build.installerUrl;
    installer.sha1 = declaredSha1;
    installer.category = QStringLiteral("%1 安装器").arg(family);
    installer.label = QStringLiteral("%1 %2 官方安装器").arg(family, build.mavenVersion);
    DownloadOptions options = setup.downloadOptions;
    options.allowSourceSwitch = setup.source.allowsSourceSwitch();
    const auto downloads = downloadFiles({installer}, cacheDirectory, setup.download,
                                         setup.source.preferred, {}, options);
    result->fileOutcomes = downloads.files;
    result->paused = downloads.paused;
    result->local = downloads.local;
    result->recovered = downloads.recovered;
    result->switched = downloads.switched;
    result->downloadedOfficial = downloads.downloadedOfficial;
    result->downloadedBmclapi = downloads.downloadedBmclapi;
    result->downloadedBytes = downloads.downloadedBytes;
    if (!downloads.ok()) {
        result->issues = downloads.failures;
        if (downloads.paused > 0) {
            QStringList paused;
            for (const auto &file : downloads.files) {
                if (file.paused)
                    paused << QStringLiteral("%1（%2）").arg(file.label, file.relativePath);
            }
            return fail(QStringLiteral("%1 安装器因锁定来源缺项暂停：%2。可重试、选择经 SHA1 校验的"
                                       "本地补件，或仅为该安装器临时改用另一来源；其他文件仍遵守%3锁定")
                            .arg(family, paused.join(QStringLiteral("，")), setup.source.name()));
        }
        return fail(QStringLiteral("无法取得官方 %1 安装器：%2")
                        .arg(family,
                             downloads.error.isEmpty()
                                 ? downloads.failures.join(QStringLiteral("；"))
                                 : downloads.error));
    }
    const auto installerPath = QDir(cacheDirectory).filePath(installer.relativePath);
    result->installerPath = installerPath;
    result->installerSha1 = declaredSha1;
    if (!declaredSha1.isEmpty()) {
        if (!fileMatches(installerPath, declaredSha1, -1))
            return fail(QStringLiteral("官方 %1 安装器校验未通过，已拒绝运行").arg(family));
    } else {
        // NeoForge 官方 .sha1 不可得（BMCLAPI 未同步校验值）：用官方 .asc 与内置
        // NeoForged 公钥核对安装器本身；不通过就停止，不运行来源不明的安装器。
        QString signatureError;
        if (!verifyNeoForgeInstallerSignature(installerPath, build, setup, result,
                                              &signatureError))
            return fail(signatureError);
    }

    QStringList extraArguments;
    if (build.kind == LoaderKind::NeoForge) {
        QString prepareError;
        if (!prepareNeoForgeOfflineInstall(installerPath, staging, build, setup, result,
                                           &extraArguments, &prepareError))
            return fail(prepareError);
    }

    const auto runner = setup.runInstaller ? setup.runInstaller : forgeProcessRunner();
    const auto executed = runner(setup.javaExecutable, installerPath, staging, extraArguments,
                                 setup.progress ? setup.progress : [](const QString &) {});
    result->installerExitCode = executed.exitCode;
    result->installerOutput = executed.output.trimmed();
    if (!executed.started) {
        return fail(QStringLiteral("无法启动 %1 安装器：%2")
                        .arg(family,
                             executed.error.isEmpty() ? QStringLiteral("进程未创建")
                                                      : executed.error));
    }
    if (executed.exitCode != 0) {
        auto detail = tailText(executed.output, kErrorTailBytes);
        if (executed.output.contains("invalid outputs")
            && executed.output.contains("Expected:")) {
            detail += QStringLiteral(
                "\n已知原因：官方安装器在缺少经典 zlib 的 Java 运行时上会算出不同的 jar 校验值"
                "（zlib-ng 系统常见）。请改用自带经典 zlib 的 Java 运行时后重试。");
        }
        return fail(QStringLiteral("%1 安装器失败（退出码 %2）：%3")
                        .arg(family)
                        .arg(executed.exitCode)
                        .arg(detail.isEmpty() ? QStringLiteral("没有输出") : detail));
    }

    // 核对安装器的产物：只看暂存目录，发布之前任何缺项都不能算安装完成。
    const auto stagedVersions = stagingVersionDirectory(staging);
    const auto entries = QDir(stagedVersions).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    QString profileId;
    for (const auto &name : entries) {
        if (name == build.gameVersion) continue;
        if (profileId.isEmpty()) profileId = name;
        else return fail(QStringLiteral("安装器写出了多个版本目录，无法确定要发布哪一个"));
    }
    if (profileId.isEmpty() || !safeProfileId(profileId))
        return fail(QStringLiteral("安装器没有写出 %1 版本目录").arg(family));
    result->profileId = profileId;
    result->versionDirectory = root.filePath(QStringLiteral("versions/") + profileId);

    const auto stagedProfile = QDir(stagedVersions).filePath(profileId + QLatin1Char('/')
                                                             + profileId
                                                             + QStringLiteral(".json"));
    QStringList issues;
    QJsonObject stagedJson;
    if (!verifyForgeLayer(stagedProfile, build.gameVersion,
                          QDir(staging).filePath(QStringLiteral("libraries")), &stagedJson,
                          &issues)) {
        result->issues = issues;
        return fail(QStringLiteral("安装器写出的内容不完整：%1").arg(issues.join(QStringLiteral("；"))));
    }
    if (stagedJson.value(QStringLiteral("id")).toString() != profileId) {
        result->issues << QStringLiteral("版本描述里的标识与版本目录名不一致");
        return fail(QStringLiteral("安装器写出的版本描述标识不一致，无法确认安装结果"));
    }
    if (!promoteStagedVersion(staging, setup.gameRoot, profileId, build.kind, &writeError)) {
        result->issues << writeError;
        return fail(writeError);
    }
    QDir(staging).removeRecursively();
    const auto stagingParent = QFileInfo(staging).absolutePath();
    if (QDir(stagingParent).isEmpty()) QDir().rmdir(stagingParent);
    const auto markerDir = root.filePath(QStringLiteral(".launcher/") + loaderKindKey(build.kind));
    if (QDir(markerDir).isEmpty()) QDir().rmdir(markerDir);

    result->notes << QStringLiteral("%1 %2 已安装：版本目录 %3")
                         .arg(family, build.mavenVersion, profileId);
    result->notes << QStringLiteral("官方安装器来自 %1，运行参数 --installClient <暂存目录>%2")
                         .arg(build.installerUrl.toString(),
                              extraArguments.isEmpty()
                                  ? QString()
                                  : QLatin1Char(' ') + extraArguments.join(QLatin1Char(' ')));
    result->notes << QStringLiteral("只在启动器管理的游戏目录内写入版本与依赖库，未改动其他游戏实例");
    result->ok = true;
    if (error) error->clear();
    return true;
}

bool forgeProfileReady(const QString &gameRoot, const QString &profileId, QStringList *issues,
                       QString *error, LoaderKind kind)
{
    if (issues) issues->clear();
    if (error) error->clear();
    auto bad = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    const auto family = loaderKindName(kind);
    if (gameRoot.isEmpty()) return bad(QStringLiteral("没有指定游戏目录"));
    if (!safeProfileId(profileId))
        return bad(QStringLiteral("%1 版本标识无效：%2").arg(family, profileId));
    const QDir root(gameRoot);
    const auto marker = root.filePath(QStringLiteral(".launcher/") + loaderKindKey(kind)
                                      + QLatin1Char('/') + profileId
                                      + QStringLiteral(".promoting"));
    if (QFileInfo::exists(marker)) {
        if (issues) issues->append(QStringLiteral("上次 %1 安装没有完成（发布中断），请重新安装")
                                       .arg(family));
        return bad(QStringLiteral("上次 %1 安装没有完成").arg(family));
    }
    const auto profilePath = root.filePath(QStringLiteral("versions/") + profileId + QLatin1Char('/')
                                           + profileId + QStringLiteral(".json"));
    if (!QFileInfo(profilePath).isFile()) {
        if (issues) issues->append(QStringLiteral("缺少 %1 版本描述 %2").arg(family, profilePath));
        return bad(QStringLiteral("缺少 %1 版本描述").arg(family));
    }
    QJsonObject profile;
    QStringList found;
    verifyForgeLayer(profilePath, QString(), root.filePath(QStringLiteral("libraries")), &profile,
                     &found);
    for (const auto &issue : found)
        if (issues) issues->append(issue);
    const auto inherits = profile.value(QStringLiteral("inheritsFrom")).toString();
    if (inherits.isEmpty()) {
        if (issues) issues->append(QStringLiteral("%1 版本描述没有继承原版游戏版本").arg(family));
    } else if (!safeProfileId(inherits)) {
        if (issues) issues->append(QStringLiteral("继承的游戏版本标识无效：%1").arg(inherits));
    } else {
        const auto parent = root.filePath(QStringLiteral("versions/") + inherits + QLatin1Char('/')
                                          + inherits + QStringLiteral(".json"));
        if (!QFileInfo(parent).isFile())
            if (issues) issues->append(QStringLiteral("缺少继承的原版版本描述 %1").arg(inherits));
    }
    if (issues && !issues->isEmpty()) return bad(issues->first());
    return true;
}

namespace {

// 安装器类加载器的安装清单：官方安装器本身与它随后自行下载/预置的依赖。安装器与
// 声明库的大小在取到安装器内配置前不可预知，清单如实标注未知，不虚构预计下载量。
void appendForgePlan(InstallPlan *plan, const ForgeBuild &build)
{
    if (!plan) return;
    const auto family = loaderKindName(build.kind);
    InstallCategory installer;
    installer.name = QStringLiteral("%1 安装器").arg(family);
    installer.count = 1;
    installer.bytes = -1;
    plan->categories.append(installer);
    if (build.requiredJavaMajor > 0)
        plan->notes << QStringLiteral("%1 %2 需要 Java %3；安装器声明的依赖库由启动器按所选来源"
                                      "预置并校验，大小在取得安装器后确定")
                           .arg(family, build.mavenVersion)
                           .arg(build.requiredJavaMajor);
    else
        plan->notes << QStringLiteral("%1 %2 的 Java 要求未声明，需以版本描述为准")
                           .arg(family, build.mavenVersion);
    if (build.kind == LoaderKind::NeoForge)
        plan->notes << QStringLiteral("NeoForge 安装器来自官方 Maven，官方 SHA1 不可得时用"
                                      "NeoForged 官方 PGP 签名核对；依赖库由启动器预置后以 "
                                      "--offline 运行安装器，不绕过校验");
    else
        plan->notes << QStringLiteral("官方安装器由官方 Maven 提供并通过 SHA1 校验后运行；"
                                      "安装器自行下载的依赖不计入预计下载量");
}

LoaderBuild toLoaderBuild(const ForgeBuild &build, const QString &gameRoot)
{
    LoaderBuild result;
    result.kind = build.kind;
    result.gameVersion = build.gameVersion;
    result.build = build.build;
    result.mavenVersion = build.mavenVersion;
    result.fullId = build.fullId;
    result.versionDirectory = QDir(gameRoot).filePath(QStringLiteral("versions/") + build.fullId);
    result.requiredJavaMajor = build.requiredJavaMajor;
    result.installerUrl = build.installerUrl;
    result.installerSha1 = build.installerSha1;
    result.installerSize = -1;
    result.notes = build.notes;
    return result;
}

} // namespace

LoaderCatalog forgeLoaderCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                                 const CatalogCache &cache)
{
    LoaderCatalog catalog;
    catalog.kind = LoaderKind::Forge;
    catalog.gameVersion = gameVersion;
    catalog.familyName = loaderKindName(LoaderKind::Forge);
    ForgeCatalog forge;
    QString error;
    if (!loadForgeCatalog(gameVersion, fetch, cache.directory, &forge, &error)) {
        catalog.error = error;
        return catalog;
    }
    catalog.loaded = true;
    catalog.fromCache = forge.fromCache;
    catalog.notes = forge.notes;
    if (!forge.recommendedBuild.isEmpty())
        catalog.notes << QStringLiteral("官方推荐构建：%1").arg(forge.recommendedBuild);
    for (const auto &build : forge.builds) {
        LoaderCatalogEntry entry;
        entry.build = build.build;
        entry.stable = build.recommended;
        entry.recommended = build.recommended;
        entry.requiredJavaMajor = build.requiredJavaMajor;
        catalog.entries.append(entry);
    }
    if (catalog.entries.isEmpty()) catalog.error = QStringLiteral("没有可用的 Forge 构建");
    return catalog;
}

bool resolveForgeLoaderBuild(const LoaderSelection &selection, const CatalogVersion &baseVersion,
                             const CatalogFetch &fetch, const CatalogCache &cache,
                             const QString &gameRoot, const QString &reuseRoot, InstallPlan *plan,
                             LoaderBuild *build, QString *error)
{
    Q_UNUSED(reuseRoot);
    auto fail = [build, error](const QString &message) {
        if (build) {
            build->error = message;
            build->kind = LoaderKind::None;
        }
        if (error) *error = message;
        return false;
    };
    if (selection.kind != LoaderKind::Forge) return fail(QStringLiteral("不是 Forge 加载器选择"));
    if (baseVersion.id.isEmpty() || !mcmeta::safeRelative(baseVersion.id))
        return fail(QStringLiteral("游戏版本标识不能安全地用作路径：%1").arg(baseVersion.id));
    if (gameRoot.isEmpty()) return fail(QStringLiteral("没有指定启动器管理的游戏目录"));
    if (!fetch) return fail(QStringLiteral("未配置取数实现"));

    ForgeCatalog forge;
    QString errorText;
    if (!loadForgeCatalog(baseVersion.id, fetch, cache.directory, &forge, &errorText))
        return fail(errorText);

    auto wanted = selection.build.trimmed();
    if (wanted.isEmpty()) wanted = forge.recommendedBuild;
    if (wanted.startsWith(baseVersion.id + QLatin1Char('-')))
        wanted = wanted.mid(baseVersion.id.size() + 1);
    const ForgeBuild *chosen = wanted.isEmpty() ? nullptr : forge.build(wanted);
    if (!chosen && wanted.isEmpty() && !forge.builds.isEmpty()) chosen = &forge.builds.first();
    if (!chosen) {
        QStringList available;
        for (const auto &entry : forge.builds) available << entry.build;
        return fail(QStringLiteral("游戏版本 %1 没有 Forge 构建 %2；可用：%3")
                        .arg(baseVersion.id, wanted, available.join(QStringLiteral("、"))));
    }
    QString sha1;
    if (!fetchForgeInstallerSha1(chosen->installerUrl, fetch, &sha1, &errorText))
        return fail(errorText);

    auto resolved = toLoaderBuild(*chosen, gameRoot);
    resolved.installerSha1 = sha1;
    if (plan && plan->javaMajor > 0) {
        resolved.requiredJavaMajor = plan->javaMajor;
        resolved.notes << QStringLiteral("Java 要求取自原版 %1 的版本描述：Java %2")
                              .arg(baseVersion.id)
                              .arg(plan->javaMajor);
    } else if (resolved.requiredJavaMajor > 0) {
        resolved.notes << QStringLiteral("Forge %1 需要 Java %2")
                              .arg(chosen->mavenVersion)
                              .arg(resolved.requiredJavaMajor);
    }
    if (build) *build = resolved;
    appendForgePlan(plan, *chosen);
    if (error) error->clear();
    return true;
}

LoaderCatalog neoforgeLoaderCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                                    const CatalogCache &cache)
{
    LoaderCatalog catalog;
    catalog.kind = LoaderKind::NeoForge;
    catalog.gameVersion = gameVersion;
    catalog.familyName = loaderKindName(LoaderKind::NeoForge);
    ForgeCatalog forge;
    QString error;
    if (!loadNeoForgeCatalog(gameVersion, fetch, cache.directory, &forge, &error)) {
        catalog.error = error;
        return catalog;
    }
    catalog.loaded = true;
    catalog.fromCache = forge.fromCache;
    catalog.notes = forge.notes;
    for (const auto &build : forge.builds) {
        LoaderCatalogEntry entry;
        entry.build = build.build;
        const bool prerelease = build.build.contains(QLatin1Char('-'))
            || build.build.contains(QLatin1Char('+'));
        entry.stable = !prerelease;
        entry.recommended = build.recommended;
        entry.requiredJavaMajor = build.requiredJavaMajor;
        catalog.entries.append(entry);
    }
    if (catalog.entries.isEmpty()) catalog.error = QStringLiteral("没有可用的 NeoForge 构建");
    return catalog;
}

bool resolveNeoForgeLoaderBuild(const LoaderSelection &selection,
                                const CatalogVersion &baseVersion, const CatalogFetch &fetch,
                                const CatalogCache &cache, const QString &gameRoot,
                                const QString &reuseRoot, InstallPlan *plan, LoaderBuild *build,
                                QString *error)
{
    Q_UNUSED(reuseRoot);
    auto fail = [build, error](const QString &message) {
        if (build) {
            build->error = message;
            build->kind = LoaderKind::None;
        }
        if (error) *error = message;
        return false;
    };
    if (selection.kind != LoaderKind::NeoForge)
        return fail(QStringLiteral("不是 NeoForge 加载器选择"));
    if (baseVersion.id.isEmpty() || !mcmeta::safeRelative(baseVersion.id))
        return fail(QStringLiteral("游戏版本标识不能安全地用作路径：%1").arg(baseVersion.id));
    if (gameRoot.isEmpty()) return fail(QStringLiteral("没有指定启动器管理的游戏目录"));
    if (!fetch) return fail(QStringLiteral("未配置取数实现"));

    ForgeCatalog forge;
    QString errorText;
    if (!loadNeoForgeCatalog(baseVersion.id, fetch, cache.directory, &forge, &errorText))
        return fail(errorText);

    auto wanted = selection.build.trimmed();
    if (wanted.isEmpty()) wanted = forge.recommendedBuild;
    QString normalized;
    if (!wanted.isEmpty()) {
        normalized = neoforgeMavenVersion(baseVersion.id, wanted, &errorText);
        if (normalized.isEmpty()) return fail(errorText);
    }
    const ForgeBuild *chosen = nullptr;
    if (!normalized.isEmpty()) {
        for (const auto &entry : forge.builds) {
            if (entry.mavenVersion == normalized) {
                chosen = &entry;
                break;
            }
        }
    }
    if (!chosen && normalized.isEmpty() && !forge.builds.isEmpty()) chosen = &forge.builds.first();
    if (!chosen) {
        QStringList available;
        for (const auto &entry : forge.builds) available << entry.build;
        return fail(QStringLiteral("游戏版本 %1 没有 NeoForge 构建 %2；可用：%3")
                        .arg(baseVersion.id, wanted, available.join(QStringLiteral("、"))));
    }

    // 官方校验值优先；BMCLAPI 没有同步 NeoForge 的 .sha1，取不到时核对官方 .asc 签名，
    // 签名也不可用才拒绝。两者都指向 NeoForged 官方发布，不会退回 Forge 的校验地址。
    QString sha1;
    QString sha1Error;
    bool signatureAvailable = false;
    if (!fetchNeoForgeInstallerSha1(chosen->installerUrl, fetch, &sha1, &sha1Error)) {
        QByteArray armored;
        QString signatureError;
        if (!fetchNeoForgeInstallerSignature(chosen->installerUrl, fetch, &armored,
                                             &signatureError))
            return fail(QStringLiteral("无法核对 NeoForge 安装器来源：%1；%2")
                            .arg(sha1Error, signatureError));
        signatureAvailable = true;
        sha1.clear();
    }

    auto resolved = toLoaderBuild(*chosen, gameRoot);
    resolved.installerSha1 = sha1;
    resolved.kind = LoaderKind::NeoForge;
    if (signatureAvailable)
        resolved.notes << QStringLiteral("NeoForge 官方 SHA1 暂不可用（%1）；安装时用 NeoForged "
                                         "官方 PGP 签名核对安装器")
                              .arg(sha1Error);
    else
        resolved.notes << QStringLiteral("NeoForge 安装器 SHA1 已从官方 Maven 取得：%1").arg(sha1);
    if (plan && plan->javaMajor > 0) {
        resolved.requiredJavaMajor = plan->javaMajor;
        resolved.notes << QStringLiteral("Java 要求取自原版 %1 的版本描述：Java %2")
                              .arg(baseVersion.id)
                              .arg(plan->javaMajor);
    } else if (resolved.requiredJavaMajor > 0) {
        resolved.notes << QStringLiteral("NeoForge %1 需要 Java %2")
                              .arg(chosen->mavenVersion)
                              .arg(resolved.requiredJavaMajor);
    } else {
        resolved.notes << QStringLiteral("NeoForge %1 的 Java 要求以 Minecraft %2 的版本描述为准")
                              .arg(chosen->mavenVersion, baseVersion.id);
    }
    if (build) *build = resolved;
    appendForgePlan(plan, *chosen);
    if (error) error->clear();
    return true;
}

bool installForgeLoaderBuild(const LoaderBuild &build, const LoaderInstallContext &context,
                             LoaderInstallResult *result, QString *error)
{
    LoaderInstallResult local;
    if (!result) result = &local;
    *result = LoaderInstallResult{};
    result->build = build;
    auto fail = [result, error](const QString &message) {
        result->ok = false;
        result->error = message;
        if (error) *error = message;
        return false;
    };
    if (build.kind != LoaderKind::Forge && build.kind != LoaderKind::NeoForge)
        return fail(QStringLiteral("不是 Forge 或 NeoForge 的安装器构建"));
    const auto family = loaderKindName(build.kind);
    if (context.gameRoot.isEmpty())
        return fail(QStringLiteral("没有指定启动器管理的游戏目录"));
    if (!context.download) return fail(QStringLiteral("未配置下载实现"));
    // 构建种类必须与该家族的官方 Maven 安装器地址一致；在“已安装可复用”捷径之前
    // 核对，避免种类与地址不匹配的构建借已有版本目录绕过检查（23 的防伪回归）。
    if (!forgeInstallerUrlTrusted(build.installerUrl, build.kind, build.gameVersion))
        return fail(QStringLiteral("只接受 %1 官方 Maven 提供的安装器，已拒绝：%2")
                        .arg(family, build.installerUrl.toString()));

    // 已经安装且核对通过的 Forge 版本无需重复运行官方安装器：重试/组合安装时复用
    // 现有版本目录与依赖库，避免重复下载与再次安装。
    {
        QStringList issues;
        QString readyError;
        if (forgeProfileReady(context.gameRoot, build.fullId, &issues, &readyError,
                              build.kind)) {
            result->ok = true;
            result->versionDirectory = build.versionDirectory;
            result->files = 0;
            result->notes << QStringLiteral(
                "Forge %1 已安装且通过核对，复用现有版本目录与依赖库，未重复运行官方安装器")
                                 .arg(build.fullId);
            if (error) error->clear();
            return true;
        }
    }

    ForgeBuild forge;
    forge.kind = build.kind;
    forge.gameVersion = build.gameVersion;
    forge.build = build.build;
    if (!build.mavenVersion.isEmpty()) {
        forge.mavenVersion = build.mavenVersion;
    } else if (build.kind == LoaderKind::NeoForge) {
        QString normalizeError;
        forge.mavenVersion = neoforgeMavenVersion(build.gameVersion, build.build, &normalizeError);
        if (forge.mavenVersion.isEmpty())
            return fail(normalizeError.isEmpty()
                            ? QStringLiteral("NeoForge 构建与游戏版本不配对")
                            : normalizeError);
    } else {
        forge.mavenVersion = build.gameVersion + QLatin1Char('-') + build.build;
    }
    forge.fullId = build.fullId;
    forge.installerUrl = build.installerUrl;
    forge.installerSha1 = build.installerSha1;
    forge.requiredJavaMajor = build.requiredJavaMajor > 0
        ? build.requiredJavaMajor
        : (build.kind == LoaderKind::NeoForge ? neoforgeJavaMajorHint(build.gameVersion)
                                              : forgeJavaMajorHint(build.gameVersion));
    forge.modernInstaller = build.kind == LoaderKind::NeoForge
        ? true
        : forgeUsesModernInstaller(build.gameVersion);
    forge.notes = build.notes;

    ForgeInstallSetup setup;
    setup.gameRoot = context.gameRoot;
    setup.stagingRoot = context.stagingRoot;
    setup.javaExecutable = context.javaExecutable;
    setup.javaMajor = context.javaMajor;
    setup.download = context.download;
    // 28 的组合测试注入 context.forgeRunner；23 的 Forge/NeoForge 测试注入
    // context.runInstaller；两者都走同一个官方安装器进程接缝。
    setup.runInstaller = context.forgeRunner
        ? context.forgeRunner
        : (context.runInstaller ? context.runInstaller : context.forgeInstaller);
    setup.source = context.source;
    setup.downloadOptions = context.downloadOptions;
    setup.verifyInstallerSignature = context.verifyInstallerSignature;
    if (context.phase) {
        setup.progress = context.phase;
    } else if (context.progress) {
        const auto progress = context.progress;
        setup.progress = [progress](const QString &phase) {
            DownloadProgress snapshot;
            snapshot.current = phase;
            progress(snapshot);
        };
    }
    ForgeInstallResult installed;
    QString installError;
    if (!installForgeBuild(forge, setup, &installed, &installError)) {
        result->installerOutput = installed.installerOutput;
        result->installerExitCode = installed.installerExitCode;
        result->notes = installed.notes;
        result->failures = installed.issues;
        // 暂停/恢复信息透传给安装结果：界面据此列出暂停的安装器并提供本地补件或临时换源。
        result->fileOutcomes = installed.fileOutcomes;
        result->paused = installed.paused;
        result->local = installed.local;
        result->recovered = installed.recovered;
        result->switched = installed.switched;
        result->downloadedOfficial = installed.downloadedOfficial;
        result->downloadedBmclapi = installed.downloadedBmclapi;
        result->downloadedBytes = installed.downloadedBytes;
        result->bytes = installed.downloadedBytes;
        return fail(installError);
    }
    result->ok = true;
    result->versionDirectory = installed.versionDirectory;
    result->installerOutput = installed.installerOutput;
    result->installerExitCode = installed.installerExitCode;
    result->notes = installed.notes;
    // 版本描述（1 个）+ 启动器预置并发布的安装器依赖库；Forge 的依赖由安装器自行下载，
    // 沿用原来的 1 个文件计数。
    result->files = 1 + installed.seededLibraries;
    result->downloaded = installed.downloaded;
    result->reused = installed.reused;
    result->fileOutcomes = installed.fileOutcomes;
    result->local = installed.local;
    result->recovered = installed.recovered;
    result->paused = installed.paused;
    result->switched = installed.switched;
    result->downloadedOfficial = installed.downloadedOfficial;
    result->downloadedBmclapi = installed.downloadedBmclapi;
    result->downloadedBytes = installed.downloadedBytes;
    result->bytes = installed.bytes;
    result->sourceSummary = installed.sourceSummary;
    result->notes << QStringLiteral("%1 安装器由启动器在隔离暂存目录中运行，玩家无需操作安装器")
                         .arg(family);
    if (build.kind == LoaderKind::NeoForge)
        result->notes << QStringLiteral("NeoForge 安装器声明的依赖库由启动器预置并校验，安装器"
                                        "以 --offline 运行，不绕过官方校验");
    if (error) error->clear();
    return true;
}
