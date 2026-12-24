#include "home.h"

#include "auth.h"
#include "catalog.h"
#include "credentials.h"
#include "download.h"
#include "downloadsupport.h"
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
#include <QTimer>
#include <QtConcurrentRun>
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

// 首次运行引导的微软登录按钮：复用 auth.cpp 的官方登录链，成功后把刷新令牌
// 交给 CredentialStore；失败提示只进 statusText，绝不显示令牌或授权码。
static void runOnboardingSignIn(QPointer<OnboardingController> controller)
{
    MicrosoftAuth auth;
    auth.setConfig(MicrosoftAppConfig::fromEnvironment());
    auth.setHttp(authHttpFetch());
    auth.setBrowser(authSystemBrowser());
    auth.setCallbackFactory(authLoopbackCallback());
    auth.setStatusHandler([controller](const QString &status) {
        if (controller) controller->setProperty("statusText", status);
    });
    const auto result = auth.signIn();
    if (!result.ok()) {
        if (controller) controller->setProperty("statusText", result.reason);
        return;
    }
    StoredMicrosoftAccount stored;
    stored.key = result.identity.uuid;
    stored.name = result.identity.name;
    stored.uuid = result.identity.uuid;
    stored.xuid = result.identity.xuid;
    stored.refreshToken = result.identity.refreshToken;
    stored.updatedAt = QDateTime::currentDateTime();
    CredentialStore store;
    QString error;
    if (store.upsertAccount(stored, &error)) {
        if (controller) {
            controller->setLoggedIn(true);
            controller->setProperty("statusText",
                                    QStringLiteral("已登录 %1（凭据保护：%2）")
                                        .arg(stored.name, store.protectionLevel()));
        }
    } else if (controller) {
        controller->setProperty("statusText",
                                QStringLiteral("登录成功但凭据未能保存：%1").arg(error));
    }
}

int main(int argc, char **argv)
{
    QElapsedTimer timer;
    timer.start();
    QApplication app(argc, argv);
    // XDG 应用 ID、KDE 配色/图标/字体：尊重玩家显式设置的 QT_QPA_PLATFORMTHEME。
    kde_theme::applyDesktopIntegration(&app);
    StartupMeasure measure;
    measure.timer = timer;
    app.setApplicationName("Local Launcher");
    app.setWindowIcon(QIcon(":/mountain.svg"));

    const bool measureStartup = app.arguments().contains("--measure-startup");
    const bool measureRestore = app.arguments().contains("--measure-restore");
    const auto initialSetup = loadOnboardingSettings();

    // 条件式首次运行引导：Kirigami/QML 外壳；启动时按需显示，也可从首页重新打开。
    auto showOnboarding = []() {
        OnboardingController controller;
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("launcher", &controller);
        QEventLoop onboardingLoop;
        QObject::connect(&controller, &OnboardingController::finished, &onboardingLoop,
                         &QEventLoop::quit);
        QObject::connect(&controller, &OnboardingController::requestMicrosoftSignIn, [&] {
            (void)QtConcurrent::run(runOnboardingSignIn,
                                    QPointer<OnboardingController>(&controller));
        });
        engine.load(QUrl(QStringLiteral("qrc:/Main.qml")));
        if (!engine.rootObjects().isEmpty()) {
            auto *root = engine.rootObjects().first();
            root->setProperty("onboardingNeeded", true);
            QObject::connect(root, SIGNAL(launchHomeRequested()), &onboardingLoop, SLOT(quit()));
            onboardingLoop.exec();
        }
    };
    // 条件式首次运行引导：Kirigami/QML 外壳，只在本机尚未完成引导时显示。
    if (shouldShowOnboarding(initialSetup) && !measureStartup && !measureRestore)
        showOnboarding();

    const auto setup = loadOnboardingSettings();
    // 把首次运行引导里的下载源与代理选择写入持久化设置（已有显式选择时不被覆盖）。
    if (setup.completed) {
        SourcePreferenceStore sourceSettings;
        if (!sourceSettings.hasSavedChoice()) {
            const auto mode = static_cast<DownloadSourceMode>(qBound(0, setup.downloadSourceMode, 2));
            sourceSettings.save(mode);
        }
        if (!QFileInfo::exists(launcherProxyConfigPath())) {
            LauncherProxyConfig proxy;
            proxy.mode = static_cast<LauncherProxyMode>(qBound(0, setup.proxyMode, 3));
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
    window.setMicrosoftAuthSetup({MicrosoftAppConfig::fromEnvironment(), authHttpFetch(),
                                  authSystemBrowser(), authLoopbackCallback(), true});
    window.setOnboardingLauncher([&showOnboarding, &window] {
        showOnboarding();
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
    window.show();
    return app.exec();
}
