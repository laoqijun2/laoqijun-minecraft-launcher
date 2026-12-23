#include "quickbridge.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <QUrl>
#include <QtGlobal>

namespace {
QString firstLine(const QString &text)
{
    return text.section('\n', 0, 0);
}
}

QuickBridge::QuickBridge(QObject *parent) : QObject(parent)
{
    connect(&watcher, &QFutureWatcher<Readiness>::finished, this, &QuickBridge::checkFinished);
    connect(&catalogWatcher, &QFutureWatcher<Catalog>::finished, this,
            &QuickBridge::catalogFinished);
    connect(&refreshWatcher, &QFutureWatcher<Catalog>::finished, this,
            &QuickBridge::versionRefreshFinished);
    connect(&previewWatcher, &QFutureWatcher<VersionPreview>::finished, this,
            &QuickBridge::previewFinished);
    connect(&installWatcher, &QFutureWatcher<InstallResult>::finished, this,
            &QuickBridge::installFinished);
    installTimer.setInterval(250);
    connect(&installTimer, &QTimer::timeout, this, &QuickBridge::pollInstallProgress);
    windowPolicy.setPreference(windowSettings.preference());
    windowPolicy.setIntentHandler([this](WindowIntent intent) { handleWindowIntent(intent); });
    windowPreference = int(windowSettings.preference());
    playerName = QStringLiteral("Player");
    connect(&launcher, &GameLauncher::phaseChanged, this, &QuickBridge::showPhase);

    restoreLastSelection();
    if (!restorePending) resetReport();
    rebuild();
}

QuickBridge::~QuickBridge()
{
    installTimer.stop();
    watcher.cancel();
    watcher.waitForFinished();
}

void QuickBridge::setCatalogSetup(const CatalogSetup &setup)
{
    catalogSetup = setup;
}

void QuickBridge::setInstallSetup(const InstallSetup &setup)
{
    installSetup = setup;
}

void QuickBridge::setWindowIntentHandler(std::function<void(WindowIntent)> handler)
{
    windowIntentHandler = std::move(handler);
}

void QuickBridge::setReportHandler(std::function<void(const Readiness &)> handler)
{
    reportHandler = std::move(handler);
}

void QuickBridge::setVersionRefreshDelay(int milliseconds)
{
    versionRefreshDelay = milliseconds;
}

void QuickBridge::beginBackgroundRefresh()
{
    if (versionRefreshScheduled) return;
    versionRefreshScheduled = true;
    if (catalogSetup.fetch)
        QTimer::singleShot(versionRefreshDelay, this, &QuickBridge::refreshVersions);
}

void QuickBridge::registerCatalogWindow(QObject *window)
{
    catalogWindowObject = window;
}

QString QuickBridge::selectedInstanceId() const
{
    return instanceStore.selected().id;
}

void QuickBridge::restoreLastSelection()
{
    const auto restored = instanceStore.selected();
    if (!restored.isValid()) {
        resetReport();
        return;
    }
    if (!QFileInfo(restored.versionDirectory).isDir()) {
        resetReport();
        badge = QStringLiteral("需要处理");
        hint = QStringLiteral("上次选择的实例「%1」对应的游戏版本目录已不存在（%2）。"
                              "请重新选择游戏目录，或重新检查后为它建立实例。")
                   .arg(restored.name, QDir::toNativeSeparators(restored.versionDirectory));
        return;
    }
    gamePath = QDir::toNativeSeparators(restored.versionDirectory);
    if (QFileInfo(restored.javaExecutable).isFile())
        javaPath = QDir::toNativeSeparators(restored.javaExecutable);
    badge = QStringLiteral("恢复上次实例");
    title = QStringLiteral("启动前检查");
    description = QStringLiteral("选择本地原版游戏和 Java，检查所需文件。");
    hint = QStringLiteral("已恢复上次的实例「%1」，正在核对本地文件；"
                          "可直接改选其他实例或账号。")
               .arg(restored.name);
    checkText = QStringLiteral("开始检查");
    launchEnabled = false;
    ready = false;
    restorePending = true;
    // 首帧绘制后才开始必要的本地检查，冷启动不会被检查或后台取数拖慢。
    QTimer::singleShot(0, this, [this] {
        if (!restorePending) return;
        restorePending = false;
        beginCheck(true);
    });
}

void QuickBridge::resetReport()
{
    report = Readiness{};
    issues.clear();
    failureReport.clear();
    badge = QStringLiteral("等待检查");
    title = QStringLiteral("启动前检查");
    description = QStringLiteral("选择本地原版游戏和 Java，检查所需文件。");
    hint = QStringLiteral("检查不会修改文件，也不会启动游戏。");
    idleHint = hint;
    checkText = QStringLiteral("开始检查");
    ready = false;
    launchEnabled = false;
}

