#include "home.h"

#include "accountscontroller.h"
#include "appcontroller.h"
#include "auth.h"
#include "catalog.h"
#include "credentials.h"
#include "diagnostics.h"
#include "download.h"
#include "downloadcontroller.h"
#include "downloadsupport.h"
#include "homecontroller.h"
#include "importcontroller.h"
#include "install.h"
#include "instancescontroller.h"
#include "modscontroller.h"
#include "onboarding.h"
#include "settingscontroller.h"
#include "theme.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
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
#include <functional>
#include <memory>
#include <utility>

// 版本清单/描述取数的取消入口（src/catalogfetch.cpp）：确认退出时中止在途网络请求。
void cancelActiveCatalogFetch();

// 经典 Home 的恢复测量入口（--measure-restore）：窗口安装本过滤器，在首个 Paint 时打印时点并保留窗口。
// --measure-startup 已改为 QML 首帧口径（QQuickWindow::frameSwapped），见 main() 内说明。
class StartupMeasure : public QObject {
public:
    QElapsedTimer timer;
    bool quitOnPaint = true;

    bool eventFilter(QObject *object, QEvent *event) override
    {
        if (event->type() == QEvent::Paint) {
            object->removeEventFilter(this);
            std::printf("%s first interactive paint: %.2f ms\n",
                        qPrintable(QGuiApplication::platformName()), timer.nsecsElapsed() / 1e6);
            std::fflush(stdout);
            if (quitOnPaint)
                QTimer::singleShot(0, this, [] { QCoreApplication::quit(); });
        }
        return false;
    }
};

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
    const auto finish = [&](const QString &status, bool loggedIn = false, bool cancelled = false) {
        postToOnboarding(controller, [status, loggedIn, cancelled](OnboardingController *c) {
            const QString cancelReason = cancelled ? c->cancelReason() : QString();
            c->clearDeviceCode();
            c->setSignInPending(false);
            if (loggedIn) c->setLoggedIn(true);
            c->setStatus(cancelReason.isEmpty() ? status : cancelReason);
        });
    };
    auth->setConfig(MicrosoftAppConfig::fromEnvironment());
    auth->setHttp(authHttpFetch());
    auth->setBrowser(onboardingBrowser());
    auth->setCallbackFactory(authLoopbackCallback());
    auth->setStatusHandler([controller](const QString &status) {
        postToOnboarding(controller, [status](OnboardingController *c) {
            c->setStatus(status);
        });
    });
    auth->setDeviceCodeHandler(
        [controller](const QString &userCode, const QUrl &verificationUri, int expiresInSeconds) {
            const QString uri = verificationUri.toString();
            postToOnboarding(controller, [userCode, uri, expiresInSeconds](OnboardingController *c) {
                c->setDeviceCode(userCode, uri, expiresInSeconds);
                c->setStatus(QStringLiteral(
                    "请在系统浏览器打开 %1 并输入代码 %2（%3 秒内有效）。")
                        .arg(uri, userCode)
                        .arg(expiresInSeconds));
            });
        });
    const auto result = auth->signIn(mode);
    if (!result.ok()) {
        const bool cancelled = auth->cancelled();
        const QString reason = cancelled
            ? QStringLiteral("已取消微软登录；本次没有切换身份。")
            : result.reason;
        diagnostics::append(QStringLiteral("auth"),
                            QStringLiteral("引导登录未完成：%1").arg(int(result.failure)));
        finish(reason, false, cancelled);
        return;
    }
    const StoredMicrosoftAccount stored = StoredMicrosoftAccount::fromIdentity(result.identity);
    CredentialStore store;
    QString error;
    if (store.upsertAccount(stored, &error)) {
        if (!saveCredentialSelection(stored.key)) {
            diagnostics::append(QStringLiteral("auth"),
                                QStringLiteral("引导登录成功，保存当前账号选择失败"));
            finish(QStringLiteral("已为 %1 保存登录凭据。保存当前账号选择失败。").arg(stored.name), true);
            return;
        }
        const QString statusText = QStringLiteral("已登录 %1（凭据保护：%2）")
                                       .arg(stored.name, store.protectionLevel());
        diagnostics::append(QStringLiteral("auth"), QStringLiteral("引导登录成功并已保存凭据"));
        finish(statusText, true);
        postToOnboarding(controller, &OnboardingController::microsoftAccountSaved);
    } else {
        const QString statusText =
            QStringLiteral("登录成功但凭据未能保存：%1").arg(error);
        diagnostics::append(QStringLiteral("auth"), QStringLiteral("引导登录成功但凭据保存失败"));
        finish(statusText);
    }
}

