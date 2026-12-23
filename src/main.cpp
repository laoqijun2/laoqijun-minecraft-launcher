#include "home.h"

#include "auth.h"
#include "catalog.h"
#include "download.h"
#include "install.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QStandardPaths>
#include <QTimer>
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

int main(int argc, char **argv)
{
    QElapsedTimer timer;
    timer.start();
#ifdef Q_OS_LINUX
    // KDE's theme plugin can block Qt startup while waiting for a session service.
    // Scope the fallback to this application and respect explicit theme choices.
    const bool useGenericTheme = !qEnvironmentVariableIsSet("QT_QPA_PLATFORMTHEME")
        && qEnvironmentVariable("XDG_CURRENT_DESKTOP").split(':').contains("KDE");
    if (useGenericTheme) qputenv("QT_QPA_PLATFORMTHEME", "generic");
#endif
    QApplication app(argc, argv);
#ifdef Q_OS_LINUX
    if (useGenericTheme) qunsetenv("QT_QPA_PLATFORMTHEME");
#endif
    StartupMeasure measure;
    measure.timer = timer;
    app.setApplicationName("Local Launcher");
    app.setWindowIcon(QIcon(":/mountain.svg"));
    Home window;
    // 来源策略：默认自动换源，首选来源由 LAUNCHER_SOURCE 决定；首页保存的
    // 锁定选择（自动/仅官方源/仅 BMCLAPI）在 Home 内覆盖这里的默认值。
    const auto policy = DownloadSourcePolicy::automatic(downloadSourceFromEnvironment());
    window.setCatalogSetup({httpFetch(), CatalogCache::defaults(), {}, policy});
    // 游戏文件与 Java 运行时都安装到启动器管理的应用数据目录，不写玩家的原游戏目录。
    window.setInstallSetup({httpFetch(), httpDownloadFetch(), policy,
                            defaultGameRoot(), defaultJavaRoot(),
                            QStandardPaths::findExecutable(QStringLiteral("java"))});
    // 导入实验版压缩包时同样走官方取数与下载：包内只有版本描述时按描述声明的地址补齐文件。
    window.setImportSetup({httpFetch(), httpDownloadFetch(), downloadSourceFromEnvironment()});
    // 模组前置库：只查询官方 Modrinth 的 Fabric API 项目并核对 SHA1/大小；缓存位于
    // 应用数据目录，与实例 mods 目录分开，预览不会改动实例文件。
    window.setModDependencySetup(
        {httpFetch(), httpDownloadFetch(),
         QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
             + QStringLiteral("/cache/moddeps"),
         policy});
    // 微软登录接缝：接入配置来自项目自己的应用注册（环境变量 LAUNCHER_MS_CLIENT_ID、
    // LAUNCHER_MS_TENANT）。没有配置时登录入口只说明原因，不会发出任何请求；
    // 认证请求只经 authfetch.cpp 发往官方服务，下载镜像不接触登录凭据。
    window.setMicrosoftAuthSetup({MicrosoftAppConfig::fromEnvironment(), authHttpFetch(),
                                  authSystemBrowser(), authLoopbackCallback()});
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
    const bool measureStartup = app.arguments().contains("--measure-startup");
    const bool measureRestore = app.arguments().contains("--measure-restore");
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