void QuickBridge::noteSelectionChange()
{
    ++selectionEpoch;
    restorePending = false;
    resetReport();
}

void QuickBridge::setGamePath(const QString &path)
{
    if (gamePath == path) return;
    gamePath = path;
    noteSelectionChange();
    rebuild();
}

void QuickBridge::setJavaPath(const QString &path)
{
    if (javaPath == path) return;
    javaPath = path;
    noteSelectionChange();
    rebuild();
}

void QuickBridge::startCheck()
{
    if (manualChecking) {
        manualChecking = false;
        watcher.cancel();
        return;
    }
    if (gamePath.trimmed().isEmpty() || javaPath.trimmed().isEmpty()) {
        hint = QStringLiteral("请先选择游戏目录和 Java 运行时。");
        rebuild();
        return;
    }
    resetReport();
    manualChecking = true;
    badge = QStringLiteral("检查中");
    title = QStringLiteral("正在检查本地文件");
    description = QStringLiteral("正在核对客户端、依赖库和游戏资源…");
    checkText = QStringLiteral("取消检查");
    rebuild();
    beginCheck(false);
}

void QuickBridge::beginCheck(bool automatic)
{
    const auto game = gamePath.trimmed();
    const auto java = javaPath.trimmed();
    if (game.isEmpty() || java.isEmpty()) {
        if (automatic) hint = QStringLiteral("请先选择游戏目录和 Java 运行时。");
        rebuild();
        return;
    }
    automaticCheck = automatic;
    checkEpoch = selectionEpoch;
    if (automatic) {
        badge = QStringLiteral("检查中");
        title = QStringLiteral("正在检查当前实例");
        description = QStringLiteral("正在核对客户端、依赖库和游戏资源…");
        checkText = QStringLiteral("开始检查");
        rebuild();
    }
    watcher.setFuture(checkLocalGame(game, java));
}

void QuickBridge::checkFinished()
{
    const bool automatic = automaticCheck;
    const bool stale = automatic && selectionEpoch != checkEpoch;
    automaticCheck = false;
    manualChecking = false;
    if (watcher.isCanceled()) {
        resetReport();
        hint = QStringLiteral("检查已取消，本地文件保持原样。");
        rebuild();
        return;
    }
    // 玩家已经改选：迟到结果不覆盖当前选择，也不改写提示与启动状态。
    if (stale) return;
    resetReport();
    const auto result = watcher.result();
    report = result;
    checkText = QStringLiteral("重新检查");
    if (result.ready() && !result.javaExecutable.isEmpty())
        lastCheckedJava = result.javaExecutable;
    // 当前检查版本已有实例时，首页选择跟随到它。
    if (result.ready()) {
        const auto current = instanceStore.instance(selectedInstanceId());
        if (!current.isValid() || current.versionDirectory != result.versionDirectory) {
            for (const auto &saved : instanceStore.instances()) {
                if (saved.versionDirectory != result.versionDirectory) continue;
                if (instanceStore.select(saved.id)) break;
            }
        }
    }
    launchEnabled = result.ready() && !launcher.running();
    ready = result.ready();
    if (result.ready()) {
        badge = QStringLiteral("文件检查通过");
        title = QStringLiteral("本地文件检查通过");
        const auto note = result.notes.join(QStringLiteral("；"));
        hint = note.isEmpty() ? QStringLiteral("尚未启动游戏，兼容性待实际验证。")
                              : note + QStringLiteral("；兼容性待实际验证。");
        if (pendingInstanceAfterInstall) {
            pendingInstanceAfterInstall = false;
            if (ensureInstance()) {
                hint = installSummary.isEmpty()
                    ? QStringLiteral("安装完成，已准备可启动的游戏实例。")
                    : installSummary + QStringLiteral("；已准备可启动的游戏实例。");
            }
        }
    } else {
        pendingInstanceAfterInstall = false;
        issues = result.issues;
        badge = QStringLiteral("需要处理");
        title = QStringLiteral("发现 %1 个问题").arg(issues.size());
        hint = issues.isEmpty() ? QStringLiteral("请核对所选目录和文件后重试。") : issues.first();
    }
    QStringList info;
    if (!result.version.isEmpty()) info << QStringLiteral("Minecraft ") + result.version;
    if (!result.loaderVersion.isEmpty())
        info << result.loaderName + QLatin1Char(' ') + result.loaderVersion;
    if (!result.javaVersion.isEmpty()) {
        info << (result.javaArchitecture.isEmpty()
                     ? QStringLiteral("Java %1（架构未核验）").arg(result.javaVersion)
                     : QStringLiteral("Java %1（%2）").arg(result.javaVersion,
                                                          result.javaArchitecture));
    }
    description = info.isEmpty() ? QStringLiteral("请核对所选目录和文件后重试。")
                                 : info.join(QStringLiteral("   ·   "));
    rebuild();
    if (reportHandler) reportHandler(report);
}

