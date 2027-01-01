// headless 启动器工具：安装原版、准备 Java 运行时、校验本地安装、启动游戏。
// 它复用与界面相同的应用模块（CatalogFetch / DownloadFetch / install / java /
// readiness / GameLauncher），因此真实下载与真实启动可以用同一套代码复现。
#include "catalog.h"
#include "compat.h"
#include "download.h"
#include "i18n.h"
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
    out << i18n::text("cli.error.prefix") << text << Qt::endl;
}

QString human(qint64 bytes)
{
    if (bytes < 0) return i18n::text("cli.bytes.unknown");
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
    line += phase.isEmpty() ? i18n::text("cli.progress.phase.install").arg(version) : phase;
    if (progress.total > 0) {
        line += i18n::text("cli.progress.files").arg(progress.completed).arg(progress.total);
    }
    if (progress.completedBytes > 0)
        line += i18n::text("cli.progress.received").arg(human(progress.completedBytes));
    line += i18n::text("cli.progress.source")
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
        fail(i18n::text("cli.install.error.missingGameRoot"));
        return 2;
    }
    say(i18n::text("cli.install.status.loadingCatalog"));
    auto catalogFuture = loadCatalog(fetch, cache, policy);
    catalogFuture.waitForFinished();
    const auto catalog = catalogFuture.result();
    if (!catalog.ok()) {
        fail(i18n::text("cli.install.error.loadCatalog").arg(catalog.error));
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
        fail(i18n::text("cli.install.error.versionNotFound").arg(version));
        return 1;
    }
    say(policy.locked()
            ? i18n::text("cli.install.plan.lockedSource")
                  .arg(chosen.id, chosen.type, policy.name(), gameRoot)
            : i18n::text("cli.install.plan.preferredSource")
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
            fail(i18n::text("cli.install.error.localFileMapping").arg(mapping));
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
            fail(i18n::text("cli.install.error.unknownLoader").arg(loaderText));
            return 2;
        }
        request.loader.build = parts.value(1);
    }
    if (parser.isSet(QStringLiteral("optifine"))) {
        const auto build = parser.value(QStringLiteral("optifine")).trimmed();
        if (build.isEmpty()) {
            fail(i18n::text("cli.install.error.optifineBuild"));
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
        say(i18n::text("cli.install.plan.categoryLine")
                .arg(installCategoryDisplayName(category.name), QString::number(category.count),
                     human(category.bytes), QString::number(category.reusable)));
    }
    if (!result.ok) {
        fail(result.error);
        for (const auto &failure : result.failures) out << QStringLiteral("  ") << failure << Qt::endl;
        if (result.gated) {
            say(i18n::text("cli.install.status.pausedAtMetadata")
                    .arg(result.gate.category, downloadSourceName(result.gate.locked)));
            for (const auto &action : result.gate.recovery)
                say(i18n::text("cli.install.status.recoverable").arg(action));
        }
        for (const auto &file : result.fileOutcomes) {
            if (!file.paused) continue;
            QStringList actions;
            for (const auto action : file.recoveryOptions) {
                if (action == DownloadRecovery::OtherSource)
                    actions << QStringLiteral("--allow-file-source %1").arg(file.relativePath);
                else if (action == DownloadRecovery::LocalFile)
                    actions << i18n::text("cli.install.recovery.localFileArg").arg(file.relativePath);
                else
                    actions << i18n::text("cli.install.recovery.retry");
            }
            say(i18n::text("cli.install.status.pausedFile")
                    .arg(file.label, file.relativePath, actions.join(i18n::text("cli.install.recovery.actionSeparator"))));
        }
        return 1;
    }
    say(i18n::text("cli.install.result.completed")
            .arg(result.files)
            .arg(result.downloaded)
            .arg(result.reused)
            .arg(human(result.bytes))
            .arg(human(result.downloadedBytes))
            .arg(timer.elapsed() / 1000.0, 0, 'f', 1));
    say(i18n::text("cli.install.result.sourceSummary").arg(result.sourceSummary));
    say(i18n::text("cli.install.result.versionDirectory").arg(result.versionDirectory));
    if (result.loaderInstalled) {
        say(i18n::text("cli.install.result.loader")
                .arg(loaderKindName(result.loader.kind), result.loaderBuild.build,
                     result.loaderBuild.fullId)
                .arg(result.loaderFiles));
    } else if (request.loader.valid()) {
        say(i18n::text("cli.install.result.loaderNotInstalled")
                .arg(loaderKindName(request.loader.kind)));
    }
    if (result.optiFineInstalled) {
        say(i18n::text("cli.install.result.optifine")
                .arg(result.optiFineStandalone ? i18n::text("cli.install.result.optifineStandalone") : i18n::text("cli.install.result.optifineForgeMod"),
                     result.optiFineBuild,
                     result.optiFineFullId));
        if (!result.optiFineVersionDirectory.isEmpty())
            say(i18n::text("cli.install.result.optifineVersionDir").arg(result.optiFineVersionDirectory));
        if (!result.optiFineModSource.isEmpty())
            say(i18n::text("cli.install.result.optifineModVerified")
                    .arg(result.optiFineModSource));
        if (result.optiFineModPlaced)
            say(i18n::text("cli.install.result.optifineModPlaced").arg(result.optiFineModPath));
        else if (!result.modPlacements.isEmpty())
            say(i18n::text("cli.install.result.optifineModPending"));
        if (!result.optiFinePackageSha1.isEmpty())
            say(i18n::text("cli.install.result.optifinePackageSha1")
                    .arg(result.optiFinePackageSha1)
                    .arg(result.optiFinePackageBytes));
    }
    if (result.java.isValid()) {
        say(i18n::text("cli.install.result.java")
                .arg(result.java.version.isEmpty() ? QString::number(result.java.major)
                                                   : result.java.version,
                     result.java.directory,
                     result.javaDownloaded ? i18n::text("cli.install.result.javaDownloaded")
                                           : i18n::text("cli.install.result.javaReused"),
                     result.java.executable));
    } else if (!result.javaComponent.isEmpty()) {
        say(i18n::text("cli.install.result.javaNotPrepared").arg(result.javaComponent));
    }
    for (const auto &note : result.notes) say(i18n::text("cli.common.note").arg(note));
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
        fail(i18n::text("cli.java.error.missingComponent"));
        return 2;
    }
    QByteArray allBody;
    QString error;
    const auto meta = downloadMetadata(QUrl(javaRuntimesUrl()), i18n::text("cli.java.metadataLabel"),
                                       policy, fetch, 64LL * 1024 * 1024,
                                       parser.isSet(QStringLiteral("allow-metadata-source-switch")));
    if (!meta.ok) {
        QString reason = meta.error;
        if (!meta.recovery.isEmpty())
            reason += i18n::text("cli.java.error.recoverySuffix").arg(meta.recovery.join(i18n::text("cli.java.error.recoverySeparator")));
        fail(i18n::text("cli.java.error.fetchManifest").arg(reason));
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
    say(i18n::text("cli.java.status.download")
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
            say(i18n::text("cli.java.progress.files")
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
    say(i18n::text("cli.java.result.completed")
            .arg(result.reused ? i18n::text("cli.java.result.reused") : i18n::text("cli.java.result.installed"),
                 result.runtime.version)
            .arg(result.files)
            .arg(result.downloaded)
            .arg(result.localReused)
            .arg(human(result.bytes))
            .arg(timer.elapsed() / 1000.0, 0, 'f', 1));
    say(i18n::text("cli.java.result.executable").arg(result.runtime.executable));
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
        fail(i18n::text("cli.optifine.error.missingSelection"));
        return 2;
    }
    const auto parts = selection.split(':');
    if (parts.size() != 2 || parts.at(0).trimmed().isEmpty() || parts.at(1).trimmed().isEmpty()) {
        fail(i18n::text("cli.optifine.error.invalidSelectionFormat"));
        return 2;
    }
    const auto gameVersion = parts.at(0).trimmed();
    const auto buildId = parts.at(1).trimmed();
    const auto build = optiFineBuild(gameVersion, buildId,
                                     buildId.contains(QStringLiteral("_pre")));
    if (!build.isValid()) {
        fail(i18n::text("cli.optifine.error.unknownBuild").arg(selection));
        return 2;
    }

    OptiFineAutoSource source;
    const bool hasUrl = parser.isSet(QStringLiteral("optifine-source-url"));
    const bool hasSha1 = parser.isSet(QStringLiteral("optifine-source-sha1"));
    const bool hasSize = parser.isSet(QStringLiteral("optifine-source-size"));
    const bool hasPublisher = parser.isSet(QStringLiteral("optifine-source-publisher"));
    if (hasUrl || hasSha1 || hasSize || hasPublisher) {
        if (!hasUrl || !hasSha1 || !hasSize || !hasPublisher) {
            fail(i18n::text("cli.optifine.error.incompleteAutoSource"));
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
    say(i18n::text("cli.optifine.plan.heading"));
    say(i18n::text("cli.optifine.plan.summary")
            .arg(plan.gameVersion, plan.optiFineVersion, plan.build.displayName));
    say(i18n::text("cli.optifine.plan.versionIdAndTarget").arg(plan.fullId, gameRoot));
    say(i18n::text("cli.optifine.plan.java").arg(plan.javaText));
    say(i18n::text("cli.optifine.plan.sizes")
            .arg(plan.downloadBytes)
            .arg(plan.packageBytes < 0 ? i18n::text("cli.optifine.plan.packagePending")
                                       : i18n::text("cli.optifine.plan.bytes").arg(plan.packageBytes))
            .arg(plan.reusableBytes));
    for (const auto &category : plan.categories) {
        say(i18n::text("cli.optifine.plan.categoryLine")
                .arg(installCategoryDisplayName(category.name), QString::number(category.count),
                     QString::number(category.bytes), QString::number(category.reusable)));
    }
    say(i18n::text("cli.optifine.plan.guidance").arg(plan.guidance));

    if (!parser.isSet(QStringLiteral("optifine-package")) && !plan.automaticAvailable) {
        fail(i18n::text("cli.optifine.error.packageMissing").arg(plan.guidance));
        return 1;
    }
    if (java.isEmpty()) {
        fail(i18n::text("cli.optifine.error.missingJava"));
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
            say(i18n::text("cli.optifine.result.installerOutput").arg(QString::fromUtf8(result.installerOutput).right(2000)));
        return 1;
    }
    say(i18n::text("cli.optifine.result.completed")
            .arg(result.fullId, result.versionDirectory));
    const auto packageSource =
        result.downloaded ? i18n::text("cli.optifine.result.packageDownloaded")
                          : result.reusedPackage
                                ? i18n::text("cli.optifine.result.packageReused")
                                : i18n::text("cli.optifine.result.packageLocal");
    say(i18n::text("cli.optifine.result.package")
            .arg(result.packagePath, result.packageSha1,
                 QString::number(result.packageBytes), packageSource));
    for (const auto &note : result.notes) say(i18n::text("cli.common.note").arg(note));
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
        fail(i18n::text("cli.verify.error.missingArgs"));
        return 2;
    }
    const auto directory = resolveVersionDirectory(parser, gameRoot, version);
    const auto java = parser.value(QStringLiteral("java"));
    say(i18n::text("cli.verify.status.checking").arg(directory, java.isEmpty()
                                                           ? i18n::text("cli.verify.javaUnspecified")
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
    say(i18n::text("cli.verify.status.installDirectory").arg(files).arg(human(bytes)));
    if (!report.version.isEmpty())
        say(i18n::text("cli.verify.status.versionAndJava")
                .arg(report.version, report.javaVersion));
    if (!report.gameArchitecture.isEmpty() || !report.runtimeChoice.isEmpty()) {
        say(i18n::text("cli.common.gameArchitecture")
                .arg(report.gameArchitecture.isEmpty() ? i18n::text("cli.common.none")
                                                       : report.gameArchitecture,
                     report.runtimeChoice));
        if (report.translated)
            say(i18n::text("cli.verify.status.translated"));
    }
    for (const auto &note : report.notes) say(i18n::text("cli.verify.status.note").arg(note));
    if (report.ready()) {
        say(i18n::text("cli.verify.result.passed"));
        return 0;
    }
    fail(i18n::text("cli.verify.result.failed").arg(report.issues.size()));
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
        fail(i18n::text("cli.launch.error.missingArgs"));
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
                         case LaunchPhase::Preparing: name = i18n::text("cli.launch.phase.preparing"); break;
                         case LaunchPhase::Starting: name = i18n::text("cli.launch.phase.starting"); break;
                         case LaunchPhase::Running: name = i18n::text("cli.launch.phase.running"); break;
                         case LaunchPhase::Failed: name = i18n::text("cli.launch.phase.failed"); break;
                         case LaunchPhase::Exited: name = i18n::text("cli.launch.phase.exited"); break;
                         }
                         say(i18n::text("cli.launch.phaseLine")
                                 .arg(timer.elapsed() / 1000.0, 0, 'f', 1)
                                 .arg(name, detail.left(600)));
                         if (phase == LaunchPhase::Running) {
                             if (!running) {
                                 running = true;
                                 say(i18n::text("cli.launch.status.processId").arg(launcher.processId()));
                                 QTimer::singleShot(10000, [&launcher] {
                                     say(i18n::text("cli.launch.status.memory")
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
                                     say(i18n::text("cli.launch.status.waitTimeout").arg(wait));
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
    say(i18n::text("cli.launch.status.starting")
            .arg(versionDirectory, java, instanceDirectory, player));
    launcher.start(request);
    if (!launcher.running()) return 1;
    if (!launcher.gameArchitecture().isEmpty()) {
        say(i18n::text("cli.common.gameArchitecture")
                .arg(launcher.gameArchitecture(),
                     launcher.translated() ? i18n::text("cli.launch.architecture.translated")
                                           : launcher.runtimeChoice()));
    }
    say(i18n::text("cli.launch.status.commandLine").arg(launcher.commandLine()));
    QCoreApplication::instance()->exec();
    if (exitCode == 0 && !running) exitCode = 1;
    say(i18n::text("cli.launch.status.memoryEnd")
            .arg(readRssKb(
#ifdef Q_OS_UNIX
                     ::getpid()
#else
                     0
#endif
                 )
                     / 1024.0,
                 0, 'f', 1));
    say(i18n::text("cli.launch.status.logPath").arg(launcher.logPath()));
    const auto excerpt = launcher.logExcerpt();
    if (!excerpt.isEmpty()) say(i18n::text("cli.launch.status.recentOutput").arg(excerpt.right(1500)));
    return exitCode;
}

} // namespace

int compatCheckMode(const QCommandLineParser &parser)
{
    if (!parser.isSet(QStringLiteral("catalog-cache"))) {
        fail(i18n::text("cli.compat.error.missingCache"));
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
            fail(i18n::text("cli.compat.error.writeReport").arg(target, file.errorString()));
            return 2;
        }
        say(i18n::text("cli.compat.result.report")
                .arg(target)
                .arg(payload.size())
                .arg(result.report.value(QStringLiteral("records")).toArray().size()));
    }
    return 0;
}

int compatRecordMode(const QCommandLineParser &parser)
{
    if (!parser.isSet(QStringLiteral("ledger"))) {
        fail(i18n::text("cli.compat.error.missingLedger"));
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
        fail(i18n::text("cli.compat.error.readRecord").arg(recordPath));
        return 2;
    }
    const auto document = QJsonDocument::fromJson(body);
    if (!document.isObject()) {
        fail(i18n::text("cli.compat.error.recordNotJsonObject").arg(recordPath));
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
        say(i18n::text("cli.compat.result.unchanged")
                .arg(result.key)
                .arg(result.recordCount));
    } else {
        say(i18n::text("cli.compat.result.recorded")
                .arg(result.replaced ? i18n::text("cli.compat.result.overwritten")
                                     : i18n::text("cli.compat.result.appended"),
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
        fail(i18n::text("cli.mods.error.missingModFile"));
        return 2;
    }
    QString modsDir = parser.value(QStringLiteral("mods-dir"));
    if (modsDir.isEmpty() && parser.isSet(QStringLiteral("instance")))
        modsDir = QDir(parser.value(QStringLiteral("instance"))).filePath(QStringLiteral("mods"));
    if (modsDir.trimmed().isEmpty()) {
        fail(i18n::text("cli.mods.error.missingModsDir"));
        return 2;
    }
    const auto versionDir = parser.value(QStringLiteral("version-dir"));
    if (versionDir.trimmed().isEmpty()) {
        fail(i18n::text("cli.mods.error.missingVersionDir"));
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
            fail(i18n::text("cli.mods.error.unknownJavaVersion")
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
    say(i18n::text("cli.mods.status.preview")
            .arg(target.modsDirectory, target.versionDirectory, policy.name()));
    const auto preview = app.preview(target, modFiles);
    say(modDependencyPreviewText(preview));
    if (!preview.ok) return 1;
    if (!parser.isSet(QStringLiteral("mods-confirm"))) {
        say(i18n::text("cli.mods.status.previewOnly"));
        return 0;
    }
    if (!preview.installable()) {
        fail(i18n::text("cli.mods.error.pendingItems"));
        return 1;
    }
    say(i18n::text("cli.mods.status.confirm"));
    const auto result = app.confirm(preview);
    say(modDependencyInstallText(result));
    return result.ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    // 与 GUI main 的 applicationName 保持一致：QStandardPaths::AppDataLocation 由应用名决定，
    // CLI 与界面才能共享 language.txt、lang/ 外置语言目录及其他应用数据。
    app.setApplicationName("Local Launcher");
    // 与 GUI main 同一入口：按保存选择/系统语言载入界面语言（未调用时 i18n 固定用内置简中）。
    i18n::initialize();
    // --lang 需在构建帮助文本前生效（parser.process 遇到 --help 会立即打印并退出）。
    for (int index = 1; index < argc; ++index) {
        const QString argument = QString::fromLocal8Bit(argv[index]);
        QString languageCode;
        if (argument == QStringLiteral("--lang") && index + 1 < argc)
            languageCode = QString::fromLocal8Bit(argv[index + 1]);
        else if (argument.startsWith(QStringLiteral("--lang=")))
            languageCode = argument.mid(QStringLiteral("--lang=").size());
        if (languageCode.isEmpty())
            continue;
        languageCode = languageCode.trimmed();
        if (i18n::availableLanguages().contains(languageCode))
            i18n::selectLanguage(languageCode);
        break;
    }
    QCommandLineParser parser;
    parser.setApplicationDescription(
        i18n::text("cli.help.description"));
    parser.addHelpOption();
    parser.addOption({QStringLiteral("lang"), i18n::text("cli.help.option.lang"),
                      i18n::text("cli.help.value.languageCode")});
    parser.addOption({QStringLiteral("install"), i18n::text("cli.help.option.install"), i18n::text("cli.help.value.version")});
    parser.addOption({QStringLiteral("install-java"), i18n::text("cli.help.option.installJava"),
                      i18n::text("cli.help.value.component")});
    parser.addOption({QStringLiteral("install-optifine"),
                      i18n::text("cli.help.option.installOptifine"),
                      i18n::text("cli.help.value.selection")});
    parser.addOption({QStringLiteral("optifine-package"),
                      i18n::text("cli.help.option.optifinePackage"),
                      i18n::text("cli.help.value.file")});
    parser.addOption({QStringLiteral("optifine-source-url"),
                      i18n::text("cli.help.option.optifineSourceUrl"), i18n::text("cli.help.value.address")});
    parser.addOption({QStringLiteral("optifine-source-sha1"),
                      i18n::text("cli.help.option.optifineSourceSha1"), QStringLiteral("SHA1")});
    parser.addOption({QStringLiteral("optifine-source-size"),
                      i18n::text("cli.help.option.optifineSourceSize"), i18n::text("cli.help.value.bytes")});
    parser.addOption({QStringLiteral("optifine-source-publisher"),
                      i18n::text("cli.help.option.optifineSourcePublisher"), i18n::text("cli.help.value.note")});
    parser.addOption({QStringLiteral("verify"), i18n::text("cli.help.option.verify"), i18n::text("cli.help.value.version")});
    parser.addOption({QStringLiteral("launch"), i18n::text("cli.help.option.launch"),
                      i18n::text("cli.help.value.version")});
    parser.addOption({QStringLiteral("game-root"), i18n::text("cli.help.option.gameRoot"),
                      i18n::text("cli.help.value.directory")});
    parser.addOption({QStringLiteral("java-root"), i18n::text("cli.help.option.javaRoot"),
                      i18n::text("cli.help.value.directory")});
    parser.addOption({QStringLiteral("cache"), i18n::text("cli.help.option.cache"), i18n::text("cli.help.value.directory")});
    parser.addOption({QStringLiteral("reuse-root"), i18n::text("cli.help.option.reuseRoot"),
                      i18n::text("cli.help.value.directory")});
    parser.addOption({QStringLiteral("system-java"), i18n::text("cli.help.option.systemJava"),
                      i18n::text("cli.help.value.path")});
    parser.addOption({QStringLiteral("java"), i18n::text("cli.help.option.java"),
                      i18n::text("cli.help.value.path")});
    parser.addOption({QStringLiteral("version-dir"), i18n::text("cli.help.option.versionDir"),
                      i18n::text("cli.help.value.directory")});
    parser.addOption({QStringLiteral("instance"), i18n::text("cli.help.option.instance"),
                      i18n::text("cli.help.value.directory")});
    parser.addOption({QStringLiteral("player"), i18n::text("cli.help.option.player"), i18n::text("cli.help.value.name")});
    parser.addOption({QStringLiteral("wait"), i18n::text("cli.help.option.wait"), i18n::text("cli.help.value.seconds")});
    parser.addOption({QStringLiteral("width"), i18n::text("cli.help.option.width"), i18n::text("cli.help.value.pixels")});
    parser.addOption({QStringLiteral("height"), i18n::text("cli.help.option.height"), i18n::text("cli.help.value.pixels")});
    parser.addOption({QStringLiteral("major"), i18n::text("cli.help.option.major"),
                      i18n::text("cli.help.value.version")});
    parser.addOption({QStringLiteral("source"), i18n::text("cli.help.option.source"),
                      i18n::text("cli.help.value.source")});
    parser.addOption({QStringLiteral("lock-source"),
                      i18n::text("cli.help.option.lockSource")});
    parser.addOption({QStringLiteral("allow-metadata-source-switch"),
                      i18n::text("cli.help.option.allowMetadataSourceSwitch")});
    parser.addOption({QStringLiteral("local-file"),
                      i18n::text("cli.help.option.localFile"),
                      i18n::text("cli.help.value.mapping")});
    parser.addOption({QStringLiteral("allow-file-source"),
                      i18n::text("cli.help.option.allowFileSource"),
                      i18n::text("cli.help.value.relativePath")});
    parser.addOption({QStringLiteral("skip-java"), i18n::text("cli.help.option.skipJava")});
    parser.addOption({QStringLiteral("loader"),
                      i18n::text("cli.help.option.loader"),
                      i18n::text("cli.help.value.loader")});
    parser.addOption({QStringLiteral("optifine"),
                      i18n::text("cli.help.option.optifine"),
                      i18n::text("cli.help.value.build")});
    parser.addOption({QStringLiteral("compat-check"),
                      i18n::text("cli.help.option.compatCheck")});
    parser.addOption({QStringLiteral("compat-record"),
                      i18n::text("cli.help.option.compatRecord"),
                      i18n::text("cli.help.value.file")});
    parser.addOption({QStringLiteral("catalog-cache"),
                      i18n::text("cli.help.option.catalogCache"),
                      i18n::text("cli.help.value.directory")});
    parser.addOption({QStringLiteral("catalog-index"),
                      i18n::text("cli.help.option.catalogIndex"),
                      i18n::text("cli.help.value.file")});
    parser.addOption({QStringLiteral("catalog-snapshot"),
                      i18n::text("cli.help.option.catalogSnapshot"),
                      i18n::text("cli.help.value.file")});
    parser.addOption({QStringLiteral("aux-dir"),
                      i18n::text("cli.help.option.auxDir"),
                      i18n::text("cli.help.value.directory")});
    parser.addOption({QStringLiteral("workspace-root"),
                      i18n::text("cli.help.option.workspaceRoot"),
                      i18n::text("cli.help.value.directory")});
    parser.addOption({QStringLiteral("evidence"),
                      i18n::text("cli.help.option.evidence"), i18n::text("cli.help.value.file")});
    parser.addOption({QStringLiteral("ledger"),
                      i18n::text("cli.help.option.ledger"), i18n::text("cli.help.value.file")});
    parser.addOption({QStringLiteral("report"),
                      i18n::text("cli.help.option.report"),
                      i18n::text("cli.help.value.file")});
    parser.addOption({QStringLiteral("replace"),
                      i18n::text("cli.help.option.replace")});
    parser.addOption({QStringLiteral("now"),
                      i18n::text("cli.help.option.now"),
                      i18n::text("cli.help.value.time")});
    parser.addOption({QStringLiteral("mod-add"),
                      i18n::text("cli.help.option.modAdd"),
                      i18n::text("cli.help.value.modFile")});
    parser.addOption({QStringLiteral("mods-confirm"),
                      i18n::text("cli.help.option.modsConfirm")});
    parser.addOption({QStringLiteral("mods-dir"),
                      i18n::text("cli.help.option.modsDir"),
                      i18n::text("cli.help.value.directory")});
    parser.addOption({QStringLiteral("mods-game-version"),
                      i18n::text("cli.help.option.modsGameVersion"),
                      i18n::text("cli.help.value.version")});
    parser.process(app);

    if (parser.isSet(QStringLiteral("lang"))) {
        QString languageError;
        if (!i18n::selectLanguage(parser.value(QStringLiteral("lang")), &languageError)) {
            fail(languageError);
            return 2;
        }
    }

    DownloadSource source = downloadSourceFromEnvironment();
    if (parser.isSet(QStringLiteral("source"))
        && !parseDownloadSource(parser.value(QStringLiteral("source")), &source)) {
        fail(i18n::text("cli.error.unknownDownloadSource").arg(parser.value(QStringLiteral("source"))));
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
    fail(i18n::text("cli.error.noMode"));
    return 2;
}
