#include "accountscontroller.h"
#include "appcontroller.h"
#include "auth.h"
#include "catalog.h"
#include "componentmanager.h"
#include "credentials.h"
#include "diagnostics.h"
#include "download.h"
#include "downloadcontroller.h"
#include "downloadsupport.h"
#include "importcontroller.h"
#include "packcontroller.h"
#include "instancefiles.h"
#include "install.h"
#include "instancescontroller.h"
#include "gamedirectorycontroller.h"
#include "i18n.h"
#include "modscontroller.h"
#include "onboarding.h"
#include "settingscontroller.h"
#include "theme.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QGuiApplication>
#include <QIcon>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QImage>
#include <QLibraryInfo>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QWindow>
#include <QtConcurrentRun>
#include <cstdio>
#include <cstdlib>
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#include <functional>
#include <memory>
#include <utility>

// 版本清单/描述取数的取消入口（src/catalogfetch.cpp）：确认退出时中止在途网络请求。
void cancelActiveCatalogFetch();

// 启动耗时测量（--measure-startup）使用 QML 首帧口径（QQuickWindow::frameSwapped），见 main() 内说明；
// 旧 Home 的 --measure-restore（StartupMeasure）随 Widgets 界面层一并删除。

// 首次运行引导的微软登录入口：复用 auth.cpp 的官方登录链，成功后把刷新令牌
// 交给 CredentialStore；失败提示只进 statusText，绝不显示令牌或授权码。
// 本函数在 QtConcurrent 工作线程运行，所有对 GUI 对象 OnboardingController 的
// 写入都经 Qt::QueuedConnection 排队，并在目标线程用 QPointer 再次确认存活。
static void postToOnboarding(const QPointer<OnboardingController> &controller,
                             std::function<void(OnboardingController *)> action)
{
    if (!controller) return;
    QMetaObject::invokeMethod(controller.data(), [controller, action] {
        if (controller) action(controller);
    }, Qt::QueuedConnection);
}

// 引导登录对象由主线程共享持有，便于「取消登录」调用 cancel()。
static std::shared_ptr<MicrosoftAuth> g_onboardingAuth = std::make_shared<MicrosoftAuth>();

// 仅验证用：设置该环境变量时不真正打开系统浏览器，以便在无人值守环境验证登录等待中退出。
static AuthBrowser onboardingBrowser()
{
    if (qEnvironmentVariableIsSet("LAUNCHER_VERIFY_AUTH_NO_BROWSER"))
        return [](const QUrl &) { return true; };
    return authSystemBrowser();
}

static void runOnboardingSignIn(QPointer<OnboardingController> controller,
                                QPointer<AppController> appController, const QString &taskId,
                                std::shared_ptr<MicrosoftAuth> auth, MicrosoftAuthMode mode)
{
    // 任务结束时注销取消注册表项：排队回主线程，保证在 finish 的状态更新之后处理。
    const auto unregister = [appController, taskId] {
        if (!appController) return;
        QMetaObject::invokeMethod(appController.data(), [appController, taskId] {
            if (appController) appController->removeCancelable(taskId);
        }, Qt::QueuedConnection);
    };
    const auto unregisterOnExit = qScopeGuard(unregister);
    Q_UNUSED(unregisterOnExit);
    // 状态文案以 i18n::Message 交给控制器保存：引导成功/失败提示在语言切换后按稳定键重译；
    // auth 核心给出的原因只按原文直通（不改 auth 核心）。取消原因仍由控制器在 GUI 线程优先取用。
    const auto finish = [&](const i18n::Message &status, bool loggedIn = false, bool cancelled = false) {
        postToOnboarding(controller, [status, loggedIn, cancelled](OnboardingController *c) {
            c->finishSignIn(status, loggedIn, cancelled);
        });
    };
    auth->setConfig(MicrosoftAppConfig::fromEnvironment());
    auth->setHttp(authHttpFetch());
    auth->setBrowser(onboardingBrowser());
    auth->setCallbackFactory(authLoopbackCallback());
    auth->setStatusHandler([controller](const QString &status) {
        postToOnboarding(controller, [status](OnboardingController *c) {
            // auth 核心在事件发生时已按当时语言生成阶段提示；不改 auth 核心，按原文直通。
            c->setStatus(status);
        });
    });
    auth->setDeviceCodeHandler(
        [controller](const QString &userCode, const QUrl &verificationUri, int expiresInSeconds) {
            const QString uri = verificationUri.toString();
            postToOnboarding(controller, [userCode, uri, expiresInSeconds](OnboardingController *c) {
                c->setDeviceCode(userCode, uri, expiresInSeconds);
                // 提示是启动器自有文案，保存稳定键 + 原始参数（URL/验证码/秒数直通），切换语言后重译。
                c->setStatusMessage(i18n::message("launch.main.onboarding.device_code_instruction",
                                                  QVariantList{uri, userCode, expiresInSeconds}));
            });
        });
    const auto result = auth->signIn(mode);
    if (!result.ok()) {
        const bool cancelled = auth->cancelled();
        // 取消提示是启动器自有文案（稳定键，切换语言后重译）；其余失败原因是 auth 核心
        // 已脱敏的诊断文本，按原文直通。
        const i18n::Message reason = cancelled
            ? i18n::message("launch.main.onboarding.cancelled")
            : i18n::Message::raw(result.reason);
        diagnostics::append(QStringLiteral("auth"),
                            i18n::text("launch.main.onboarding.sign_in_incomplete").arg(int(result.failure)));
        finish(reason, false, cancelled);
        return;
    }
    const StoredMicrosoftAccount stored = StoredMicrosoftAccount::fromIdentity(result.identity);
    CredentialStore store;
    QString error;
    if (store.upsertAccount(stored, &error)) {
        if (!saveCredentialSelection(stored.key)) {
            diagnostics::append(QStringLiteral("auth"),
                                i18n::text("launch.main.onboarding.credentials_saved_selection_failed"));
            finish(i18n::message("launch.main.onboarding.credentials_saved_selection_failed_detail",
                                 QVariantList{stored.name}),
                   true);
            return;
        }
        // 账号名与凭据保护级别是原始值直通；模板按当前语言在读取时渲染。
        const i18n::Message statusText =
            i18n::message("launch.main.onboarding.signed_in_with_protection",
                          QVariantList{stored.name, store.protectionLevel()});
        diagnostics::append(QStringLiteral("auth"), i18n::text("launch.main.onboarding.credentials_saved"));
        finish(statusText, true);
        postToOnboarding(controller, &OnboardingController::microsoftAccountSaved);
    } else {
        const i18n::Message statusText =
            i18n::message("launch.main.onboarding.credentials_save_failed", QVariantList{error});
        diagnostics::append(QStringLiteral("auth"), i18n::text("launch.main.onboarding.credentials_save_failed_detail"));
        finish(statusText);
    }
}