void QuickBridge::refreshVersions()
{
    if (!catalogSetup.fetch || refreshWatcher.isRunning()) return;
    CatalogSetup setup = catalogSetup;
    if (setup.cache.directory.isEmpty()) setup.cache = CatalogCache::defaults();
    refreshWatcher.setFuture(loadCatalog(setup.fetch, setup.cache, setup.source));
}

void QuickBridge::versionRefreshFinished()
{
    const auto result = refreshWatcher.result();
    // 刷新失败不改写首页：本地实例仍可检查并启动。
    if (!result.ok()) return;
    if (!gamePath.trimmed().isEmpty() || watcher.isRunning() || launcher.running()
        || hint != idleHint)
        return;
    hint = QStringLiteral("后台已刷新官方版本清单：共 %1 个版本，最新正式版 %2。")
               .arg(result.versions.size())
               .arg(result.latestRelease);
    rebuild();
}

void QuickBridge::selectInstance(int index)
{
    if (index < 0 || index >= instanceList.size()) return;
    const auto id = instanceList.at(index).toMap().value(QStringLiteral("id")).toString();
    if (id.isEmpty() || !instanceStore.select(id)) return;
    const auto item = instanceStore.instance(id);
    if (!item.isValid()) return;
    // 改选到另一个游戏版本的实例时，填入它记录的目录与 Java 并重新做必要检查；
    // 同一版本的实例只切换存档、模组和配置。
    const auto current = gamePath.trimmed().isEmpty()
        ? QString()
        : QFileInfo(QDir::fromNativeSeparators(gamePath.trimmed())).absoluteFilePath();
    if (QFileInfo(item.versionDirectory).absoluteFilePath() != current) {
        applyInstanceSelection(item);
        return;
    }
    hint = QStringLiteral("已选择实例 %1；启动时使用它自己的存档、模组和配置。").arg(item.name);
    rebuild();
}

void QuickBridge::applyInstanceSelection(const GameInstance &item)
{
    if (!item.isValid()) return;
    if (!QFileInfo(item.versionDirectory).isDir()) {
        noteSelectionChange();
        badge = QStringLiteral("需要处理");
        hint = QStringLiteral("实例「%1」对应的游戏版本目录已不存在（%2）。")
                   .arg(item.name, QDir::toNativeSeparators(item.versionDirectory));
        rebuild();
        return;
    }
    noteSelectionChange();
    gamePath = QDir::toNativeSeparators(item.versionDirectory);
    if (QFileInfo(item.javaExecutable).isFile())
        javaPath = QDir::toNativeSeparators(item.javaExecutable);
    hint = QStringLiteral("已选择实例「%1」；启动时使用它自己的存档、模组和配置。")
               .arg(item.name);
    rebuild();
    beginCheck(true);
}

void QuickBridge::selectAccount(int index)
{
    if (index < 0 || index >= accountList.size()) return;
    const auto uuid = accountList.at(index).toMap().value(QStringLiteral("uuid")).toString();
    const auto name = accountList.at(index).toMap().value(QStringLiteral("name")).toString();
    if (uuid.isEmpty() || !accountStore.select(uuid)) return;
    playerName = name;
    hint = QStringLiteral("已切换到离线账号 %1；重启后会继续使用它。").arg(name);
    rebuild();
}

void QuickBridge::setPlayerName(const QString &name)
{
    if (playerName == name) return;
    playerName = name;
    rebuild();
}

void QuickBridge::savePlayer(const QString &name)
{
    QString error;
    const auto saved = accountStore.add(name, &error);
    if (!saved.isValid()) {
        hint = error.isEmpty() ? QStringLiteral("无法保存这个离线账号") : error;
        rebuild();
        return;
    }
    accountStore.select(saved.uuid);
    playerName = saved.name;
    hint = QStringLiteral("已保存离线账号 %1；重启后会继续使用它。").arg(saved.name);
    rebuild();
}

void QuickBridge::setWindowPreference(int index)
{
    if (index < 0 || index > 2) return;
    const auto preference = WindowPreference(index);
    windowPolicy.setPreference(preference);
    windowSettings.save(preference);
    windowPreference = index;
    rebuild();
}

