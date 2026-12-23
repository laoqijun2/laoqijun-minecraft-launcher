// headless 启动器工具：安装原版、准备 Java 运行时、校验本地安装、启动游戏。
// 它复用与界面相同的应用模块（CatalogFetch / DownloadFetch / install / java /
// readiness / GameLauncher），因此真实下载与真实启动可以用同一套代码复现。
#include "catalog.h"
#include "compat.h"
#include "download.h"
#include "install.h"
#include "java.h"
#include "launch.h"
#include "moddeps.h"
#include "optifineinstall.h"
#include "optifinemeta.h"
#include "readiness.h"
#include "versionmeta.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFuture>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTextStream>
#include <QThread>
#include <QTimer>

#include <cstdio>
#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

namespace {

QTextStream out(stdout);

void say(const QString &text)
{
    out << text << Qt::endl;
}

void fail(const QString &text)
{
    out << QStringLiteral("错误：") << text << Qt::endl;
}

QString human(qint64 bytes)
{
    if (bytes < 0) return QStringLiteral("未知");
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    static const char *units[] = {"KB", "MB", "GB", "TB"};
    double value = bytes;
    int unit = -1;
    while (value >= 1024 && unit < 3) {
        value /= 1024;
        ++unit;
    }
    return QStringLiteral("%1 %2").arg(value, 0, 'f', 1).arg(QString::fromLatin1(units[unit]));
}

QString versionDirectoryFor(const QString &gameRoot, const QString &version)
{
    return QDir(gameRoot).filePath(QStringLiteral("versions/") + version);
}

QString resolveVersionDirectory(const QCommandLineParser &parser, const QString &gameRoot,
                                const QString &version)
{
    if (parser.isSet(QStringLiteral("version-dir")))
        return QFileInfo(parser.value(QStringLiteral("version-dir"))).absoluteFilePath();
    return versionDirectoryFor(gameRoot, version);
}

qint64 readRssKb(qint64 pid)
{
    if (pid <= 0) return -1;
    QFile file(QStringLiteral("/proc/%1/status").arg(pid));
    if (!file.open(QIODevice::ReadOnly)) return -1;
    const auto text = QString::fromUtf8(file.readAll());
    for (const auto &line : text.split(QLatin1Char('\n'))) {
        if (!line.startsWith(QStringLiteral("VmRSS:"))) continue;
        return line.mid(6).trimmed().split(QLatin1Char(' ')).value(0).toLongLong();
    }
    return -1;
}

void printProgress(const InstallProgressState &state, const QString &version)
{
    const auto phase = state.phase();
    const auto progress = state.progress();
    QString line = QStringLiteral("[%1] ")
                       .arg(QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")));
    line += phase.isEmpty() ? QStringLiteral("安装 %1…").arg(version) : phase;
    if (progress.total > 0) {
        line += QStringLiteral(" %1/%2 文件").arg(progress.completed).arg(progress.total);
    }
    if (progress.completedBytes > 0)
        line += QStringLiteral(" 已取得 %1").arg(human(progress.completedBytes));
    line += QStringLiteral(" · 来源：%1")
                .arg(downloadSourceSummary(progress.reused, progress.downloadedOfficial,
                                           progress.downloadedBmclapi, progress.switched));
    say(line);
}

int installMode(const QCommandLineParser &parser, const CatalogFetch &fetch,
                const DownloadSourcePolicy &policy, const CatalogCache &cache)
{
    const auto version = parser.value(QStringLiteral("install"));
    const auto gameRoot = parser.isSet(QStringLiteral("game-root"))
        ? QFileInfo(parser.value(QStringLiteral("game-root"))).absoluteFilePath()
        : QString();
    if (version.isEmpty() || gameRoot.isEmpty()) {
        fail(QStringLiteral("--install 需要 --game-root <目录>"));
        return 2;
    }
    say(QStringLiteral("读取官方版本清单…"));
    auto catalogFuture = loadCatalog(fetch, cache, policy);
    catalogFuture.waitForFinished();
    const auto catalog = catalogFuture.result();
    if (!catalog.ok()) {
        fail(QStringLiteral("无法读取版本清单：%1").arg(catalog.error));
        return 1;
    }
    CatalogVersion chosen;
    for (const auto &candidate : catalog.versions) {
        if (candidate.id == version) {
            chosen = candidate;
            break;
        }
    }
    if (chosen.id.isEmpty()) {
        fail(QStringLiteral("版本清单中没有 %1").arg(version));
        return 1;
    }
    say(policy.locked()
            ? QStringLiteral("安装 %1（%2）· 锁定来源：%3（缺项暂停）· 目标：%4")
                  .arg(chosen.id, chosen.type, policy.name(), gameRoot)
            : QStringLiteral("安装 %1（%2）· 首选来源：%3（失败时按文件换源）· 目标：%4")
                  .arg(chosen.id, chosen.type, policy.name(), gameRoot));
    InstallRequest request;
    request.version = chosen;
    request.cache = cache;
    request.fetch = fetch;
    request.download = httpDownloadFetch();
    request.source = policy;
    request.allowMetadataSourceSwitch =
        parser.isSet(QStringLiteral("allow-metadata-source-switch"));
    for (const auto &mapping : parser.values(QStringLiteral("local-file"))) {
        const auto separator = mapping.indexOf(QLatin1Char('='));
        if (separator <= 0 || separator == mapping.size() - 1) {
            fail(QStringLiteral("--local-file 需要 <相对路径>=<文件>：%1").arg(mapping));
            return 2;
        }
        const auto relative = mapping.left(separator);
        const auto path = mapping.mid(separator + 1);
        request.downloadOptions.recoveries[relative].localFile =
            QFileInfo(path).absoluteFilePath();
    }
    for (const auto &relative : parser.values(QStringLiteral("allow-file-source")))
        request.downloadOptions.recoveries[relative].allowOtherSource = true;
    request.gameRoot = gameRoot;
    request.reuseRoot = parser.value(QStringLiteral("reuse-root"));
    request.javaRoot = parser.isSet(QStringLiteral("java-root"))
        ? parser.value(QStringLiteral("java-root"))
        : defaultJavaRoot();
    request.systemJava = parser.value(QStringLiteral("system-java"));
    request.installJava = !parser.isSet(QStringLiteral("skip-java"));
    request.allowJavaDownload = true;
    const auto loaderText = parser.value(QStringLiteral("loader")).trimmed();
    if (!loaderText.isEmpty()) {
        const auto parts = loaderText.split(QLatin1Char(':'));
        if (!parseLoaderKind(parts.value(0), &request.loader.kind)
            || request.loader.kind == LoaderKind::None) {
            fail(QStringLiteral("无法识别的加载器：%1").arg(loaderText));
            return 2;
        }
        request.loader.build = parts.value(1);
    }
    if (parser.isSet(QStringLiteral("optifine"))) {
        const auto build = parser.value(QStringLiteral("optifine")).trimmed();
        if (build.isEmpty()) {
            fail(QStringLiteral("--optifine 需要 OptiFine 构建标识，例如 HD_U_I6"));
            return 2;
        }
        request.optifine.enabled = true;
        request.optifine.build = build;
        if (parser.isSet(QStringLiteral("optifine-package")))
            request.optifine.packagePath =
                QFileInfo(parser.value(QStringLiteral("optifine-package"))).absoluteFilePath();
        if (parser.isSet(QStringLiteral("optifine-source-url")))
            request.optifine.autoSourceUrl = QUrl(parser.value(QStringLiteral("optifine-source-url")));
        if (parser.isSet(QStringLiteral("optifine-source-sha1")))
            request.optifine.autoSourceSha1 = parser.value(QStringLiteral("optifine-source-sha1"));
        if (parser.isSet(QStringLiteral("optifine-source-size")))
            request.optifine.autoSourceSize =
                parser.value(QStringLiteral("optifine-source-size")).toLongLong();
        if (parser.isSet(QStringLiteral("optifine-source-publisher")))
            request.optifine.autoSourcePublisher =
                parser.value(QStringLiteral("optifine-source-publisher"));
    }
    if (parser.isSet(QStringLiteral("mods-dir")))
        request.modsDirectory =
            QFileInfo(parser.value(QStringLiteral("mods-dir"))).absoluteFilePath();
    else if (parser.isSet(QStringLiteral("instance")))
        request.modsDirectory =
            QDir(QFileInfo(parser.value(QStringLiteral("instance"))).absoluteFilePath())
                .filePath(QStringLiteral("mods"));
    auto state = std::make_shared<InstallProgressState>();
    auto future = installVersion(request, state);
    QElapsedTimer timer;
    timer.start();
    qint64 lastCompleted = -1;
    while (!future.isFinished()) {
        QThread::msleep(250);
        const auto progress = state->progress();
        if (progress.completed != lastCompleted) {
            lastCompleted = progress.completed;
            printProgress(*state, chosen.id);
        }
    }
    const auto result = future.result();
    for (const auto &category : result.plan.categories) {
        say(QStringLiteral("  %1：%2 项 · %3 · 可复用 %4")
                .arg(category.name)
                .arg(category.count)
                .arg(human(category.bytes))
                .arg(category.reusable));
    }
    if (!result.ok) {
        fail(result.error);
        for (const auto &failure : result.failures) out << QStringLiteral("  ") << failure << Qt::endl;
        if (result.gated) {
            say(QStringLiteral("安装暂停在元数据：%1（锁定来源：%2）")
                    .arg(result.gate.category, downloadSourceName(result.gate.locked)));
            for (const auto &action : result.gate.recovery)
                say(QStringLiteral("  可恢复：%1").arg(action));
        }
        for (const auto &file : result.fileOutcomes) {
            if (!file.paused) continue;
            QStringList actions;
            for (const auto action : file.recoveryOptions) {
                if (action == DownloadRecovery::OtherSource)
                    actions << QStringLiteral("--allow-file-source %1").arg(file.relativePath);
                else if (action == DownloadRecovery::LocalFile)
                    actions << QStringLiteral("--local-file %1=<文件>").arg(file.relativePath);
                else
                    actions << QStringLiteral("重试");
            }
            say(QStringLiteral("  暂停：%1（%2）→ %3")
                    .arg(file.label, file.relativePath, actions.join(QStringLiteral("；"))));
        }
        return 1;
    }
    say(QStringLiteral("安装完成：%1 个文件（下载 %2、复用 %3）· 总计 %4 · 下载 %5 · 用时 %6 s")
            .arg(result.files)
            .arg(result.downloaded)
            .arg(result.reused)
            .arg(human(result.bytes))
            .arg(human(result.downloadedBytes))
            .arg(timer.elapsed() / 1000.0, 0, 'f', 1));
    say(QStringLiteral("实际来源：%1").arg(result.sourceSummary));
    say(QStringLiteral("版本目录：%1").arg(result.versionDirectory));
    if (result.loaderInstalled) {
        say(QStringLiteral("加载器：%1 %2（配置 %3，%4 个文件）")
                .arg(loaderKindName(result.loader.kind), result.loaderBuild.build,
                     result.loaderBuild.fullId)
                .arg(result.loaderFiles));
    } else if (request.loader.valid()) {
        say(QStringLiteral("加载器：%1 未安装")
                .arg(loaderKindName(request.loader.kind)));
    }
    if (result.optiFineInstalled) {
        say(QStringLiteral("OptiFine：%1 %2（%3）")
                .arg(result.optiFineStandalone ? QStringLiteral("独立安装") : QStringLiteral("Forge 组合模组"),
                     result.optiFineBuild,
                     result.optiFineFullId));
        if (!result.optiFineVersionDirectory.isEmpty())
            say(QStringLiteral("OptiFine 版本目录：%1").arg(result.optiFineVersionDirectory));
        if (!result.optiFineModSource.isEmpty())
            say(QStringLiteral("OptiFine 模组（已核对官方安装包）：%1")
                    .arg(result.optiFineModSource));
        if (result.optiFineModPlaced)
            say(QStringLiteral("OptiFine 模组已放入：%1").arg(result.optiFineModPath));
        else if (!result.modPlacements.isEmpty())
            say(QStringLiteral("OptiFine 模组待放入实例 mods/（由界面在实例创建后放置）"));
        if (!result.optiFinePackageSha1.isEmpty())
            say(QStringLiteral("OptiFine 安装包 SHA1：%1（%2 字节）")
                    .arg(result.optiFinePackageSha1)
                    .arg(result.optiFinePackageBytes));
    }
    if (result.java.isValid()) {
        say(QStringLiteral("Java：%1（%2，来源：%3）· %4")
                .arg(result.java.version.isEmpty() ? QString::number(result.java.major)
                                                   : result.java.version,
                     result.java.directory,
                     result.javaDownloaded ? QStringLiteral("已下载")
                                           : QStringLiteral("复用"),
                     result.java.executable));
    } else if (!result.javaComponent.isEmpty()) {
        say(QStringLiteral("Java：未准备（版本声明 %1）").arg(result.javaComponent));
    }
    for (const auto &note : result.notes) say(QStringLiteral("  说明：%1").arg(note));
    return 0;
}

int installJavaMode(const QCommandLineParser &parser, const CatalogFetch &fetch,
                    const DownloadSourcePolicy &policy)
{
    const auto component = parser.value(QStringLiteral("install-java"));
    const auto javaRoot = parser.isSet(QStringLiteral("java-root"))
        ? QFileInfo(parser.value(QStringLiteral("java-root"))).absoluteFilePath()
        : defaultJavaRoot();
    if (component.isEmpty()) {
        fail(QStringLiteral("--install-java 需要运行时组件名，例如 java-runtime-gamma"));
        return 2;
    }
    QByteArray allBody;
    QString error;
    const auto meta = downloadMetadata(QUrl(javaRuntimesUrl()), QStringLiteral("Java 运行时清单"),
                                       policy, fetch, 64LL * 1024 * 1024,
                                       parser.isSet(QStringLiteral("allow-metadata-source-switch")));
    if (!meta.ok) {
        QString reason = meta.error;
        if (!meta.recovery.isEmpty())
            reason += QStringLiteral("；可%1").arg(meta.recovery.join(QStringLiteral("、")));
        fail(QStringLiteral("无法获取 Java 运行时清单：%1").arg(reason));
        return 1;
    }
    allBody = meta.body;
    QString platformError;
    const auto platformKey =
        javaPlatformKey(mcmeta::platformName(), mcmeta::nativeArchitecture(), &platformError);
    if (platformKey.isEmpty()) {
        fail(platformError);
        return 1;
    }
    const auto entries = parseJavaRuntimes(allBody, platformKey, &error);
    if (entries.isEmpty()) {
        fail(error);
        return 1;
    }
    const int major = parser.value(QStringLiteral("major")).toInt();
    JavaRuntimeEntry chosen;
    if (!chooseJavaRuntime(entries, component, major, &chosen, &error)) {
        fail(error);
        return 1;
    }
    say(QStringLiteral("下载 Java %1（%2）· 版本 %3 · 来源：%4 · 目标：%5")
            .arg(chosen.component, chosen.platformKey, chosen.version,
                 policy.name(), javaRoot));
    JavaInstallRequest request;
    request.runtime = chosen;
    request.javaRoot = javaRoot;
    request.source = policy;
    request.fetch = httpDownloadFetch();
    request.allowMetadataSourceSwitch =
        parser.isSet(QStringLiteral("allow-metadata-source-switch"));
    auto state = std::make_shared<InstallProgressState>();
    auto future = installJavaRuntime(request, [state](const DownloadProgress &progress) {
        state->update(progress);
    });
    QElapsedTimer timer;
    timer.start();
    qint64 lastCompleted = -1;
    while (!future.isFinished()) {
        QThread::msleep(250);
        const auto progress = state->progress();
        if (progress.completed != lastCompleted) {
            lastCompleted = progress.completed;
            say(QStringLiteral("[%1] Java 运行时 %2/%3 文件 · 已取得 %4")
                    .arg(QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")))
                    .arg(progress.completed)
                    .arg(progress.total)
                    .arg(human(progress.completedBytes)));
        }
    }
    const auto result = future.result();
    if (!result.ok()) {
        fail(result.error);
        return 1;
    }
    say(QStringLiteral("%1：Java %2 · %3 个文件（下载 %4、复用 %5）· %6 · 用时 %7 s")
            .arg(result.reused ? QStringLiteral("复用运行时") : QStringLiteral("运行时安装完成"),
                 result.runtime.version)
            .arg(result.files)
            .arg(result.downloaded)
            .arg(result.localReused)
            .arg(human(result.bytes))
            .arg(timer.elapsed() / 1000.0, 0, 'f', 1));
    say(QStringLiteral("可执行文件：%1").arg(result.runtime.executable));
    return 0;
}


int optifineMode(const QCommandLineParser &parser, int argc, char **argv)
{
    const auto selection = parser.value(QStringLiteral("install-optifine"));
    const auto gameRoot = parser.isSet(QStringLiteral("game-root"))
        ? QFileInfo(parser.value(QStringLiteral("game-root"))).absoluteFilePath()
        : QString();
    const auto java = parser.isSet(QStringLiteral("java"))
        ? QFileInfo(parser.value(QStringLiteral("java"))).absoluteFilePath()
        : QString();
    if (selection.isEmpty() || gameRoot.isEmpty()) {
        fail(QStringLiteral("--install-optifine 需要 <游戏版本>:<构建> 与 --game-root <目录>"));
        return 2;
    }
    const auto parts = selection.split(':');
    if (parts.size() != 2 || parts.at(0).trimmed().isEmpty() || parts.at(1).trimmed().isEmpty()) {
        fail(QStringLiteral("--install-optifine 的格式应为 <游戏版本>:<构建>，例如 1.20.1:HD_U_I6"));
        return 2;
    }
    const auto gameVersion = parts.at(0).trimmed();
    const auto buildId = parts.at(1).trimmed();
    const auto build = optiFineBuild(gameVersion, buildId,
                                     buildId.contains(QStringLiteral("_pre")));
    if (!build.isValid()) {
        fail(QStringLiteral("无法识别 OptiFine 构建：%1").arg(selection));
        return 2;
    }

    OptiFineAutoSource source;
    const bool hasUrl = parser.isSet(QStringLiteral("optifine-source-url"));
    const bool hasSha1 = parser.isSet(QStringLiteral("optifine-source-sha1"));
    const bool hasSize = parser.isSet(QStringLiteral("optifine-source-size"));
    const bool hasPublisher = parser.isSet(QStringLiteral("optifine-source-publisher"));
    if (hasUrl || hasSha1 || hasSize || hasPublisher) {
        if (!hasUrl || !hasSha1 || !hasSize || !hasPublisher) {
            fail(QStringLiteral("自动获取来源需要同时提供 --optifine-source-url、"
                                "--optifine-source-sha1、--optifine-source-size 与"
                                " --optifine-source-publisher"));
            return 2;
        }
        source.url = QUrl(parser.value(QStringLiteral("optifine-source-url")));
        source.sha1 = parser.value(QStringLiteral("optifine-source-sha1"));
        source.size = parser.value(QStringLiteral("optifine-source-size")).toLongLong();
        source.publisher = parser.value(QStringLiteral("optifine-source-publisher"));
    }

    OptiFinePlanRequest request;
    request.gameRoot = gameRoot;
    request.build = build;
    request.autoSource = source;
    OptiFineInstallPlan plan;
    QString error;
    if (!buildOptiFineInstallPlan(request, &plan, &error)) {
        fail(error);
        return 1;
    }
    say(QStringLiteral("安装清单："));
    say(QStringLiteral("  Minecraft：%1 · OptiFine：%2（%3）· 独立安装，不需要模组加载器")
            .arg(plan.gameVersion, plan.optiFineVersion, plan.build.displayName));
    say(QStringLiteral("  版本标识：%1 · 目标：%2").arg(plan.fullId, gameRoot));
    say(QStringLiteral("  Java：%1").arg(plan.javaText));
    say(QStringLiteral("  待下载：%1 字节 · 安装包：%2 · 可复用：%3 字节")
            .arg(plan.downloadBytes)
            .arg(plan.packageBytes < 0 ? QStringLiteral("待选择（以所选文件为准）")
                                       : QStringLiteral("%1 字节").arg(plan.packageBytes))
            .arg(plan.reusableBytes));
    for (const auto &category : plan.categories) {
        say(QStringLiteral("  %1：%2 项 · %3 字节 · 可复用 %4")
                .arg(category.name)
                .arg(category.count)
                .arg(category.bytes)
                .arg(category.reusable));
    }
    say(QStringLiteral("  取得方式：%1").arg(plan.guidance));

    if (!parser.isSet(QStringLiteral("optifine-package")) && !plan.automaticAvailable) {
        fail(QStringLiteral("尚未取得 OptiFine 安装包：%1").arg(plan.guidance));
        return 1;
    }
    if (java.isEmpty()) {
        fail(QStringLiteral("运行 OptiFine 安装器需要 --java <Java 可执行文件>"));
        return 2;
    }
    OptiFineInstallSetup setup;
    setup.javaExecutable = java;
    if (parser.isSet(QStringLiteral("optifine-package")))
        setup.packagePath = QFileInfo(parser.value(QStringLiteral("optifine-package")))
                                .absoluteFilePath();
    setup.download = httpDownloadFetch();
    setup.progress = [](const QString &phase) { say(QStringLiteral("[OptiFine] %1").arg(phase)); };
    OptiFineInstallResult result;
    if (!installOptiFine(plan, setup, &result, &error)) {
        fail(error);
        for (const auto &issue : result.issues) out << QStringLiteral("  ") << issue << Qt::endl;
        if (!result.installerOutput.isEmpty())
            say(QStringLiteral("安装器输出：%1").arg(QString::fromUtf8(result.installerOutput).right(2000)));
        return 1;
    }
    say(QStringLiteral("OptiFine 安装完成：%1 · 版本目录：%2")
            .arg(result.fullId, result.versionDirectory));
    say(QStringLiteral("安装包：%1（SHA1 %2 · %3 字节 · %4）")
            .arg(result.packagePath, result.packageSha1)
            .arg(result.packageBytes)
            .arg(result.downloaded ? QStringLiteral("本次下载")
                                   : result.reusedPackage ? QStringLiteral("复用缓存")
                                                          : QStringLiteral("玩家选择的本地文件")));
    for (const auto &note : result.notes) say(QStringLiteral("  说明：%1").arg(note));
    Q_UNUSED(argc);
    Q_UNUSED(argv);
    return 0;
}

int verifyMode(const QCommandLineParser &parser)
{
    const auto gameRoot = parser.isSet(QStringLiteral("game-root"))
        ? QFileInfo(parser.value(QStringLiteral("game-root"))).absoluteFilePath()
        : QString();
    const auto version = parser.value(QStringLiteral("verify"));
    if (gameRoot.isEmpty() || version.isEmpty()) {
        fail(QStringLiteral("--verify 需要 --game-root 与版本标识"));
        return 2;
    }
    const auto directory = resolveVersionDirectory(parser, gameRoot, version);
    const auto java = parser.value(QStringLiteral("java"));
    say(QStringLiteral("校验 %1（Java：%2）").arg(directory, java.isEmpty()
                                                           ? QStringLiteral("未指定")
                                                           : java));
    auto future = checkLocalGame(directory, java);
    future.waitForFinished();
    const auto report = future.result();
    int files = 0;
    qint64 bytes = 0;
    QDirIterator it(gameRoot, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        ++files;
        bytes += it.fileInfo().size();
    }
    say(QStringLiteral("安装目录：%1 个文件 · %2").arg(files).arg(human(bytes)));
    if (!report.version.isEmpty())
        say(QStringLiteral("版本：%1 · Java：%2")
                .arg(report.version, report.javaVersion));
    if (!report.gameArchitecture.isEmpty() || !report.runtimeChoice.isEmpty()) {
        say(QStringLiteral("游戏运行架构：%1（%2）")
                .arg(report.gameArchitecture.isEmpty() ? QStringLiteral("无")
                                                       : report.gameArchitecture,
                     report.runtimeChoice));
        if (report.translated)
            say(QStringLiteral("整套 x86_64 转译；启动器保持本机架构运行"));
    }
    for (const auto &note : report.notes) say(QStringLiteral("  提示：%1").arg(note));
    if (report.ready()) {
        say(QStringLiteral("校验通过：客户端、依赖库、资源与日志配置与版本描述一致。"));
        return 0;
    }
    fail(QStringLiteral("校验未通过：%1 个问题").arg(report.issues.size()));
    for (const auto &issue : report.issues) out << QStringLiteral("  ") << issue << Qt::endl;
    return 1;
}

int launchMode(const QCommandLineParser &parser)
{
    const auto gameRoot = parser.isSet(QStringLiteral("game-root"))
        ? QFileInfo(parser.value(QStringLiteral("game-root"))).absoluteFilePath()
        : QString();
    const auto version = parser.value(QStringLiteral("launch"));
    const auto java = parser.isSet(QStringLiteral("java"))
        ? QFileInfo(parser.value(QStringLiteral("java"))).absoluteFilePath()
        : QString();
    const auto player = parser.isSet(QStringLiteral("player"))
        ? parser.value(QStringLiteral("player"))
        : QStringLiteral("Steve");
    if (java.isEmpty()
        || (version.isEmpty() && !parser.isSet(QStringLiteral("version-dir")))) {
        fail(QStringLiteral("--launch 需要 --java 与版本标识（或 --version-dir）"));
        return 2;
    }
    const auto versionDirectory = resolveVersionDirectory(parser, gameRoot, version);
    auto instanceDirectory = parser.isSet(QStringLiteral("instance"))
        ? QFileInfo(parser.value(QStringLiteral("instance"))).absoluteFilePath()
        : QString();
    if (instanceDirectory.isEmpty())
        instanceDirectory = QDir(gameRoot).filePath(QStringLiteral("instances/cli"));
    QDir().mkpath(instanceDirectory + "/saves");
    QDir().mkpath(instanceDirectory + "/mods");
    QDir().mkpath(instanceDirectory + "/config");
    const int waitSeconds = parser.value(QStringLiteral("wait")).toInt();
    const int wait = waitSeconds > 0 ? waitSeconds : 90;

    GameLauncher launcher;
    QElapsedTimer timer;
    timer.start();
    int exitCode = 0;
    bool running = false;
    QObject::connect(&launcher, &GameLauncher::phaseChanged,
                     [&](LaunchPhase phase, const QString &detail) {
                         QString name;
                         switch (phase) {
                         case LaunchPhase::Preparing: name = QStringLiteral("准备中"); break;
                         case LaunchPhase::Starting: name = QStringLiteral("启动中"); break;
                         case LaunchPhase::Running: name = QStringLiteral("运行中"); break;
                         case LaunchPhase::Failed: name = QStringLiteral("失败"); break;
                         case LaunchPhase::Exited: name = QStringLiteral("已退出"); break;
                         }
                         say(QStringLiteral("[%1] %2：%3")
                                 .arg(timer.elapsed() / 1000.0, 0, 'f', 1)
                                 .arg(name, detail.left(600)));
                         if (phase == LaunchPhase::Running) {
                             if (!running) {
                                 running = true;
                                 say(QStringLiteral("游戏进程 PID：%1").arg(launcher.processId()));
                                 QTimer::singleShot(10000, [&launcher] {
                                     say(QStringLiteral("内存：启动器 %1 MB · 游戏 %2 MB")
                                             .arg(readRssKb(
#ifdef Q_OS_UNIX
                                                      ::getpid()
#else
                                                      0
#endif
                                                          )
                                                      / 1024.0,
                                                  0, 'f', 1)
                                             .arg(readRssKb(launcher.processId()) / 1024.0, 0, 'f', 1));
                                 });
                                 QTimer::singleShot(wait * 1000, [&launcher, wait] {
                                     if (!launcher.running()) return;
                                     say(QStringLiteral("等待 %1 秒结束，停止游戏进程。").arg(wait));
                                     launcher.stop();
                                 });
                             }
                         } else if (phase == LaunchPhase::Failed) {
                             exitCode = 1;
                             QCoreApplication::quit();
                         } else if (phase == LaunchPhase::Exited) {
                             if (!running) exitCode = 1;
                             QCoreApplication::quit();
                         }
                     });
    LaunchRequest request;
    request.versionDirectory = versionDirectory;
    request.javaExecutable = java;
    request.username = player;
    request.instanceDirectory = instanceDirectory;
    if (parser.isSet(QStringLiteral("width")) && parser.isSet(QStringLiteral("height")))
        request.extraArguments << QStringLiteral("--width")
                               << parser.value(QStringLiteral("width"))
                               << QStringLiteral("--height")
                               << parser.value(QStringLiteral("height"));
    say(QStringLiteral("启动 %1 · Java：%2 · 实例：%3 · 玩家：%4")
            .arg(versionDirectory, java, instanceDirectory, player));
    launcher.start(request);
    if (!launcher.running()) return 1;
    if (!launcher.gameArchitecture().isEmpty()) {
        say(QStringLiteral("游戏运行架构：%1（%2）")
                .arg(launcher.gameArchitecture(),
                     launcher.translated() ? QStringLiteral("转译")
                                           : launcher.runtimeChoice()));
    }
    say(QStringLiteral("命令行：%1").arg(launcher.commandLine()));
    QCoreApplication::instance()->exec();
    if (exitCode == 0 && !running) exitCode = 1;
    say(QStringLiteral("内存：启动器 %1 MB（结束时）")
            .arg(readRssKb(
#ifdef Q_OS_UNIX
                     ::getpid()
#else
                     0
#endif
                 )
                     / 1024.0,
                 0, 'f', 1));
    say(QStringLiteral("游戏日志：%1").arg(launcher.logPath()));
    const auto excerpt = launcher.logExcerpt();
    if (!excerpt.isEmpty()) say(QStringLiteral("最近输出：\n%1").arg(excerpt.right(1500)));
    return exitCode;
}

} // namespace

int compatCheckMode(const QCommandLineParser &parser)
{
    if (!parser.isSet(QStringLiteral("catalog-cache"))) {
        fail(QStringLiteral("--compat-check 需要 --catalog-cache <官方版本描述缓存目录>"));
        return 2;
    }
    CompatCheckOptions options;
    options.catalogCacheDirectory =
        QFileInfo(parser.value(QStringLiteral("catalog-cache"))).absoluteFilePath();
    if (parser.isSet(QStringLiteral("catalog-index")))
        options.catalogIndexPath =
            QFileInfo(parser.value(QStringLiteral("catalog-index"))).absoluteFilePath();
    if (parser.isSet(QStringLiteral("catalog-snapshot")))
        options.catalogSnapshotPath =
            QFileInfo(parser.value(QStringLiteral("catalog-snapshot"))).absoluteFilePath();
    if (parser.isSet(QStringLiteral("aux-dir")))
        options.auxDirectory = QFileInfo(parser.value(QStringLiteral("aux-dir"))).absoluteFilePath();
    options.workspaceRoot = parser.isSet(QStringLiteral("workspace-root"))
        ? QFileInfo(parser.value(QStringLiteral("workspace-root"))).absoluteFilePath()
        : QDir::currentPath();
    if (parser.isSet(QStringLiteral("evidence")))
        options.evidencePath = QFileInfo(parser.value(QStringLiteral("evidence"))).absoluteFilePath();
    if (parser.isSet(QStringLiteral("now"))) options.now = parser.value(QStringLiteral("now"));

    const auto result = runCompatCheck(options);
    if (!result.ok) {
        fail(result.error);
        return 1;
    }
    say(result.summary);
    if (parser.isSet(QStringLiteral("report"))) {
        const auto target = QFileInfo(parser.value(QStringLiteral("report"))).absoluteFilePath();
        QDir().mkpath(QFileInfo(target).absolutePath());
        QSaveFile file(target);
        const auto payload = QJsonDocument(result.report).toJson(QJsonDocument::Indented);
        if (!file.open(QIODevice::WriteOnly) || file.write(payload) != payload.size()
            || !file.commit()) {
            fail(QStringLiteral("无法写入完整报告 %1：%2").arg(target, file.errorString()));
            return 2;
        }
        say(QStringLiteral("完整报告：%1（%2 字节；records=%3）")
                .arg(target)
                .arg(payload.size())
                .arg(result.report.value(QStringLiteral("records")).toArray().size()));
    }
    return 0;
}

int compatRecordMode(const QCommandLineParser &parser)
{
    if (!parser.isSet(QStringLiteral("ledger"))) {
        fail(QStringLiteral("--compat-record 需要 --ledger <证据台账文件>"));
        return 2;
    }
    auto read = [](const QString &path, QByteArray *bytes) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly) || file.size() > 8 * 1024 * 1024) return false;
        *bytes = file.readAll();
        return true;
    };
    const auto recordPath = QFileInfo(parser.value(QStringLiteral("compat-record"))).absoluteFilePath();
    QByteArray body;
    if (!read(recordPath, &body)) {
        fail(QStringLiteral("无法读取待记录的结果文件：%1").arg(recordPath));
        return 2;
    }
    const auto document = QJsonDocument::fromJson(body);
    if (!document.isObject()) {
        fail(QStringLiteral("待记录的结果文件不是 JSON 对象：%1").arg(recordPath));
        return 2;
    }
    CompatRecordOptions options;
    options.replace = parser.isSet(QStringLiteral("replace"));
    if (parser.isSet(QStringLiteral("now"))) options.now = parser.value(QStringLiteral("now"));
    const auto ledgerPath = QFileInfo(parser.value(QStringLiteral("ledger"))).absoluteFilePath();
    const auto result = recordCompatResult(ledgerPath, document.object(), options);
    if (!result.ok) {
        fail(result.error);
        return 1;
    }
    if (!result.changed) {
        say(QStringLiteral("证据记录未变化，台账保持不变：%1（共 %2 条）")
                .arg(result.key)
                .arg(result.recordCount));
    } else {
        say(QStringLiteral("%1：%2（共 %3 条）")
                .arg(result.replaced ? QStringLiteral("已覆盖同一组合结果")
                                     : QStringLiteral("已记录证据结果"),
                     result.key)
                .arg(result.recordCount));
    }
    return 0;
}