int main(int argc, char **argv)
{
    QElapsedTimer timer;
    timer.start();
    // ---- 控件风格：KDE 会话下优先使用 org.kde.desktop（qqc2-desktop-style）----
    // 与 KDE 原生应用控件外观一致；同时避开 Qt 6.12 在 KDE 下默认启用的 org.kde.breeze 风格在空闲时
    // 持续动画/重绘的问题（实测空闲 CPU 从 >100% 降到 0%）。玩家显式设置 QT_QUICK_CONTROLS_STYLE 时尊重之；
    // 未安装 org.kde.desktop 时保持 Qt 默认，不阻断启动。
    if (qEnvironmentVariableIsEmpty("QT_QUICK_CONTROLS_STYLE")) {
        const QString desktopStyle = QLibraryInfo::path(QLibraryInfo::QmlImportsPath)
            + QString("/org/kde/desktop");
        if (QDir(desktopStyle).exists())
            qputenv("QT_QUICK_CONTROLS_STYLE", "org.kde.desktop");
    }
    QGuiApplication app(argc, argv);
    // 在读取任何设置前设置应用名，继续使用已有的账号、实例与引导配置目录。
    app.setApplicationName("Local Launcher");
    // 应用名确定后再初始化国际化：定位 AppDataLocation/lang，并在显示任何文案前载入已选语言。
    i18n::initialize();
    app.setApplicationDisplayName("laoqijun-minecraft-launcher");
    // XDG 应用 ID、KDE 配色/图标/字体：尊重玩家显式设置的 QT_QPA_PLATFORMTHEME。
    kde_theme::applyDesktopIntegration(&app);
    const auto initialSetup = loadOnboardingSettings();
    // 首次运行引导中显式选择的深色/浅色覆盖桌面默认；system 保持 KDE 主题。
    kde_theme::applyAppearanceOverride(initialSetup.appearance);
    app.setWindowIcon(QIcon(":/org.laoqijun2.local-launcher.svg"));

    const bool measureStartup = app.arguments().contains("--measure-startup");
    // 验证入口：--quit-after <ms>（或 --quit-after=<ms>）到点后 requestClose() 并自动 confirmClose()，
    // 用来测量真实进程的退出耗时与残留；ms=0 立即触发。
    int quitAfterMs = -1;
    for (int index = 1; index < app.arguments().size(); ++index) {
        const QString argument = app.arguments().at(index);
        QString value;
        if (argument == "--quit-after" && index + 1 < app.arguments().size())
            value = app.arguments().at(++index);
        else if (argument.startsWith("--quit-after="))
            value = argument.mid(QString("--quit-after=").size());
        if (!value.isEmpty()) {
            bool ok = false;
            const int milliseconds = value.toInt(&ok);
            if (ok && milliseconds >= 0) quitAfterMs = milliseconds;
        }
    }

    // 仅验证用：--start-page <page> 启动后切到指定导航页（home/download/instances/mods/accounts/settings）；
    // --verify-download <ms> 到点打印下载页真实清单/预览/安装清单状态并走确认退出（真实会话冒烟取证）。
    QString startPage;
    int verifyDownloadMs = -1;
    QString verifyVersion;
    int verifyInstallCancelMs = -1;
    // 仅验证用：--screenshot <路径> 在启动约 3.5 s 后抓取主窗口画面到 PNG 并走确认退出（视觉验收取证）。
    QString screenshotPath;
    {
        const auto args = app.arguments();
        for (int i = 1; i + 1 < args.size(); ++i) {
            if (args.at(i) == "--start-page")
                startPage = args.at(i + 1).trimmed();
            else if (args.at(i) == "--verify-download")
                verifyDownloadMs = args.at(i + 1).toInt();
            else if (args.at(i) == "--screenshot")
                screenshotPath = args.at(i + 1).trimmed();
        }
        for (const auto &a : args) {
            if (a.startsWith("--start-page="))
                startPage = a.mid(QStringLiteral("--start-page=").size()).trimmed();
            else if (a.startsWith("--verify-download="))
                verifyDownloadMs = a.mid(QStringLiteral("--verify-download=").size()).toInt();
            else if (a.startsWith("--screenshot="))
                screenshotPath = a.mid(QString("--screenshot=").size()).trimmed();
        }
        if (verifyDownloadMs < 0)
            verifyDownloadMs = -1;
    }
    {
        const auto args = app.arguments();
        for (int i = 1; i + 1 < args.size(); ++i) {
            if (args.at(i) == "--verify-download-version")
                verifyVersion = args.at(i + 1).trimmed();
            else if (args.at(i) == "--verify-install")
                verifyInstallCancelMs = args.at(i + 1).toInt();
        }
        for (const auto &a : args) {
            if (a.startsWith("--verify-download-version="))
                verifyVersion = a.mid(QString("--verify-download-version=").size()).trimmed();
            else if (a.startsWith("--verify-install="))
                verifyInstallCancelMs = a.mid(QString("--verify-install=").size()).toInt();
        }
    }

    // ---- 低占用模式（软件渲染，重启生效）----
    // 首个窗口创建前决定渲染后端。已保存的选择和 Qt 显式后端参数均保留。
    if (loadLowFootprintRender() && qEnvironmentVariableIsEmpty("QT_QUICK_BACKEND")
        && qEnvironmentVariableIsEmpty("QSG_RHI_BACKEND")) {
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
        std::printf("render: low-footprint software rendering enabled\n");
        std::fflush(stdout);
    }

    // 控制器与引导常驻整个进程：首页、下载页与引导共享同一套状态。
    OnboardingController onboardingController;
    // 关闭确认、任务取消注册表、窗口动作与 detach 协调；QML 主窗口加载成功后注入。
    AppController appController;
    // 引导登录 worker 使用受管线程池（单线程）：退出时 cancel() 后 clear() + 有界等待，
    // 不把最长约 900 秒的阻塞登录留在全局 QThreadPool 上。
    QThreadPool onboardingPool;
    onboardingPool.setMaxThreadCount(1);
    std::unique_ptr<QQmlApplicationEngine> qmlEngine;
    QPointer<QObject> qmlRoot;

    // 把首次运行引导里的下载源与代理选择写入持久化设置（已有显式选择时不被覆盖）。
    if (initialSetup.completed) {
        SourcePreferenceStore sourceSettings;
        if (!sourceSettings.hasSavedChoice()) {
            const auto mode = static_cast<DownloadSourceMode>(
                qBound(0, initialSetup.downloadSourceMode, 2));
            sourceSettings.save(mode);
        }
        if (!QFileInfo::exists(launcherProxyConfigPath())) {
            LauncherProxyConfig proxy;
            proxy.mode = static_cast<LauncherProxyMode>(qBound(0, initialSetup.proxyMode, 3));
            saveLauncherProxyConfig(proxy);
        }
    }

    // ---- 下载源策略：首帧不等待网络 ----
    // 玩家显式保存的选择（source.json）决定自动 / 仅官方源 / 仅 BMCLAPI；锁定模式不探测、不换源。
    // 自动模式：先用本地测速缓存（未过期且可用）作为首选；没有可用缓存时先用环境变量/默认官方源，
    // 待窗口显示后再在后台线程测速（官方源 vs BMCLAPI）并写入 mirror-probe.json，完成后更新首选来源、
    // 下载页状态与 DownloadController 的来源策略；首帧路径不发起任何网络请求。
    const auto envPreferred = downloadSourceFromEnvironment();
    SourcePreferenceStore sourceStore;
    sourceStore.load();
    DownloadSourcePolicy policy = sourceStore.hasSavedChoice()
        ? sourceStore.policy(envPreferred)
        : DownloadSourcePolicy::automatic(envPreferred);
    bool probePending = false;
    if (policy.mode == DownloadSourceMode::Auto) {
        const auto cached = loadMirrorProbeCache();
        if (cached.isEmpty()) {
            // 没有未过期缓存（或全部失败且短缓存已过期）：稍后后台测速。
            probePending = true;
        } else {
            // 沿用既有语义：优先取缓存中最快的可用来源；全部失败时回落 env/默认来源，不立即重探。
            for (const auto &result : cached) {
                if (result.ok) {
                    policy.preferred = result.source;
                    break;
                }
            }
        }
    }
    // 测量入口不启动后台探测（--measure-startup 在首帧后立即退出，避免探测线程拖长退出）。
    const bool runProbe = probePending && !measureStartup;
    const auto sourceStatusText = [](const DownloadSourcePolicy &current, bool probing) -> QString {
        if (current.mode == DownloadSourceMode::Auto) {
            return probing ? i18n::text("launch.main.source_status.auto_probing")
                           : i18n::text("launch.main.source_status.auto_preferred").arg(downloadSourceName(current.preferred));
        }
        return current.name(); // 仅官方源 / 仅 BMCLAPI
    };
    // 后台探测期间的语言切换必须保留“正在测速…”状态，不能误报为已有首选来源。
    bool probeRunning = runProbe;
    appController.setSourceStatusText(sourceStatusText(policy, probeRunning));

    // 下载页控制器：使用真实的取数与目录；QML 以上下文属性 downloads 绑定。
    const auto makeCatalogSetup = [&policy] {
        return CatalogSetup{httpFetch(), CatalogCache::defaults(), {}, policy};
    };
    GameDirectoryController gameDirectory;
    const auto makeInstallSetup = [&policy, &gameDirectory] {
        return InstallSetup{httpFetch(), httpDownloadFetch(), policy,
                            gameDirectory.path(), defaultJavaRoot(),
                            QStandardPaths::findExecutable(QString("java"))};
    };
    DownloadController downloadsController(makeCatalogSetup(), makeInstallSetup());

    // ---- 批 2/3 控制器：设置、账号、实例与启动、导入、模组 ----
    // 声明顺序：AppController 必须早于 AccountsController/ModsController（它们持有其裸指针），
    // 保证析构时先注销任务再销毁 AppController。
    SettingsController settingsController;
    settingsController.setAppController(&appController);
    settingsController.setPreferredSource(policy.preferred);

    AccountsController accountsController(
        {MicrosoftAppConfig::fromEnvironment(), authHttpFetch(), authSystemBrowser(),
         authLoopbackCallback(), true},
        &appController);

    InstancesController instancesController;
    // 身份提供者：账号页/引导更新的当前身份；身份变化会让启动可用性与首页身份摘要刷新。
    instancesController.setIdentityProvider([&accountsController] {
        return accountsController.currentIdentity();
    });
    QObject::connect(&accountsController, &AccountsController::currentIdentityChanged,
                     &instancesController, &InstancesController::refreshIdentity);
    // 窗口策略意图与任务取消登记：统一走 AppController。
    instancesController.setWindowIntentHandler([&appController](WindowIntent intent) {
        appController.handleWindowIntent(intent);
    });
    instancesController.setCancelableRegistry(
        [&appController](const QString &kind, const QString &label, std::function<void()> cancel) {
            return appController.registerCancelable(kind, label, std::move(cancel));
        },
        [&appController](const QString &id) { appController.removeCancelable(id); });
    instancesController.setCancelableMessageRegistry(
        [&appController](const QString &kind, const i18n::Message &label, std::function<void()> cancel) {
            return appController.registerCancelableMessage(kind, label, std::move(cancel));
        });
    instancesController.setCatalogSetup(makeCatalogSetup());

    ImportController importController;
    importController.setImportSetup({httpFetch(), httpDownloadFetch(), policy.preferred});
    importController.setJavaExecutableProvider([&instancesController] {
        return instancesController.effectiveJavaExecutable();
    });
    importController.setOnImported([&instancesController](const QString &id) {
        instancesController.onInstanceImported(id);
    });

    ModsController modsController(
        {httpFetch(), httpDownloadFetch(),
         QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
             + QString("/cache/moddeps"),
         policy},
        &appController);

    // 新建窗口独占版本选择，不会改变主下载页的预览或复用已有实例。
    DownloadController creator(makeCatalogSetup(), makeInstallSetup());
    // 版本组件安装器：独立于新建窗口与主下载页的下载控制器，只由 ComponentManager 驱动；
    // 版本安装面板未打开时既不加载版本清单，也不发起任何网络请求。
    DownloadController versionInstaller(makeCatalogSetup(), makeInstallSetup());
    // 实例组件管理（进程内单个）：使用默认应用数据目录下的同一份实例索引；QML 上下文 versionManager。
    ComponentManager versionManager;
    InstanceFiles instanceFiles;
    PackController packsController;
    packs::Setup packSetup;
    const auto updatePackSetup = [&] {
        packSetup.catalog = makeCatalogSetup();
        packSetup.install = makeInstallSetup();
        if (!settingsController.javaPath().isEmpty())
            packSetup.install.systemJava = settingsController.javaPath();
        packSetup.allowJavaDownload = settingsController.autoDownloadJava();
        packsController.setSetup(packSetup);
        creator.setCatalogSetup(packSetup.catalog);
        creator.setInstallSetup(packSetup.install);
        versionInstaller.setCatalogSetup(packSetup.catalog);
        versionInstaller.setInstallSetup(packSetup.install);
    };
    QObject::connect(&settingsController, &SettingsController::javaPathChanged, &creator, updatePackSetup);
    QObject::connect(&settingsController, &SettingsController::javaPathChanged, &versionInstaller, updatePackSetup);
    packsController.setCreator([&creator] { return creator.install(); }, [&creator] { creator.cancel(); },
                               [&creator] { return creator.installError(); });
    packsController.setGuard([&]() -> QString {
        if (appController.quitting() || downloadsController.installing() || importController.importing()
            || modsController.busy() || instancesController.gameRunning() || versionManager.busy())
            return i18n::text("launch.main.guard.wait_instance_creation");
        return gameDirectory.installationError();
    });
    creator.setDirectoryCheck([&]() -> QString {
        if (downloadsController.installing()) return i18n::text("launch.main.guard.wait_download_install");
        if (versionManager.busy()) return i18n::text("launch.main.guard.wait_version_components");
        return gameDirectory.installationError();
    });
    downloadsController.setDirectoryCheck([&]() -> QString {
        if (packsController.busy()) return i18n::text("launch.main.guard.wait_instance_tasks");
        if (versionManager.busy()) return i18n::text("launch.main.guard.wait_version_components");
        return gameDirectory.installationError();
    });

    // ---- 实例组件管理接线（versionManager / versionInstaller）----
    // 版本组件安装器与主下载页、新建窗口、导入/打包任务互斥；同一个游戏目录同时只允许一个安装写入者。
    versionInstaller.setDirectoryCheck([&]() -> QString {
        if (appController.quitting()) return i18n::text("launch.main.guard.launcher_quitting");
        if (downloadsController.installing()) return i18n::text("launch.main.guard.wait_download_install");
        if (packsController.busy()) return i18n::text("launch.main.guard.wait_instance_tasks");
        if (creator.installing()) return i18n::text("launch.main.guard.wait_creator_install");
        if (importController.importing()) return i18n::text("launch.main.guard.wait_import");
        return gameDirectory.installationError();
    });
    versionManager.setInstaller(&versionInstaller);
    // 跨窗口任务守卫：
    //  - 正在启动准备或运行中的实例始终拒绝修改（先于 busy 自放行，组件任务的后续步骤也不例外）。
    //  - versionManager 自己的安装/修复进行中会对同一实例再次调用守卫（应用安装结果、修复准备），
    //    因此仅当目标实例 id 非空且命中 activeId 时放行；其他实例在组件任务进行中拒绝修改。
    //  - 其它会写入游戏目录的安装/导入/新建任务以及目录迁移期间拒绝修改。
    versionManager.setGuard([&](const QString &id) -> QString {
        if (appController.quitting())
            return i18n::text("launch.main.guard.launcher_quitting_components");
        if (id.size() > 0 && instancesController.runningInstanceId() == id)
            return i18n::text("launch.main.guard.instance_busy_components");
        if (versionManager.busy()) {
            if (id.size() > 0 && versionManager.activeId() == id) return QString();
            return i18n::text("launch.main.guard.other_instance_components_busy");
        }
        if (downloadsController.installing() || packsController.busy() || creator.installing()
            || importController.importing())
            return i18n::text("launch.main.guard.wait_install_or_import_for_components");
        if (gameDirectory.installationError().size() > 0)
            return gameDirectory.installationError();
        return QString();
    });
    // 组件安装/修复占用该实例时，阻止该实例被启动或删除（不牵连同目录下的其他实例）。
    instancesController.setComponentBusyCheck([&versionManager](const QString &id) {
        return versionManager.busy()
            && (versionManager.activeId().isEmpty() || versionManager.activeId() == id);
    });
    // 终态（成功变更、回滚、安装失败/取消后）只原位刷新该实例：不改变当前选中实例，
    // 也不复用 onVersionInstalled（那会改选择或新建实例）；模组页同步受管 OptiFine 模组变化。
    QObject::connect(&versionManager, &ComponentManager::changed, &instancesController,
                     &InstancesController::componentsChanged);
    QObject::connect(&versionManager, &ComponentManager::changed, &modsController, [&modsController] {
        modsController.refresh();
    });
    // 在途组件安装登记为可取消任务：关闭确认/退出时取消安装器（断点与已完成内容保留），完成后自动注销。
    QString versionTask;
    QObject::connect(&versionManager, &ComponentManager::busyChanged, &appController, [&] {
        if (versionManager.busy()) {
            const QString label = versionManager.status().isEmpty()
                ? i18n::text("launch.main.task.version_components_install") : versionManager.status();
            versionTask = appController.registerCancelable(QStringLiteral("install"), label,
                                                           [&versionManager] { versionManager.cancel(); });
        } else {
            appController.removeCancelable(versionTask);
            versionTask.clear();
        }
    });
    // 组件任务开始/结束会改变实例能否启动（canLaunch 取决于组件占用检查）：通知实例页重新计算启动可用性。
    QObject::connect(&versionManager, &ComponentManager::busyChanged, &instancesController,
                     [&instancesController] { emit instancesController.launchAvailabilityChanged(); });
    QObject::connect(&creator, &DownloadController::installFinished, &packsController, [&](bool ok) {
        packsController.finishCreation(creator.lastInstallResult(), ok ? QString() : creator.installError());
    });
    const auto selectNew = [&](const QString &id) {
        instancesController.onInstanceImported(id);
        modsController.refresh();
    };
    QObject::connect(&packsController, &PackController::created, &instancesController, selectNew);
    QObject::connect(&packsController, &PackController::imported, &instancesController, selectNew);
    QString packTask;
    QObject::connect(&packsController, &PackController::busyChanged, &appController, [&] {
        if (packsController.busy()) {
            packTask = appController.registerCancelable("install", packsController.status(),
                                                       [&packsController] { packsController.cancel(); });
        } else {
            appController.removeCancelable(packTask);
            packTask.clear();
        }
    });

    // 游戏目录与检查路径分离。切换时不允许有仍会写入旧位置的任务。
    gameDirectory.setBusyCheck([&] {
        return appController.quitting() || versionManager.busy() || appController.hasActiveTasks()
            || !instancesController.canCheck() || instancesController.versionsRefreshing()
            || importController.importing() || modsController.busy()
            || downloadsController.installing() || downloadsController.catalogLoading()
            || downloadsController.previewLoading() || downloadsController.loadersLoading()
            || downloadsController.optiFineLoading() || packsController.busy() || creator.installing()
            || creator.catalogLoading() || creator.previewLoading() || creator.loadersLoading()
            || creator.optiFineLoading() || versionInstaller.installing()
            || versionInstaller.catalogLoading() || versionInstaller.previewLoading()
            || versionInstaller.loadersLoading() || versionInstaller.optiFineLoading();
    });
    QObject::connect(&gameDirectory, &GameDirectoryController::directoryChanged,
                     &appController, [&] {
        downloadsController.setInstallSetup(makeInstallSetup());
        updatePackSetup();
        importController.reset();
        instancesController.reloadGameDirectory();
        modsController.refresh();
    });
    QObject::connect(&downloadsController, &DownloadController::installSucceeded,
                     &appController, [&] {
        const auto &result = downloadsController.lastInstallResult();
        instancesController.onVersionInstalled(result.versionDirectory, result.java.executable);
        modsController.refresh();
    });

    // 关闭/退出与窗口动作接线：窗口策略意图、游戏 detach 与在途任务全部接入 AppController；
    // QML 主窗口在加载成功后通过 setMainWindow 注入，窗口动作只作用于它。
    // 退出确认后游戏继续运行：QML 实例页启动的游戏交给系统继续，不随启动器退出而结束。
    appController.setDetachHandler([&instancesController] {
        instancesController.detachGame();
    });
    appController.setGameRunningProvider([&instancesController] {
        return instancesController.gameRunning();
    });
    appController.setGlobalCancelHandler([] { cancelActiveCatalogFetch(); });
    appController.setForceExitHandler([&timer] {
        // 兜底：确认后仍有无法取消的任务（例如旧安装任务停留在全局线程池）→ flush 后强制退出，
        // 绕开 QThreadPool 析构的无限等待。此时游戏已 detach，下载断点由任务自身写入。
        std::printf("quit: force exit after bounded wait at %.2f ms\n", timer.nsecsElapsed() / 1e6);
        std::fflush(nullptr);
        std::_Exit(0);
    });

    // ---- 后台源探测（首帧后）----
    // 只在自动模式且没有可用缓存、且不是测量入口时运行；固定使用独立线程池（1 线程），退出时
    // 取消排队任务并有界等待，避免拖住 QThreadPool 析构。探测结果写 mirror-probe.json。
    QThreadPool probePool;
    probePool.setMaxThreadCount(1);
    QFutureWatcher<QVector<MirrorProbeResult>> probeWatcher;
    if (runProbe) {
        QObject::connect(&probeWatcher, &QFutureWatcher<QVector<MirrorProbeResult>>::finished,
                         &appController, [&] {
            if (appController.quitting()) return;
            const auto results = probeWatcher.result();
            DownloadSource selected = policy.preferred;
            for (const auto &result : results) {
                if (result.ok) {
                    selected = result.source;
                    break;
                }
            }
            // 自动模式才允许换源；探测期间若玩家已改为锁定来源（后续设置页）也不覆盖：这里只在仍是自动
            // 且仍无保存锁定时更新。
            if (policy.mode == DownloadSourceMode::Auto) policy.preferred = selected;
            probeRunning = false;
            appController.setSourceStatusText(sourceStatusText(policy, probeRunning));
            // 让设置页/来源策略同步记住后台测速结果（触发 sourcePolicyChanged → 各控制器重下发）。
            settingsController.setPreferredSource(policy.preferred);
            // 重新下发策略：下载页预览/安装立即使用新的首选来源。
            downloadsController.setCatalogSetup(makeCatalogSetup());
            downloadsController.setInstallSetup(makeInstallSetup());
            updatePackSetup();
            std::printf("source probe: preferred %s at %.2f ms\n",
                        qPrintable(downloadSourceName(policy.preferred)), timer.nsecsElapsed() / 1e6);
            std::fflush(stdout);
        });
        probeWatcher.setFuture(QtConcurrent::run(&probePool, [] {
            const auto results = probeMirrorSources();
            // 全部失败也写缓存：loadMirrorProbeCache 对全失败只缓存 60 秒，之后允许重探。
            saveMirrorProbeCache(results);
            return results;
        }));
    }

    // ---- 设置联动与引导/账号接线（批 2/3 控制器）----
    // 下载档位/限速：从默认 DownloadOptions 构造后应用档位，再下发给下载控制器。
    const auto applyDownloadTuning = [&](const DownloadTuning &tuning) {
        DownloadOptions options;
        options.profile = tuning.profile;
        options.rateLimitKBps = tuning.rateLimitKBps;
        applyDownloadProfile(tuning.profile, &options);
        downloadsController.setDownloadOptions(options);
        creator.setDownloadOptions(options);
        versionInstaller.setDownloadOptions(options);
        packSetup.options = options;
        updatePackSetup();
    };
    applyDownloadTuning(settingsController.downloadTuning());
    QObject::connect(&settingsController, &SettingsController::downloadTuningChanged,
                     &appController, applyDownloadTuning);
    // 下载源切换（设置页/引导）后：更新共享策略，并同步下载页、模组页与实例版本提示。
    QObject::connect(&settingsController, &SettingsController::sourcePolicyChanged,
                     &appController, [&](const DownloadSourcePolicy &updated) {
        policy = updated;
        downloadsController.setCatalogSetup(makeCatalogSetup());
        downloadsController.setInstallSetup(makeInstallSetup());
        updatePackSetup();
        modsController.setSourcePolicy(updated);
        instancesController.setCatalogSetup(makeCatalogSetup());
        appController.setSourceStatusText(sourceStatusText(policy, probeRunning));
    });
    // 窗口行为（保持原样/隐藏后恢复/完全退出）：立即同步到 QML 实例启动使用的窗口策略。
    QObject::connect(&settingsController, &SettingsController::windowPreferenceChanged,
                     &instancesController, &InstancesController::reloadWindowPreference);
    // 首次运行引导保存账号/完成后：账号页、设置页与实例页拾取最新持久化状态。
    QObject::connect(&onboardingController, &OnboardingController::microsoftAccountSaved,
                     &accountsController, &AccountsController::refresh);
    QObject::connect(&onboardingController, &OnboardingController::finished, &appController, [&] {
        accountsController.refresh();
        settingsController.refresh();
        instancesController.refresh();
    });

    qmlEngine = std::make_unique<QQmlApplicationEngine>();
    qmlEngine->rootContext()->setContextProperty("needsOnboarding",
                                                 shouldShowOnboarding(initialSetup));
    qmlEngine->rootContext()->setContextProperty("launcher", &onboardingController);
    qmlEngine->rootContext()->setContextProperty("kdeColorScheme",
                                                 kde_theme::colorSchemeName());
    qmlEngine->rootContext()->setContextProperty("app", &appController);
    qmlEngine->rootContext()->setContextProperty("downloads", &downloadsController);
    qmlEngine->rootContext()->setContextProperty("creator", &creator);
    // 版本组件管理：全局唯一 ComponentManager 与独立安装器（InstanceVersionPane 打开安装面板时按需使用）。
    qmlEngine->rootContext()->setContextProperty("versionManager", &versionManager);
    qmlEngine->rootContext()->setContextProperty("versionInstaller", &versionInstaller);
    qmlEngine->rootContext()->setContextProperty("packs", &packsController);
    qmlEngine->rootContext()->setContextProperty("instanceFiles", &instanceFiles);
    qmlEngine->rootContext()->setContextProperty("gameDirectory", &gameDirectory);
    // 批 2/3 控制器：实例与启动、导入、账号、设置、模组（Main.qml 与各页面用 typeof 守卫）。
    qmlEngine->rootContext()->setContextProperty("instances", &instancesController);
    qmlEngine->rootContext()->setContextProperty("importer", &importController);
    qmlEngine->rootContext()->setContextProperty("accounts", &accountsController);
    qmlEngine->rootContext()->setContextProperty("settings", &settingsController);
    qmlEngine->rootContext()->setContextProperty("mods", &modsController);
    // 国际化上下文：QML 用 i18n.text(key[, args])、i18n.language / i18n.languageName(code) 绑定；
    // 语言切换立即生效：retranslate() 刷新所有已打开页面/实例窗口的 qsTrId 绑定，languageChanged()
    // 刷新依赖 i18n.language 的绑定与 settings 状态；C++ 状态文案按稳定键在读取时重取。
    I18n *i18nContext = I18n::instance();
    qmlEngine->rootContext()->setContextProperty("i18n", i18nContext);
    QObject::connect(i18nContext, &I18n::languageChanged, qmlEngine.get(), [engine = qmlEngine.get()] {
        if (engine) engine->retranslate();
    });
    // settingsController 在构造时已连接 I18n::languageChanged -> onLanguageChanged，
    // 由它刷新 language 属性与各译文字段，避免重复连接造成同一信号发两次。
    QObject::connect(i18nContext, &I18n::languageChanged, &appController, [&] {
        appController.setSourceStatusText(sourceStatusText(policy, probeRunning));
    });
    const auto startOnboardingSignIn = [&](MicrosoftAuthMode mode) {
        g_onboardingAuth->resetCancellation();
        // 登记可取消任务：关闭确认/退出时取消 MicrosoftAuth，等待由 AppController 有界兜底。
        // 任务标签保存稳定键消息，已打开的关闭确认等随语言切换重译。
        const QString taskId = appController.registerCancelableMessage(
            QString("auth"), i18n::message("launch.main.task.onboarding_sign_in"),
            [&] { g_onboardingAuth->cancel(); });
        QtConcurrent::run(&onboardingPool, runOnboardingSignIn,
                          QPointer<OnboardingController>(&onboardingController),
                          QPointer<AppController>(&appController), taskId,
                          g_onboardingAuth, mode);
    };
    QObject::connect(&onboardingController, &OnboardingController::requestMicrosoftSignIn,
                     &onboardingController,
                     [startOnboardingSignIn] { startOnboardingSignIn(MicrosoftAuthMode::Auto); });
    QObject::connect(&onboardingController, &OnboardingController::requestDeviceCodeSignIn,
                     &onboardingController,
                     [startOnboardingSignIn] { startOnboardingSignIn(MicrosoftAuthMode::DeviceCode); });
    QObject::connect(&onboardingController, &OnboardingController::cancelMicrosoftSignIn,
                     &onboardingController, [&] {
        // 取消立即生效：登录 worker 在环回回调/设备码轮询/取数中止后自行收尾并排队更新状态，
        // 界面线程不再阻塞等待（不再用 5 秒 processEvents 等待，取消时界面不冻结）。
        g_onboardingAuth->cancel();
    });
    qmlEngine->load(QUrl("qrc:/Main.qml"));
    if (qmlEngine->rootObjects().isEmpty()) {
        // 失败兜底：QML 外壳本身加载失败时无法显示任何界面，在 stderr 给出原因并非零退出。
        // 页面级加载失败由 Main.qml 的占位错误页处理（重试 / 返回首页）。
        qCritical("%s", qUtf8Printable(i18n::text("launch.main.qml_shell_load_failed")));
        return 2;
    }
    qmlRoot = qmlEngine->rootObjects().first();
    auto *qmlWindow = qobject_cast<QQuickWindow *>(qmlRoot.data());
    if (!qmlWindow) {
        qCritical("%s", qUtf8Printable(i18n::text("launch.main.qml_root_not_window")));
        return 2;
    }
    appController.setMainWindow(qmlWindow);
    // 不在每一帧回收。窗口隐藏后放掉场景图，页面切换/首次启动后等 UI 安静下来再回收一次。
    qmlWindow->setPersistentGraphics(false);
    qmlWindow->setPersistentSceneGraph(false);
    QTimer reclaim;
    reclaim.setSingleShot(true);
    reclaim.setInterval(1500);
    QObject::connect(&reclaim, &QTimer::timeout, qmlWindow, [&qmlEngine, qmlWindow] {
        if (!qmlEngine) return;
        if (!qmlWindow->isVisible()) qmlWindow->releaseResources();
        qmlEngine->collectGarbage();
        qmlEngine->trimComponentCache();
#if defined(__GLIBC__)
        // glibc 的多线程分配区可能继续驻留已归还的下载缓冲区。
        malloc_trim(0);
#endif
    });
    QObject::connect(qmlWindow, &QWindow::visibleChanged, &reclaim, [&reclaim](bool visible) {
        if (!visible) reclaim.start();
    });
    // 导航栏和程序请求都修改 Main.qml 的 currentNav。
    QObject::connect(qmlWindow, SIGNAL(currentNavChanged()), &reclaim, SLOT(start()));
    QObject::connect(&downloadsController, &DownloadController::installFinished, &reclaim,
                     [&reclaim] { reclaim.start(); });
    if (!measureStartup) reclaim.start();
    // 仅验证用：启动后切到指定导航页（真实会话冒烟；正常启动保持首页）。
    if (!startPage.isEmpty())
        QMetaObject::invokeMethod(qmlRoot, "navigate", Q_ARG(QVariant, startPage));
    // 仅验证用：--verify-download-version <id> 在真实清单加载后切到指定版本（例如 1.20.1）。
    if (!verifyVersion.isEmpty()) {
        QObject::connect(&downloadsController, &DownloadController::catalogChanged, &appController, [&] {
            if (downloadsController.catalogLoaded()
                    && downloadsController.selectedVersionId() != verifyVersion)
                downloadsController.selectVersion(verifyVersion);
        });
    }
    // 仅验证用：--screenshot <路径> 抓取主窗口画面到 PNG（配合 --start-page / --verify-download-version），
    // 用于真实或离屏渲染的视觉验收；抓取后走与关闭按钮相同的确认退出路径。
    if (!screenshotPath.isEmpty()) {
        QTimer::singleShot(3500, &appController, [&appController, qmlWindow, screenshotPath] {
            const QImage image = qmlWindow->grabWindow();
            if (image.isNull()) {
                std::printf("screenshot: grabWindow returned null\n");
            } else {
                const bool saved = image.save(screenshotPath);
                std::printf("screenshot: %s %dx%d -> %s\n", saved ? "saved" : "save-failed",
                            image.width(), image.height(), qPrintable(screenshotPath));
            }
            std::fflush(stdout);
            appController.requestClose();
            appController.confirmClose();
        });
    }
    // 仅验证用：--verify-install <ms> 在选定版本预览就绪后开始真实安装，ms 后打印进度并取消，
    // 等取消结束后打印「已取消，可续传」与断点状态，然后走确认退出；用于真实网络下的 UI 安装/取消冒烟。
    bool verifyInstallStarted = false;
    bool verifyInstallDone = false;
    if (verifyInstallCancelMs >= 0) {
        QObject::connect(&downloadsController, &DownloadController::previewChanged, &appController, [&] {
            if (verifyInstallStarted || !downloadsController.previewReady()
                    || downloadsController.installing())
                return;
            if (!verifyVersion.isEmpty() && downloadsController.selectedVersionId() != verifyVersion)
                return;
            verifyInstallStarted = true;
            const bool started = downloadsController.install();
            std::printf("verify-install: started=%d version=%s\n", started ? 1 : 0,
                        qPrintable(downloadsController.selectedVersionId()));
            std::fflush(stdout);
            if (!started) {
                appController.requestClose();
                appController.confirmClose();
                return;
            }
            QTimer::singleShot(verifyInstallCancelMs, &appController, [&] {
                std::printf("verify-install: progress phase=%s value=%.3f files=%d/%d bytes=%lld "
                            "inFlight=%lld current=%s source=%s\n",
                            qPrintable(downloadsController.progressPhase()),
                            downloadsController.progressValue(),
                            downloadsController.progressFilesCompleted(),
                            downloadsController.progressFilesTotal(),
                            static_cast<long long>(downloadsController.progressBytesCompleted()),
                            static_cast<long long>(downloadsController.progressBytesInFlight()),
                            qPrintable(downloadsController.progressCurrentFile()),
                            qPrintable(downloadsController.progressSourceSummary()));
                std::fflush(stdout);
                downloadsController.cancel();
            });
        });
        QObject::connect(&downloadsController, &DownloadController::installStateChanged, &appController, [&] {
            if (verifyInstallDone)
                return;
            const QString state = downloadsController.installState();
            if (state != QString("cancelled") && state != QString("failed") && state != QString("succeeded"))
                return;
            verifyInstallDone = true;
            std::printf("verify-install: state=%s summary=%s status=%s error=%s\n",
                        qPrintable(state),
                        qPrintable(downloadsController.installSummaryText()),
                        qPrintable(downloadsController.installStatusText()),
                        qPrintable(downloadsController.installError()));
            const QString version = downloadsController.selectedVersionId();
            const QString part = gameDirectory.path() + "/versions/" + version + "/" + version + ".jar.part";
            const QFileInfo partInfo(part);
            std::printf("verify-install: gameRoot=%s partExists=%d partBytes=%lld resultFiles=%d downloaded=%d reused=%d\n",
                        qPrintable(gameDirectory.path()),
                        partInfo.exists() ? 1 : 0,
                        static_cast<long long>(partInfo.exists() ? partInfo.size() : 0),
                        downloadsController.installResult().value("files").toInt(),
                        downloadsController.installResult().value("downloaded").toInt(),
                        downloadsController.installResult().value("reused").toInt());
            std::fflush(stdout);
            appController.requestClose();
            appController.confirmClose();
        });
    }
    // 仅验证用：到点打印下载页真实状态（版本清单/预览/安装清单/确认信息）并走确认退出流程。
    if (verifyDownloadMs >= 0 && verifyInstallCancelMs < 0) {
        QTimer::singleShot(verifyDownloadMs, &appController, [&] {
            const auto *model = downloadsController.versionModel();
            const auto summary = downloadsController.installSummary();
            const auto confirmation = downloadsController.confirmation();
            std::printf("verify-download: catalogLoaded=%d catalogError=%s versions=%d visible=%d "
                        "selected=%s previewReady=%d previewError=%s gated=%d installReady=%d "
                        "groups=%lld summary=%s loader=%s java=%s\n",
                        downloadsController.catalogLoaded() ? 1 : 0,
                        qPrintable(downloadsController.catalogError()),
                        model ? model->versionCount() : 0,
                        model ? model->visibleVersionCount() : 0,
                        qPrintable(downloadsController.selectedVersionId()),
                        downloadsController.previewReady() ? 1 : 0,
                        qPrintable(downloadsController.previewError()),
                        downloadsController.previewGated() ? 1 : 0,
                        downloadsController.installReady() ? 1 : 0,
                        static_cast<long long>(downloadsController.installGroups().size()),
                        qPrintable(summary.value(QStringLiteral("summaryText")).toString()),
                        qPrintable(confirmation.value(QStringLiteral("loaderText")).toString()),
                        qPrintable(confirmation.value(QStringLiteral("javaText")).toString()));
            std::fflush(stdout);
            appController.requestClose();
            appController.confirmClose();
        });
    }
    if (measureStartup) {
        // --measure-startup（QML 首帧口径）：QQuickWindow 首次 frameSwapped（首个内容帧已提交）时
        // 打印 "first frame: N ms" 并退出。计时从进程进入 main() 前开始，含 Qt 初始化、QML 外壳
        // 加载与首帧渲染；不含同步网络探测（源探测已移到首帧后的后台线程）。
        // 与基线对照：正常启动 QML 首帧热态中位 351.3 ms（旧 --measure-startup 的 144 ms 口径是
        // Widgets Home 首个 Paint，不再作为 QML 外壳的唯一对照；见 evidence 说明）。
        QObject::connect(qmlWindow, &QQuickWindow::frameSwapped, qmlWindow, [&app, &timer] {
            std::printf("first frame: %.2f ms\n", timer.nsecsElapsed() / 1e6);
            std::fflush(stdout);
            // 首帧信号可能来自渲染线程：排队回主线程调用 exit(0) 结束事件循环。
            // 实测 QGuiApplication 下 QTimer::singleShot(0, &app, quit) 在首帧时点不生效
            // （quit() 成为空操作，--measure-startup 进程不退出）；exit(0) 直接结束全部事件循环。
            QMetaObject::invokeMethod(&app, [] { QCoreApplication::exit(0); }, Qt::QueuedConnection);
        }, Qt::SingleShotConnection);
    }
    if (quitAfterMs >= 0) {
        QTimer::singleShot(quitAfterMs, &appController, [&appController, &timer] {
            std::printf("quit-after: requestClose at %.2f ms\n", timer.nsecsElapsed() / 1e6);
            std::fflush(stdout);
            appController.requestClose();
            std::printf("quit-after: confirmClose at %.2f ms\n", timer.nsecsElapsed() / 1e6);
            std::fflush(stdout);
            appController.confirmClose();
            std::printf("quit-after: confirmClose returned at %.2f ms (quitting=%d)\n",
                        timer.nsecsElapsed() / 1e6, appController.quitting() ? 1 : 0);
            std::fflush(stdout);
        });
    }
    // 仅验证用：启动即发起一次引导登录（配合 --quit-after 验证登录等待中的取消与退出）。
    if (qEnvironmentVariableIsSet("LAUNCHER_VERIFY_SIGNIN") && qmlRoot) {
        QTimer::singleShot(0, &onboardingController, [&onboardingController] {
            onboardingController.signInMicrosoft();
        });
    }
    QObject::connect(&app, &QCoreApplication::aboutToQuit, [&] {
        std::printf("quit: aboutToQuit at %.2f ms\n", timer.nsecsElapsed() / 1e6);
        std::fflush(stdout);
        // 取消并清理后台工作：自有任务池、引导登录池、源探测池与全局线程池都必须有界等待，
        // 否则 QThreadPool 析构会无限等待仍在运行的任务。无法排空时 flush 后强制退出。
        packsController.cancel();
        creator.cancelLoad();
        // 组件安装取消并保留断点；独立安装器的版本清单取数一起中止。
        versionManager.cancel();
        versionInstaller.cancelLoad();
        cancelActiveCatalogFetch();
        if (g_onboardingAuth) g_onboardingAuth->cancel();
        // 实例/启动控制器与账号控制器各自持有受管线程池与在途登录/检查：先取消再有界等待。
        const bool instancesDrained = instancesController.cancelBackgroundWorkAndWait(150);
        const bool accountsDrained = accountsController.cancelBackgroundWorkAndWait(150);
        onboardingPool.clear();
        const bool onboardingDrained = onboardingPool.waitForDone(150);
        probeWatcher.disconnect();
        probePool.clear();
        const bool probeDrained = probePool.waitForDone(150);
        QThreadPool::globalInstance()->clear();
        const bool globalDrained = QThreadPool::globalInstance()->waitForDone(150);
        if (!instancesDrained || !accountsDrained || !onboardingDrained || !probeDrained
            || !globalDrained) {
            std::printf("quit: background work still running at aboutToQuit, forcing exit\n");
            std::fflush(nullptr);
            std::_Exit(0);
        }
        // 释放 QML 引擎与窗口；控制器与设置对象随 main 作用域正常析构。
        qmlEngine.reset();
    });
    return app.exec();
}