void QuickBridge::handleWindowIntent(WindowIntent intent)
{
    if (intent == WindowIntent::Quit) launcher.detach();
    if (windowIntentHandler) windowIntentHandler(intent);
}

QString QuickBridge::runningHint() const
{
    switch (windowPolicy.preference()) {
    case WindowPreference::Keep:
        return QStringLiteral("窗口保持原样；关闭游戏后可再次启动。");
    case WindowPreference::HideUntilExit:
        return QStringLiteral("启动器窗口将隐藏，游戏结束或崩溃后恢复。");
    case WindowPreference::QuitOnSuccess:
        return QStringLiteral("启动器将完全退出，游戏独立继续运行。");
    }
    return {};
}

QString QuickBridge::recoverySuggestion(const QString &reason)
{
    if (reason.contains(QStringLiteral("提前退出")) || reason.contains(QStringLiteral("异常结束")))
        return QStringLiteral("查看日志里的错误行，确认游戏版本与 Java 运行时匹配后重试。");
    if (reason.contains(QStringLiteral("缺失")) || reason.contains(QStringLiteral("找不到")))
        return QStringLiteral("核对游戏目录和 Java 运行时路径，补齐缺少的文件后重新检查。");
    if (reason.contains(QStringLiteral("无法启动 Java")))
        return QStringLiteral("确认 Java 可执行文件仍然存在并且可以运行，然后重试。");
    if (reason.contains(QStringLiteral("继承版本")))
        return QStringLiteral("改选独立的原版实例后再启动。");
    return QStringLiteral("核对游戏目录、Java 运行时和日志后重试。");
}

bool QuickBridge::ensureInstance()
{
    const auto current = instanceStore.instance(selectedInstanceId());
    if (current.isValid()) {
        if (current.versionDirectory != report.versionDirectory
            && QFileInfo(current.versionDirectory).isDir()) {
            hint = QStringLiteral("所选实例「%1」属于游戏版本 %2，与当前检查的 %3 不同；"
                                  "请重新选择实例，或为当前版本新建实例。")
                       .arg(current.name, current.gameVersion, report.version);
            rebuild();
            return false;
        }
        if (current.versionDirectory == report.versionDirectory) {
            if (!instanceStore.hasSelection() || instanceStore.selected().id != current.id)
                instanceStore.select(current.id);
            return true;
        }
    }
    QString error;
    const auto created = instanceStore.create({report.versionDirectory, report.version,
                                           report.javaExecutable}, &error);
    if (!created.isValid()) {
        hint = error.isEmpty() ? QStringLiteral("无法准备游戏实例") : error;
        rebuild();
        return false;
    }
    rebuild();
    return true;
}

void QuickBridge::launchOrStop()
{
    if (launcher.running()) {
        launcher.stop();
        return;
    }
    if (!report.ready()) return;
    const auto name = playerName.trimmed();
    if (name.isEmpty()) {
        hint = QStringLiteral("请先填写或选择离线玩家名");
        rebuild();
        return;
    }
    if (!ensureInstance()) return;
    const auto chosen = instanceStore.selected();
    if (!chosen.isValid()) {
        hint = QStringLiteral("请先选择一个游戏实例");
        rebuild();
        return;
    }
    // 该实例指定的运行时优先；与 Home 一样，文件缺失时回落到本轮检查的 Java。
    auto javaRuntime = chosen.hasJavaChoice() ? chosen.javaChoice : chosen.javaExecutable;
    if (chosen.hasJavaChoice() && !QFileInfo(javaRuntime).isFile()) {
        hint = QStringLiteral("实例指定的 Java 运行时不存在：%1；请重新指定或取消指定。")
                   .arg(QDir::toNativeSeparators(javaRuntime));
        rebuild();
        return;
    }
    if (!chosen.hasJavaChoice()
        && (javaRuntime.isEmpty() || !QFileInfo(javaRuntime).isFile())) {
        javaRuntime = report.javaExecutable;
        QString error;
        if (!instanceStore.rememberJava(chosen.id, javaRuntime, &error) && !error.isEmpty())
            hint = error;
    }
    // 记住这次使用的离线身份：重启后首页恢复同一个离线账号。
    if (const auto saved = accountStore.remember(name); saved.isValid()) playerName = saved.name;
    launchEnabled = false;
    rebuild();
    LaunchRequest request;
    request.versionDirectory = report.versionDirectory;
    request.javaExecutable = javaRuntime;
    request.username = name;
    request.instanceDirectory = chosen.directory;
    launcher.start(request);
}