// 模组前置库：与 Qt 首页「添加模组」共用 ModDependencyApp。默认只预览；加
// --mods-confirm 才按预览清单把所选模组和缺少的前置库写入实例 mods 目录。
// 复用 --instance（mods 目录为 <instance>/mods）或 --mods-dir、--version-dir、
// --java、--cache（缓存写入 <cache>/moddeps）。
int modsMode(const QCommandLineParser &parser, const QString &cacheRoot,
             const DownloadSourcePolicy &policy)
{
    const auto modFiles = parser.values(QStringLiteral("mod-add"));
    if (modFiles.isEmpty()) {
        fail(QStringLiteral("--mod-add 至少需要一个模组 JAR 文件"));
        return 2;
    }
    QString modsDir = parser.value(QStringLiteral("mods-dir"));
    if (modsDir.isEmpty() && parser.isSet(QStringLiteral("instance")))
        modsDir = QDir(parser.value(QStringLiteral("instance"))).filePath(QStringLiteral("mods"));
    if (modsDir.trimmed().isEmpty()) {
        fail(QStringLiteral("模组模式需要 --instance <实例目录> 或 --mods-dir <mods 目录>"));
        return 2;
    }
    const auto versionDir = parser.value(QStringLiteral("version-dir"));
    if (versionDir.trimmed().isEmpty()) {
        fail(QStringLiteral("模组模式需要 --version-dir <实例的版本目录>（用于核对加载器与游戏版本）"));
        return 2;
    }
    ModDependencyTarget target;
    target.modsDirectory = QFileInfo(modsDir).absoluteFilePath();
    target.versionDirectory = QFileInfo(versionDir).absoluteFilePath();
    target.gameVersion = parser.value(QStringLiteral("mods-game-version"));
    if (parser.isSet(QStringLiteral("java"))) {
        const auto java = QFileInfo(parser.value(QStringLiteral("java"))).absoluteFilePath();
        QString javaError;
        const auto runtime = inspectJava(java, &javaError);
        if (runtime.major <= 0) {
            fail(QStringLiteral("无法识别 --java 的版本：%1")
                     .arg(javaError.isEmpty() ? java : javaError));
            return 2;
        }
        target.javaMajor = runtime.major;
        target.javaVersion = runtime.version;
    }
    ModDependencySetup setup;
    setup.fetch = httpFetch();
    setup.download = httpDownloadFetch();
    setup.cacheDirectory = QDir(cacheRoot).filePath(QStringLiteral("moddeps"));
    setup.sourcePolicy = policy;
    ModDependencyApp app(setup);
    say(QStringLiteral("预览模组前置库（目标 mods：%1 · 版本目录：%2 · 下载源：%3）")
            .arg(target.modsDirectory, target.versionDirectory, policy.name()));
    const auto preview = app.preview(target, modFiles);
    say(modDependencyPreviewText(preview));
    if (!preview.ok) return 1;
    if (!parser.isSet(QStringLiteral("mods-confirm"))) {
        say(QStringLiteral("（仅预览，未写入实例；加 --mods-confirm 确认添加并补齐前置库）"));
        return 0;
    }
    if (!preview.installable()) {
        fail(QStringLiteral("存在待处理项，未添加或覆盖任何文件。"));
        return 1;
    }
    say(QStringLiteral("确认执行：仅写入实例 mods 目录，不覆盖已有文件…"));
    const auto result = app.confirm(preview);
    say(modDependencyInstallText(result));
    return result.ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName("launcher-cli");
    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("安装原版游戏与 Java 运行时、校验本地安装并启动游戏的命令行工具"));
    parser.addHelpOption();
    parser.addOption({QStringLiteral("install"), QStringLiteral("安装指定版本"), QStringLiteral("版本")});
    parser.addOption({QStringLiteral("install-java"), QStringLiteral("下载并准备 Java 运行时"),
                      QStringLiteral("组件")});
    parser.addOption({QStringLiteral("install-optifine"),
                      QStringLiteral("独立安装 OptiFine，格式 <游戏版本>:<构建>"),
                      QStringLiteral("选择")});
    parser.addOption({QStringLiteral("optifine-package"),
                      QStringLiteral("玩家从 OptiFine 官网取得的本地安装包"),
                      QStringLiteral("文件")});
    parser.addOption({QStringLiteral("optifine-source-url"),
                      QStringLiteral("已登记的发布方许可自动获取地址"), QStringLiteral("地址")});
    parser.addOption({QStringLiteral("optifine-source-sha1"),
                      QStringLiteral("许可来源安装包的 SHA1"), QStringLiteral("SHA1")});
    parser.addOption({QStringLiteral("optifine-source-size"),
                      QStringLiteral("许可来源安装包的字节数"), QStringLiteral("字节")});
    parser.addOption({QStringLiteral("optifine-source-publisher"),
                      QStringLiteral("许可来源说明"), QStringLiteral("说明")});
    parser.addOption({QStringLiteral("verify"), QStringLiteral("校验本地安装"), QStringLiteral("版本")});
    parser.addOption({QStringLiteral("launch"), QStringLiteral("启动游戏（需要 --java）"),
                      QStringLiteral("版本")});
    parser.addOption({QStringLiteral("game-root"), QStringLiteral("启动器管理的游戏目录"),
                      QStringLiteral("目录")});
    parser.addOption({QStringLiteral("java-root"), QStringLiteral("启动器管理的 Java 目录"),
                      QStringLiteral("目录")});
    parser.addOption({QStringLiteral("cache"), QStringLiteral("版本清单缓存目录"), QStringLiteral("目录")});
    parser.addOption({QStringLiteral("reuse-root"), QStringLiteral("可只读复用的现有游戏目录"),
                      QStringLiteral("目录")});
    parser.addOption({QStringLiteral("system-java"), QStringLiteral("优先复用的本机 Java"),
                      QStringLiteral("路径")});
    parser.addOption({QStringLiteral("java"), QStringLiteral("启动用的 Java 可执行文件"),
                      QStringLiteral("路径")});
    parser.addOption({QStringLiteral("version-dir"), QStringLiteral("直接指定版本目录"),
                      QStringLiteral("目录")});
    parser.addOption({QStringLiteral("instance"), QStringLiteral("游戏实例可写目录"),
                      QStringLiteral("目录")});
    parser.addOption({QStringLiteral("player"), QStringLiteral("离线玩家名"), QStringLiteral("名称")});
    parser.addOption({QStringLiteral("wait"), QStringLiteral("启动后等待秒数"), QStringLiteral("秒")});
    parser.addOption({QStringLiteral("width"), QStringLiteral("窗口宽度"), QStringLiteral("像素")});
    parser.addOption({QStringLiteral("height"), QStringLiteral("窗口高度"), QStringLiteral("像素")});
    parser.addOption({QStringLiteral("major"), QStringLiteral("Java 主版本（下载运行时）"),
                      QStringLiteral("版本")});
    parser.addOption({QStringLiteral("source"), QStringLiteral("下载源：official 或 bmclapi"),
                      QStringLiteral("来源")});
    parser.addOption({QStringLiteral("lock-source"),
                      QStringLiteral("锁定 --source 指定的来源，不再自动换源")});
    parser.addOption({QStringLiteral("allow-metadata-source-switch"),
                      QStringLiteral("锁定来源缺元数据时，授权整组元数据（版本描述/资源索引/"
                                     "Java 清单/加载器元数据）临时改用另一来源；文件仍只对选定"
                                     "文件换源")});
    parser.addOption({QStringLiteral("local-file"),
                      QStringLiteral("为暂停的文件提供本地补件：<相对路径>=<文件>"),
                      QStringLiteral("映射")});
    parser.addOption({QStringLiteral("allow-file-source"),
                      QStringLiteral("仅为指定文件临时换源：<相对路径>"),
                      QStringLiteral("相对路径")});
    parser.addOption({QStringLiteral("skip-java"), QStringLiteral("安装游戏时不准备 Java")});
    parser.addOption({QStringLiteral("loader"),
                      QStringLiteral("随原版安装模组加载器，例如 fabric、fabric:0.20.1、quilt、"
                                     "quilt:0.24.0、forge:47.4.32、neoforge:47.1.106、"
                                     "legacyfabric、legacyfabric:0.20.1、"
                                     "liteloader 或 liteloader:1.12.2-SNAPSHOT"),
                      QStringLiteral("加载器[:构建]")});
    parser.addOption({QStringLiteral("optifine"),
                      QStringLiteral("随 --install 安装 OptiFine：独立安装（不选加载器）或 Forge 组合，"
                                     "例如 HD_U_I6；与 --loader 一起按发布方依据核对"),
                      QStringLiteral("构建")});
    parser.addOption({QStringLiteral("compat-check"),
                      QStringLiteral("只读核对官方冻结清单全部版本 × 六目标平台的安装/启动方案")});
    parser.addOption({QStringLiteral("compat-record"),
                      QStringLiteral("记录/回填一个精确组合的实机结果到证据台账（JSON 文件）"),
                      QStringLiteral("文件")});
    parser.addOption({QStringLiteral("catalog-cache"),
                      QStringLiteral("官方版本描述缓存目录（version_manifest_v2.json 与 versions/<sha1>.json）"),
                      QStringLiteral("目录")});
    parser.addOption({QStringLiteral("catalog-index"),
                      QStringLiteral("catalog-index.json（默认取缓存父目录同名文件）"),
                      QStringLiteral("文件")});
    parser.addOption({QStringLiteral("catalog-snapshot"),
                      QStringLiteral("catalog-snapshot.json（默认取缓存父目录同名文件）"),
                      QStringLiteral("文件")});
    parser.addOption({QStringLiteral("aux-dir"),
                      QStringLiteral("task-47 附加缓存目录（url-to-local.json、asset-indexes、java/all.json）"),
                      QStringLiteral("目录")});
    parser.addOption({QStringLiteral("workspace-root"),
                      QStringLiteral("url-to-local.json 中工作区相对路径的解析根"),
                      QStringLiteral("目录")});
    parser.addOption({QStringLiteral("evidence"),
                      QStringLiteral("--compat-check 使用的证据台账 JSON"), QStringLiteral("文件")});
    parser.addOption({QStringLiteral("ledger"),
                      QStringLiteral("--compat-record 写入的证据台账 JSON"), QStringLiteral("文件")});
    parser.addOption({QStringLiteral("report"),
                      QStringLiteral("--compat-check 的完整报告输出文件（忽略目录内）"),
                      QStringLiteral("文件")});
    parser.addOption({QStringLiteral("replace"),
                      QStringLiteral("--compat-record 覆盖同一精确组合已有但不同的记录")});
    parser.addOption({QStringLiteral("now"),
                      QStringLiteral("固定报告/记录时间的 ISO 8601 时间（可复现运行）"),
                      QStringLiteral("时间")});
    parser.addOption({QStringLiteral("mod-add"),
                      QStringLiteral("向实例添加模组并预览前置库，可重复指定多个 JAR"),
                      QStringLiteral("模组文件")});
    parser.addOption({QStringLiteral("mods-confirm"),
                      QStringLiteral("确认执行模组添加与前置库补齐（默认只预览）")});
    parser.addOption({QStringLiteral("mods-dir"),
                      QStringLiteral("实例的 mods 目录（默认 <--instance>/mods；"
                                     "模组添加与 Forge+OptiFine 组合放置共用）"),
                      QStringLiteral("目录")});
    parser.addOption({QStringLiteral("mods-game-version"),
                      QStringLiteral("显式指定实例游戏版本（默认从版本目录读取）"),
                      QStringLiteral("版本")});
    parser.process(app);

    DownloadSource source = downloadSourceFromEnvironment();
    if (parser.isSet(QStringLiteral("source"))
        && !parseDownloadSource(parser.value(QStringLiteral("source")), &source)) {
        fail(QStringLiteral("无法识别的下载源：%1").arg(parser.value(QStringLiteral("source"))));
        return 2;
    }
    // 来源改写由清单/安装/Java 模块按来源策略完成：自动模式先问首选来源，
    // 锁定模式只问锁定来源；这里保留原始官方地址，不提前改写。
    DownloadSourcePolicy policy = DownloadSourcePolicy::automatic(source);
    if (parser.isSet(QStringLiteral("lock-source")))
        policy = DownloadSourcePolicy::locked(source);
    const CatalogFetch fetch = httpFetch();
    CatalogCache cache{parser.isSet(QStringLiteral("cache"))
                           ? QFileInfo(parser.value(QStringLiteral("cache"))).absoluteFilePath()
                           : QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                               + QStringLiteral("/catalog")};
    if (parser.isSet(QStringLiteral("compat-check"))) return compatCheckMode(parser);
    if (parser.isSet(QStringLiteral("compat-record")))
        return compatRecordMode(parser);
    if (parser.isSet(QStringLiteral("install")))
        return installMode(parser, fetch, policy, cache);
    if (parser.isSet(QStringLiteral("install-java")))
        return installJavaMode(parser, fetch, policy);
    if (parser.isSet(QStringLiteral("install-optifine")))
        return optifineMode(parser, argc, argv);
    if (parser.isSet(QStringLiteral("verify"))) return verifyMode(parser);
    if (parser.isSet(QStringLiteral("launch"))) return launchMode(parser);
    if (parser.isSet(QStringLiteral("mod-add"))) {
        const auto cacheRoot = parser.isSet(QStringLiteral("cache"))
            ? QFileInfo(parser.value(QStringLiteral("cache"))).absoluteFilePath()
            : QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                  + QStringLiteral("/cache");
        return modsMode(parser, cacheRoot, policy);
    }
    fail(QStringLiteral("需要 --compat-check、--compat-record、--install、--install-java、"
                        "--install-optifine、--verify、--launch 或 --mod-add 之一；--help 查看用法"));
    return 2;
}