int main(int argc, char **argv)
{
    QElapsedTimer timer;
    timer.start();
    QApplication app(argc, argv);
    // 在读取任何设置前设置应用名，继续使用已有的账号、实例与引导配置目录。
    app.setApplicationName("Local Launcher");
    app.setApplicationDisplayName("laoqijun-minecraft-launcher");
    // XDG 应用 ID、KDE 配色/图标/字体：尊重玩家显式设置的 QT_QPA_PLATFORMTHEME。
    kde_theme::applyDesktopIntegration(&app);
    const auto initialSetup = loadOnboardingSettings();
    // 首次运行引导中显式选择的深色/浅色覆盖桌面默认；system 保持 KDE 主题。
    kde_theme::applyAppearanceOverride(initialSetup.appearance);
    StartupMeasure measure;
    measure.timer = timer;
    app.setWindowIcon(QIcon(":/org.laoqijun2.local-launcher.svg"));

    const bool measureStartup = app.arguments().contains("--measure-startup");
    const bool measureRestore = app.arguments().contains("--measure-restore");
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
    // 在创建首个 QQuickWindow 与加载 QML 之前读取应用数据目录 render.json：schema=1、lowFootprint 默认 false
    //（与设置页 SettingsController::lowFootprintRenderPath / loadLowFootprintRender 的约定一致）。
    // 默认硬件渲染（玩家选择）；lowFootprint=true 时使用 Qt Quick 软件渲染后端，无需 GPU 且空闲占用更低。
    bool lowFootprint = false;
    {
        QString renderDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        if (renderDir.isEmpty()) renderDir = QDir::home().filePath(".local-launcher");
        QFile renderFile(renderDir + "/render.json");
        if (renderFile.open(QIODevice::ReadOnly)) {
            const auto document = QJsonDocument::fromJson(renderFile.readAll());
            if (document.isObject() && document.object().value("schema").toInt() == 1)
                lowFootprint = document.object().value("lowFootprint").toBool(false);
        }
    }
    if (lowFootprint) {
        // 必须在创建首个 QQuickWindow 之前调用；QML 加载/渲染随后走软件后端。
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
        std::printf("render: low-footprint software rendering enabled (render.json)\n");
        std::fflush(stdout);
    }

    // 控制器与引导常驻整个进程：首页、下载页与引导共享同一套状态。
    OnboardingController onboardingController;
    HomeController homeController;
    // 关闭确认、任务取消注册表、窗口动作与 detach 协调；经典 Home 过渡期一并接入。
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
    // 下载页状态与 DownloadController/经典 Home 的来源策略；首帧路径不发起任何网络请求。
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
    const bool runProbe = probePending && !measureStartup && !measureRestore;
    const auto sourceStatusText = [](const DownloadSourcePolicy &current, bool probing) -> QString {
        if (current.mode == DownloadSourceMode::Auto) {
            return probing ? QString("自动 · 正在测速…")
                           : QString("自动 · 当前首选 %1").arg(downloadSourceName(current.preferred));
        }
        return current.name(); // 仅官方源 / 仅 BMCLAPI
    };
    appController.setSourceStatusText(sourceStatusText(policy, runProbe));

    // 下载页控制器：与经典 Home / CatalogDialog 相同的真实取数与目录；QML 以上下文属性 downloads 绑定。
    const auto makeCatalogSetup = [&policy] {
        return CatalogSetup{httpFetch(), CatalogCache::defaults(), {}, policy};
    };
    const auto makeInstallSetup = [&policy] {
        // 游戏文件与 Java 运行时都安装到启动器管理的应用数据目录，不写玩家的原游戏目录。
        return InstallSetup{httpFetch(), httpDownloadFetch(), policy,
                            defaultGameRoot(), defaultJavaRoot(),
                            QStandardPaths::findExecutable(QString("java"))};
    };
    DownloadController downloadsController(makeCatalogSetup(), makeInstallSetup());

    Home window;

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
    // 窗口策略意图与任务取消登记：与经典 Home 走同一个 AppController。
    instancesController.setWindowIntentHandler([&appController](WindowIntent intent) {
        appController.handleWindowIntent(intent);
    });
    instancesController.setCancelableRegistry(
        [&appController](const QString &kind, const QString &label, std::function<void()> cancel) {
            return appController.registerCancelable(kind, label, std::move(cancel));
        },
        [&appController](const QString &id) { appController.removeCancelable(id); });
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

    // 关闭/退出与窗口动作接线：经典 Home 的关闭按钮、窗口策略意图、游戏 detach 与在途任务
    // 全部接入 AppController；QML 主窗口在加载成功后注入。
    appController.setClassicWindow(&window);
    // 退出确认后游戏继续运行：QML 实例页/经典 Home 启动的游戏都要 detach，两者都可能正在运行。
    appController.setDetachHandler([&window, &instancesController] {
        window.detachGame();
        instancesController.detachGame();
    });
    appController.setGameRunningProvider([&window, &instancesController] {
        return window.gameRunning() || instancesController.gameRunning();
    });
    appController.setGlobalCancelHandler([] { cancelActiveCatalogFetch(); });
    appController.setForceExitHandler([&timer] {
        // 兜底：确认后仍有无法取消的任务（例如旧安装任务停留在全局线程池）→ flush 后强制退出，
        // 绕开 QThreadPool 析构的无限等待。此时游戏已 detach，下载断点由任务自身写入。
        std::printf("quit: force exit after bounded wait at %.2f ms\n", timer.nsecsElapsed() / 1e6);
        std::fflush(nullptr);
        std::_Exit(0);
    });
    window.setCloseHandler([&appController] { appController.requestClose(); });
    window.setCancelableRegistry(
        [&appController](const QString &kind, const QString &label, std::function<void()> cancel) {
            return appController.registerCancelable(kind, label, std::move(cancel));
        },
        [&appController](const QString &id) { appController.removeCancelable(id); });
    window.setCatalogSetup(makeCatalogSetup());
    window.setInstallSetup(makeInstallSetup());
    // 导入实验版压缩包时同样走官方取数与下载：包内只有版本描述时按描述声明的地址补齐文件。
    window.setImportSetup({httpFetch(), httpDownloadFetch(), policy.preferred});
    // 模组前置库：只查询官方 Modrinth 的 Fabric API 项目并核对 SHA1/大小；缓存位于
    // 应用数据目录，与实例 mods 目录分开，预览不会改动实例文件。
    window.setModDependencySetup(
        {httpFetch(), httpDownloadFetch(),
         QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
             + QString("/cache/moddeps"),
         policy});
    // 微软登录接缝：本机未跟踪 src/auth_local.h 提供项目自己的接入配置，
    // 可用 LAUNCHER_MS_CLIENT_ID 覆盖；启用凭据持久化与自动静默刷新。
    window.setAccountSelectionHandler([&homeController, &accountsController] {
        QTimer::singleShot(0, &homeController, &HomeController::refresh);
        // 经典 Home 中保存/切换的微软账号同步到账号页与启动身份。
        accountsController.refresh();
    });
    window.setMicrosoftAuthSetup({MicrosoftAppConfig::fromEnvironment(), authHttpFetch(),
                                  authSystemBrowser(), authLoopbackCallback(), true});
    // 经典 Home 的「打开经典界面」与窗口意图接线：窗口动作（作用于 QML 窗口与经典 Home）与退出
    // 统一由 AppController 执行，退出中忽略 Restore。
    window.setWindowIntentHandler([&appController](WindowIntent intent) {
        appController.handleWindowIntent(intent);
    });
    if (measureRestore) {
        measure.quitOnPaint = false;
        window.installEventFilter(&measure);
        window.setReportHandler([&measure](const Readiness &report) {
            std::printf("restore report: ready=%d version=%s java=%s issues=%lld at %.2f ms\n",
                        report.ready() ? 1 : 0, qPrintable(report.version),
                        qPrintable(report.javaVersion),
                        static_cast<long long>(report.issues.size()),
                        measure.timer.nsecsElapsed() / 1e6);
            std::fflush(stdout);
        });
    }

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
            appController.setSourceStatusText(sourceStatusText(policy, false));
            // 让设置页/来源策略同步记住后台测速结果（触发 sourcePolicyChanged → 各控制器重下发）。
            settingsController.setPreferredSource(policy.preferred);
            // 重新下发策略：下载页预览/安装与经典 Home 立即使用新的首选来源。
            downloadsController.setCatalogSetup(makeCatalogSetup());
            downloadsController.setInstallSetup(makeInstallSetup());
            window.setCatalogSetup(makeCatalogSetup());
            window.setInstallSetup(makeInstallSetup());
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
    const auto applyDownloadTuning = [&downloadsController](const DownloadTuning &tuning) {
        DownloadOptions options;
        options.profile = tuning.profile;
        options.rateLimitKBps = tuning.rateLimitKBps;
        applyDownloadProfile(tuning.profile, &options);
        downloadsController.setDownloadOptions(options);
    };
    applyDownloadTuning(settingsController.downloadTuning());
    QObject::connect(&settingsController, &SettingsController::downloadTuningChanged,
                     &appController, applyDownloadTuning);
    // 下载源切换（设置页/引导）后：更新共享策略，并同步下载页、模组页、经典 Home 与实例版本提示。
    QObject::connect(&settingsController, &SettingsController::sourcePolicyChanged,
                     &appController, [&](const DownloadSourcePolicy &updated) {
        policy = updated;
        downloadsController.setCatalogSetup(makeCatalogSetup());
        downloadsController.setInstallSetup(makeInstallSetup());
        modsController.setSourcePolicy(updated);
        instancesController.setCatalogSetup(makeCatalogSetup());
        window.setCatalogSetup(makeCatalogSetup());
        window.setInstallSetup(makeInstallSetup());
        appController.setSourceStatusText(sourceStatusText(policy, false));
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
        window.reloadExternalSettings();
    });

    if (!measureRestore) {
        qmlEngine = std::make_unique<QQmlApplicationEngine>();
        qmlEngine->rootContext()->setContextProperty("needsOnboarding",
                                                     shouldShowOnboarding(initialSetup));
        qmlEngine->rootContext()->setContextProperty("launcher", &onboardingController);
        qmlEngine->rootContext()->setContextProperty("kdeColorScheme",
                                                     kde_theme::colorSchemeName());
        qmlEngine->rootContext()->setContextProperty("app", &appController);
        qmlEngine->rootContext()->setContextProperty("downloads", &downloadsController);
        // 批 2/3 控制器：实例与启动、导入、账号、设置、模组（Main.qml 与各页面用 typeof 守卫）。
        qmlEngine->rootContext()->setContextProperty("instances", &instancesController);
        qmlEngine->rootContext()->setContextProperty("importer", &importController);
        qmlEngine->rootContext()->setContextProperty("accounts", &accountsController);
        qmlEngine->rootContext()->setContextProperty("settings", &settingsController);
        qmlEngine->rootContext()->setContextProperty("mods", &modsController);
        const auto startOnboardingSignIn = [&](MicrosoftAuthMode mode) {
            g_onboardingAuth->resetCancellation();
            // 登记可取消任务：关闭确认/退出时取消 MicrosoftAuth，等待由 AppController 有界兜底。
            const QString taskId = appController.registerCancelable(
                QString("auth"), QString("首次运行引导"), [&] { g_onboardingAuth->cancel(); });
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
        QObject::connect(&homeController, &HomeController::openClassicHomeRequested, [&appController] {
            // 打开经典 Home 时隐藏 QML 窗口，只保留一个可见顶层窗口；关闭任一可见窗口都走同一确认流程。
            appController.showClassic();
        });
        // 经典 Home / 设置页的「重新运行首次运行引导」：重载引导控制器并把 QML 外壳切到向导
        //（Main.qml 监听 onboardingNeeded 切换内容；同进程内也兼容 settings.onboardingRequested）。
        const auto showOnboarding = [&] {
            if (!qmlRoot) return;
            onboardingController.reload();
            qmlRoot->setProperty("onboardingNeeded", true);
            appController.hideClassic();
            QMetaObject::invokeMethod(qmlRoot, "raise");
            QMetaObject::invokeMethod(qmlRoot, "activateWindow");
            window.reloadExternalSettings();
        };
        QObject::connect(&homeController, &HomeController::onboardingRequested,
                         &onboardingController, showOnboarding);
        qmlEngine->load(QUrl("qrc:/Main.qml"));
        if (qmlEngine->rootObjects().isEmpty()) {
            // 失败兜底：不再回落到 Widgets Home（Widgets 界面层将在 07 删除）；明确报错并非零退出。
            // 07 将改为 QML 错误页；当前在 stderr 输出原因并退出。
            qCritical("无法加载 QML 外壳 qrc:/Main.qml，启动器退出");
            return 2;
        }
        qmlRoot = qmlEngine->rootObjects().first();
        auto *qmlWindow = qobject_cast<QQuickWindow *>(qmlRoot.data());
        if (!qmlWindow) {
            qCritical("QML 外壳根对象不是 QQuickWindow，启动器退出");
            return 2;
        }
        appController.setMainWindow(qmlWindow);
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
                const QString part = defaultGameRoot() + "/versions/" + version + "/" + version + ".jar.part";
                const QFileInfo partInfo(part);
                std::printf("verify-install: gameRoot=%s partExists=%d partBytes=%lld resultFiles=%d downloaded=%d reused=%d\n",
                            qPrintable(defaultGameRoot()),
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
            bool reported = false;
            QObject::connect(qmlWindow, &QQuickWindow::frameSwapped, qmlWindow, [&] {
                if (reported) return;
                reported = true;
                std::printf("first frame: %.2f ms\n", timer.nsecsElapsed() / 1e6);
                std::fflush(stdout);
                QTimer::singleShot(0, &app, [] { QCoreApplication::quit(); });
            });
        }
    } else {
        // --measure-restore：不加载 QML，保留原经典 Home 的恢复测量；关闭直接走确认退出。
        appController.setQuitDialogAvailable(false);
        window.show();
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
        cancelActiveCatalogFetch();
        if (g_onboardingAuth) g_onboardingAuth->cancel();
        const bool homeDrained = window.cancelBackgroundWorkAndWait(150);
        onboardingPool.clear();
        const bool onboardingDrained = onboardingPool.waitForDone(150);
        probeWatcher.disconnect();
        probePool.clear();
        const bool probeDrained = probePool.waitForDone(150);
        QThreadPool::globalInstance()->clear();
        const bool globalDrained = QThreadPool::globalInstance()->waitForDone(150);
        if (!homeDrained || !onboardingDrained || !probeDrained || !globalDrained) {
            std::printf("quit: background work still running at aboutToQuit, forcing exit\n");
            std::fflush(nullptr);
            std::_Exit(0);
        }
        // 释放 QML 引擎与窗口；控制器与设置对象随 main 作用域正常析构。
        qmlEngine.reset();
    });
    return app.exec();
}