void QuickBridge::launchFailed(const QString &detail)
{
    const auto reason = redactSecrets(detail);
    const auto suggestion = recoverySuggestion(reason);
    const auto excerpt = launcher.logExcerpt();
    failureReport = QStringList{
        QStringLiteral("原因：") + reason,
        QStringLiteral("恢复建议：") + suggestion,
        QStringLiteral("日志：") + (excerpt.isEmpty() ? QStringLiteral("（游戏没有输出）") : excerpt),
    };
    if (!launcher.logPath().isEmpty())
        failureReport << QStringLiteral("日志文件：") + launcher.logPath();
    issues = failureReport;
    badge = QStringLiteral("启动失败");
    title = QStringLiteral("启动失败");
    hint = firstLine(reason);
    description = QStringLiteral("恢复建议：") + suggestion;
    launchEnabled = report.ready();
    windowPolicy.launchFailed();
}

void QuickBridge::showPhase(LaunchPhase phase, const QString &detail)
{
    switch (phase) {
    case LaunchPhase::Preparing:
        badge = QStringLiteral("准备启动");
        title = QStringLiteral("正在准备启动");
        hint = detail;
        break;
    case LaunchPhase::Starting:
        badge = QStringLiteral("启动中");
        title = QStringLiteral("游戏正在启动");
        hint = detail;
        windowPolicy.launchStarting();
        break;
    case LaunchPhase::Running:
        badge = QStringLiteral("游戏运行中");
        title = QStringLiteral("游戏已启动");
        hint = runningHint();
        windowPolicy.launchSucceeded();
        break;
    case LaunchPhase::Failed:
        launchFailed(detail);
        break;
    case LaunchPhase::Exited:
        badge = QStringLiteral("游戏已退出");
        title = QStringLiteral("游戏已退出");
        hint = detail;
        launchEnabled = report.ready();
        windowPolicy.gameEnded();
        break;
    }
    rebuild();
}

void QuickBridge::openCatalog()
{
    if (catalogOpen) {
        rebuild();
        return;
    }
    catalogOpen = true;
    selectedVersionId.clear();
    preview = VersionPreview{};
    previewLoaded = false;
    confirming = false;
    catalog = Catalog{};
    catalogStatus = QStringLiteral("正在读取官方版本清单…");
    versionList.clear();
    emit versionsChanged();
    rebuild();
    ++catalogRequest;
    CatalogSetup setup = catalogSetup;
    if (setup.cache.directory.isEmpty()) setup.cache = CatalogCache::defaults();
    catalogSetup = setup;
    catalogWatcher.setFuture(loadCatalog(setup.fetch, setup.cache, setup.source));
}

void QuickBridge::closeCatalog()
{
    catalogOpen = false;
    confirming = false;
    rebuild();
}

void QuickBridge::catalogFinished()
{
    if (!catalogOpen) return;
    const auto result = catalogWatcher.result();
    catalog = result;
    if (!result.ok()) {
        catalogStatus = QStringLiteral("无法读取官方版本清单：%1").arg(result.error);
        versionList.clear();
        emit versionsChanged();
        rebuild();
        return;
    }
    catalogStatus = QStringLiteral("共 %1 个版本。最新正式版 %2 · 最新快照 %3")
                        .arg(result.versions.size())
                        .arg(result.latestRelease, result.latestSnapshot);
    QVariantList list;
    for (const auto &version : result.versions) {
        list.append(QVariantMap{{QStringLiteral("id"), version.id},
                                {QStringLiteral("type"), version.type},
                                {QStringLiteral("typeLabel"), typeLabel(version.type, version.id)}});
    }
    versionList = list;
    emit versionsChanged();
    rebuild();
}

QString QuickBridge::typeLabel(const QString &type, const QString &id)
{
    if (type == QStringLiteral("release")) return QStringLiteral("正式版");
    if (type == QStringLiteral("old_alpha")) return QStringLiteral("远古 Alpha");
    if (type == QStringLiteral("old_beta")) return QStringLiteral("远古 Beta");
    if (type == QStringLiteral("snapshot")) {
        if (id.contains(QStringLiteral("-pre"))) return QStringLiteral("快照 · 预发布");
        if (id.contains(QStringLiteral("-rc"))) return QStringLiteral("快照 · 候选");
        return QStringLiteral("快照");
    }
    return type;
}

