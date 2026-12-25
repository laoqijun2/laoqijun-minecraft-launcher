#include "home.h"

#include "auth.h"
#include "catalog.h"
#include "credentials.h"
#include "diagnostics.h"
#include "download.h"
#include "downloadsupport.h"
#include "homecontroller.h"
#include "install.h"
#include "onboarding.h"
#include "theme.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFileInfo>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <QtConcurrentRun>
#include <functional>
#include <memory>
#include <cstdio>

// Count the first paint and the following event-loop turn, including Qt startup.
// --measure-startup 只测到首帧后退出；--measure-restore 保留窗口并记录恢复结果时点。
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

static void runOnboardingSignIn(QPointer<OnboardingController> controller,
                                std::shared_ptr<MicrosoftAuth> auth, MicrosoftAuthMode mode)
{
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
    auth->setBrowser(authSystemBrowser());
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

    // Kirigami/QML 外壳的控制器与引擎：常驻整个进程，首页与引导共享同一套状态。
    // 测量入口跳过 QML 外壳，直接显示 Widgets 首页以保持原有首帧/恢复报告语义。
    OnboardingController onboardingController;
    HomeController homeController;
    std::unique_ptr<QQmlApplicationEngine> qmlEngine;
    QPointer<QObject> qmlRoot;
    QFuture<void> onboardingSignInFuture;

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

    // 来源策略：自动模式先用 30 分钟测速缓存（或现场探测）选出更快来源；
    // 首页保存的锁定选择（自动/仅官方源/仅 BMCLAPI）在 Home 内覆盖这里的默认值。
    const auto envPreferred = downloadSourceFromEnvironment();
    DownloadSourcePolicy policy = DownloadSourcePolicy::automatic(envPreferred);
    if (policy.mode == DownloadSourceMode::Auto && !measureStartup && !measureRestore)
        policy.preferred = choosePreferredSource(policy);

    Home window;
    window.setCatalogSetup({httpFetch(), CatalogCache::defaults(), {}, policy});
    // 游戏文件与 Java 运行时都安装到启动器管理的应用数据目录，不写玩家的原游戏目录。
    window.setInstallSetup({httpFetch(), httpDownloadFetch(), policy,
                            defaultGameRoot(), defaultJavaRoot(),
                            QStandardPaths::findExecutable(QStringLiteral("java"))});
    // 导入实验版压缩包时同样走官方取数与下载：包内只有版本描述时按描述声明的地址补齐文件。
    window.setImportSetup({httpFetch(), httpDownloadFetch(), policy.preferred});
    // 模组前置库：只查询官方 Modrinth 的 Fabric API 项目并核对 SHA1/大小；缓存位于
    // 应用数据目录，与实例 mods 目录分开，预览不会改动实例文件。
    window.setModDependencySetup(
        {httpFetch(), httpDownloadFetch(),
         QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
             + QStringLiteral("/cache/moddeps"),
         policy});
    // 微软登录接缝：本机未跟踪 src/auth_local.h 提供项目自己的接入配置，
    // 可用 LAUNCHER_MS_CLIENT_ID 覆盖；启用凭据持久化与自动静默刷新。
    window.setAccountSelectionHandler([&homeController] {
        QTimer::singleShot(0, &homeController, &HomeController::refresh);
    });
    window.setMicrosoftAuthSetup({MicrosoftAppConfig::fromEnvironment(), authHttpFetch(),
                                  authSystemBrowser(), authLoopbackCallback(), true});
    window.setOnboardingLauncher([&] {
        if (qmlRoot) {
            onboardingController.reload();
            qmlRoot->setProperty("onboardingNeeded", true);
            qmlRoot->setProperty("visible", true);
            QMetaObject::invokeMethod(qmlRoot, "raise");
            QMetaObject::invokeMethod(qmlRoot, "activateWindow");
        }
        window.reloadExternalSettings();
    });
    // 窗口意图接缝：策略只在游戏已开始运行后发出隐藏或退出意图，窗口动作在这里执行。
    window.setWindowIntentHandler([&app, &window](WindowIntent intent) {
        switch (intent) {
        case WindowIntent::Keep:
            break;
        case WindowIntent::Hide:
            window.hide();
            break;
        case WindowIntent::Restore:
            window.show();
            window.raise();
            window.activateWindow();
            break;
        case WindowIntent::Quit:
            // 完全退出模式：游戏进程已由 Home 交给系统，这里只结束启动器。
            app.quit();
            break;
        }
    });
    if (measureStartup || measureRestore) {
        measure.quitOnPaint = measureStartup;
        window.installEventFilter(&measure);
    }
    if (measureRestore) {
        window.setReportHandler([&measure](const Readiness &report) {
            std::printf("restore report: ready=%d version=%s java=%s issues=%lld at %.2f ms\n",
                        report.ready() ? 1 : 0, qPrintable(report.version),
                        qPrintable(report.javaVersion),
                        static_cast<long long>(report.issues.size()),
                        measure.timer.nsecsElapsed() / 1e6);
            std::fflush(stdout);
        });
    }
    if (!measureStartup && !measureRestore) {
        qmlEngine = std::make_unique<QQmlApplicationEngine>();
        qmlEngine->rootContext()->setContextProperty("needsOnboarding",
                                                     shouldShowOnboarding(initialSetup));
        qmlEngine->rootContext()->setContextProperty("launcher", &onboardingController);
        qmlEngine->rootContext()->setContextProperty("home", &homeController);
        qmlEngine->rootContext()->setContextProperty("kdeColorScheme",
                                                     kde_theme::colorSchemeName());
        const auto startOnboardingSignIn = [&](MicrosoftAuthMode mode) {
            g_onboardingAuth->resetCancellation();
            onboardingSignInFuture = QtConcurrent::run(
                runOnboardingSignIn, QPointer<OnboardingController>(&onboardingController),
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
            g_onboardingAuth->cancel();
            QElapsedTimer wait;
            wait.start();
            while (!onboardingSignInFuture.isFinished() && wait.elapsed() < 5000) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                QThread::msleep(20);
            }
        });
        QObject::connect(&homeController, &HomeController::openClassicHomeRequested, [&] {
            window.show();
            window.raise();
            window.activateWindow();
        });
        QObject::connect(&homeController, &HomeController::onboardingRequested,
                         [&] { onboardingController.reload(); });
        qmlEngine->load(QUrl("qrc:/Main.qml"));
        if (qmlEngine->rootObjects().isEmpty()) {
            // Kirigami 运行时不可用时回落到 Widgets 首页，保证启动器仍可用。
            qWarning() << "无法加载 Kirigami/QML 外壳，回落到 Widgets 首页";
            qmlEngine.reset();
            window.show();
        } else {
            qmlRoot = qmlEngine->rootObjects().first();
            QObject::connect(&homeController, &HomeController::homeShown,
                             &window, &Home::reloadExternalSettings);
        }
    } else {
        window.show();
    }
    return app.exec();
}