void QuickBridge::selectVersion(int index)
{
    if (!catalogOpen || index < 0 || index >= catalog.versions.size()) return;
    const auto &version = catalog.versions.at(index);
    selectedVersionId = version.id;
    preview = VersionPreview{};
    previewLoaded = false;
    ++previewRequest;
    rebuild();
    CatalogSetup setup = catalogSetup;
    previewWatcher.setFuture(previewVersion(version, setup.fetch, setup.cache,
                                            setup.reuseRoot, QString(), QString(),
                                            installSetup.gameRoot, setup.source, false));
}

void QuickBridge::previewFinished()
{
    const auto result = previewWatcher.result();
    // 已切换选择时丢弃旧结果，预览始终对应当前选择。
    if (result.id != selectedVersionId) return;
    preview = result;
    previewLoaded = result.loaded;
    rebuild();
}

QString QuickBridge::sizeText(qint64 bytes)
{
    if (bytes < 0) return QStringLiteral("未知");
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024LL * 1024) return QStringLiteral("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
}

QString QuickBridge::confirmationText() const
{
    const CatalogVersion *version = nullptr;
    for (const auto &candidate : catalog.versions) {
        if (candidate.id == selectedVersionId) {
            version = &candidate;
            break;
        }
    }
    QStringList lines;
    lines << QStringLiteral("版本：%1（%2）")
                 .arg(selectedVersionId,
                      version ? typeLabel(version->type, version->id) : QStringLiteral("未知类型"));
    lines << QStringLiteral("下载源：%1").arg(installSetup.source.name());
    lines << QStringLiteral("安装位置：%1").arg(QDir::toNativeSeparators(installSetup.gameRoot));
    if (previewLoaded) {
        lines << QStringLiteral("预计下载量：%1（可复用 %2）")
                     .arg(sizeText(preview.downloadBytes),
                          sizeText(preview.reusableBytes));
    }
    lines << QStringLiteral("Java：优先复用兼容的本机运行时，缺少时下载官方运行时");
    lines << QString();
    lines << QStringLiteral("确认后开始下载、校验与安装；已校验通过的文件会被复用，"
                            "现有实例与存档不受影响。");
    return lines.join(QLatin1Char('\n'));
}

void QuickBridge::requestInstall()
{
    if (installing || !previewLoaded || selectedVersionId.isEmpty()) return;
    confirming = true;
    rebuild();
}

void QuickBridge::cancelInstall()
{
    confirming = false;
    installStatus = QStringLiteral("已取消安装，没有写入任何文件。");
    rebuild();
}

void QuickBridge::confirmInstall()
{
    confirming = false;
    if (installing || !previewLoaded) return;
    const CatalogVersion *version = nullptr;
    for (const auto &candidate : catalog.versions) {
        if (candidate.id == selectedVersionId) {
            version = &candidate;
            break;
        }
    }
    if (!version) {
        installStatus = QStringLiteral("请先选择一个版本");
        rebuild();
        return;
    }
    installing = true;
    installButtonText = QStringLiteral("正在安装…");
    installStatus = QStringLiteral("正在准备安装…（首选来源：%1，失败时按文件换源）")
                        .arg(installSetup.source.name());
    hint = installStatus;
    installProgress = std::make_shared<InstallProgressState>();
    installTimer.start();
    InstallRequest request;
    request.version = *version;
    request.cache = catalogSetup.cache.directory.isEmpty() ? CatalogCache::defaults()
                                                           : catalogSetup.cache;
    request.fetch = catalogSetup.fetch;
    request.download = installSetup.download;
    request.source = installSetup.source;
    request.allowMetadataSourceSwitch = false;
    request.gameRoot = installSetup.gameRoot;
    request.reuseRoot = catalogSetup.reuseRoot;
    request.javaRoot = installSetup.javaRoot;
    request.systemJava = installSetup.systemJava;
    request.installJava = true;
    request.allowJavaDownload = true;
    installWatcher.setFuture(installVersion(request, installProgress));
    rebuild();
}

QString QuickBridge::progressText() const
{
    if (!installProgress) return QStringLiteral("正在准备安装…");
    QString text = installProgress->phase();
    if (text.isEmpty()) text = QStringLiteral("正在安装…");
    const auto progress = installProgress->progress();
    if (progress.total > 0)
        text += QStringLiteral(" %1/%2 个文件").arg(progress.completed).arg(progress.total);
    if (progress.completedBytes > 0)
        text += QStringLiteral(" · 已取得 %1").arg(sizeText(progress.completedBytes));
    text += QStringLiteral(" · 来源：%1")
                .arg(downloadSourceSummary(progress.reused, progress.downloadedOfficial,
                                           progress.downloadedBmclapi, progress.switched));
    if (!progress.currentSource.isEmpty())
        text += QStringLiteral(" · 最近：%1（%2）").arg(progress.current, progress.currentSource);
    return text;
}

void QuickBridge::pollInstallProgress()
{
    if (!installing) return;
    installStatus = progressText();
    // 与首页一致：安装窗口的状态同时出现在首页提示行。
    hint = installStatus;
    rebuild();
}

void QuickBridge::installFinished()
{
    installing = false;
    installTimer.stop();
    installResult = installWatcher.result();
    if (!installResult.ok) {
        installButtonText = QStringLiteral("重试安装");
        const auto reason = installResult.error.isEmpty() ? QStringLiteral("安装未完成")
                                                          : installResult.error;
        installStatus = reason;
        hint = QStringLiteral("安装失败：%1").arg(reason);
        rebuild();
        return;
    }
    installButtonText = QStringLiteral("重新安装");
    installSummary = QStringLiteral("已安装 %1：%2 个文件，%3 · 来源：首选 %4，实际 %5")
                         .arg(installResult.versionId)
                         .arg(installResult.files)
                         .arg(sizeText(installResult.bytes))
                         .arg(installResult.sourceName)
                         .arg(installResult.sourceSummary.isEmpty()
                                  ? installResult.sourceName
                                  : installResult.sourceSummary);
    if (installResult.java.isValid()) {
        installSummary += QStringLiteral(" · Java %1（%2）")
                              .arg(installResult.java.version,
                                   installResult.javaDownloaded ? QStringLiteral("已下载")
                                                                : QStringLiteral("复用"));
    }
    installStatus = installSummary;
    hint = installSummary;
    if (!installResult.versionDirectory.isEmpty()) {
        gamePath = QDir::toNativeSeparators(installResult.versionDirectory);
        if (!installResult.java.executable.isEmpty())
            javaPath = QDir::toNativeSeparators(installResult.java.executable);
        pendingInstanceAfterInstall = true;
        hint = QStringLiteral("安装完成，正在检查 %1…")
                   .arg(QFileInfo(installResult.versionDirectory).fileName());
    }
    rebuild();
    if (!installResult.versionDirectory.isEmpty()) startCheck();
}

void QuickBridge::updateLists()
{
    QVariantList nextAccounts;
    for (const auto &account : accountStore.accounts()) {
        nextAccounts.append(QVariantMap{{QStringLiteral("name"), account.name},
                                        {QStringLiteral("uuid"), account.uuid}});
    }
    if (nextAccounts != accountList) {
        accountList = nextAccounts;
        emit accountsChanged();
    }
    const auto chosenAccount = accountStore.selected();
    accountIndex = -1;
    for (int index = 0; index < accountList.size(); ++index) {
        if (accountList.at(index).toMap().value(QStringLiteral("uuid")).toString()
            == chosenAccount.uuid) {
            accountIndex = index;
            break;
        }
    }

    QVariantList nextInstances;
    for (const auto &item : instanceStore.instances()) {
        nextInstances.append(QVariantMap{
            {QStringLiteral("id"), item.id},
            {QStringLiteral("name"), item.name},
            {QStringLiteral("version"), item.gameVersion},
            {QStringLiteral("label"), QStringLiteral("%1 · %2").arg(item.name, item.gameVersion)},
        });
    }
    if (nextInstances != instanceList) {
        instanceList = nextInstances;
        emit instancesChanged();
    }
    const auto chosenInstance = instanceStore.selected();
    instanceIndex = -1;
    for (int index = 0; index < instanceList.size(); ++index) {
        if (instanceList.at(index).toMap().value(QStringLiteral("id")).toString()
            == chosenInstance.id) {
            instanceIndex = index;
            break;
        }
    }
}

void QuickBridge::rebuild()
{
    updateLists();

    int selectedVersionIndex = -1;
    for (int index = 0; index < catalog.versions.size(); ++index) {
        if (catalog.versions.at(index).id == selectedVersionId) {
            selectedVersionIndex = index;
            break;
        }
    }

    QString previewMeta;
    QString previewDetails;
    int javaMajor = 0;
    if (previewLoaded) {
        previewMeta = QStringLiteral("预计下载 %1 · 可复用 %2")
                          .arg(sizeText(preview.downloadBytes),
                               sizeText(preview.reusableBytes));
        javaMajor = preview.javaMajor;
        QStringList lines;
        lines << QStringLiteral("下载源：%1").arg(installSetup.source.name());
        lines << QStringLiteral("安装位置：%1")
                     .arg(QDir::toNativeSeparators(installSetup.gameRoot));
        lines << (javaMajor > 0 ? QStringLiteral("Java：要求 %1，优先复用兼容的本机运行时")
                                      .arg(javaMajor)
                                : QStringLiteral("Java：版本描述未声明，安装后按检查结果处理"));
        for (const auto &category : preview.categories) {
            lines << QStringLiteral("%1：%2 项 · %3（可复用 %4 项 / %5）")
                         .arg(category.name)
                         .arg(category.count)
                         .arg(sizeText(category.bytes))
                         .arg(category.reusable)
                         .arg(sizeText(category.reusableBytes));
        }
        for (const auto &note : preview.notes) lines << QStringLiteral("注意：%1").arg(note);
        previewDetails = lines.join(QLatin1Char('\n'));
    } else if (!preview.error.isEmpty()) {
        previewMeta = QStringLiteral("版本描述读取失败");
        previewDetails = preview.error;
    } else if (selectedVersionId.isEmpty()) {
        previewMeta = QStringLiteral("选择左侧版本查看安装内容");
    } else {
        previewMeta = QStringLiteral("正在读取版本描述…");
    }

    QVariantMap next;
    next[QStringLiteral("badge")] = badge;
    next[QStringLiteral("title")] = title;
    next[QStringLiteral("description")] = description;
    next[QStringLiteral("hint")] = hint;
    next[QStringLiteral("checkText")] = checkText;
    next[QStringLiteral("launchEnabled")] = launchEnabled;
    next[QStringLiteral("ready")] = ready;
    next[QStringLiteral("gamePath")] = gamePath;
    next[QStringLiteral("javaPath")] = javaPath;
    next[QStringLiteral("playerName")] = playerName;
    next[QStringLiteral("accountIndex")] = accountIndex;
    next[QStringLiteral("instanceIndex")] = instanceIndex;
    next[QStringLiteral("windowPreference")] = windowPreference;
    next[QStringLiteral("catalogOpen")] = catalogOpen;
    next[QStringLiteral("catalogStatus")] = catalogStatus;
    next[QStringLiteral("selectedVersion")] = selectedVersionId;
    next[QStringLiteral("selectedVersionIndex")] = selectedVersionIndex;
    next[QStringLiteral("previewTitle")] = selectedVersionId;
    next[QStringLiteral("previewMeta")] = previewMeta;
    next[QStringLiteral("previewDetails")] = previewDetails;
    next[QStringLiteral("previewLoaded")] = previewLoaded;
    next[QStringLiteral("installEnabled")] = previewLoaded && !installing && !confirming;
    next[QStringLiteral("installButtonText")] = installButtonText;
    next[QStringLiteral("installStatus")] = installStatus;
    next[QStringLiteral("installing")] = installing;
    next[QStringLiteral("confirming")] = confirming;
    next[QStringLiteral("confirmText")] = confirming ? confirmationText() : QString();
    next[QStringLiteral("windowTitle")] = QStringLiteral("本地游戏 · 启动前检查");

    if (next != cachedState) {
        cachedState = next;
        emit stateChanged();
    }
}

QVariantMap QuickBridge::benchState() const
{
    QVariantMap map;
    map[QStringLiteral("badge")] = badge;
    map[QStringLiteral("title")] = title;
    map[QStringLiteral("hint")] = hint;
    map[QStringLiteral("gamePath")] = gamePath;
    map[QStringLiteral("javaPath")] = javaPath;
    map[QStringLiteral("selectedInstance")] = selectedInstanceId();
    map[QStringLiteral("instanceCount")] = instanceStore.instances().size();
    map[QStringLiteral("selectedAccount")] = accountStore.selected().uuid;
    map[QStringLiteral("accountCount")] = accountStore.accounts().size();
    map[QStringLiteral("windowPreference")] = windowPreference;
    map[QStringLiteral("ready")] = ready;
    map[QStringLiteral("readyVersion")] = report.version;
    map[QStringLiteral("launchEnabled")] = launchEnabled;
    map[QStringLiteral("catalogOpen")] = catalogOpen;
    map[QStringLiteral("catalogCount")] = versionList.size();
    map[QStringLiteral("catalogStatus")] = catalogStatus;
    map[QStringLiteral("selectedVersion")] = selectedVersionId;
    map[QStringLiteral("previewLoaded")] = previewLoaded;
    map[QStringLiteral("installEnabled")] = previewLoaded && !installing && !confirming;
    map[QStringLiteral("installing")] = installing;
    map[QStringLiteral("confirmVisible")] = confirming;
    map[QStringLiteral("installStatus")] = installStatus;
    map[QStringLiteral("playerName")] = playerName;
    return map;
}
