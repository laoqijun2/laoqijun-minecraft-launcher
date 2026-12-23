#include "quickbridge.h"

#include "catalog.h"
#include "download.h"
#include "java.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTimer>
#include <cstdio>

// 工单 30：Qt Quick 候选启动器。与 Qt Widgets 首页共用 src/ 中的同一套应用接口，
// 只实现被比较的操作流程（首页恢复/检查/启动、窗口行为、版本列表、实例切换、安装）。
// --measure-startup / --measure-restore 与维护中的 local-launcher 使用同一语义和输出格式。

namespace {

QString optionValue(const QStringList &args, const QString &name)
{
    const int index = args.indexOf(name);
    if (index < 0 || index + 1 >= args.size()) return {};
    return args.at(index + 1);
}

QQuickItem *findItem(QQuickItem *root, const QString &name)
{
    if (!root) return nullptr;
    if (root->objectName() == name) return root;
    const auto children = root->childItems();
    for (auto *child : children) {
        if (auto *found = findItem(child, name)) return found;
    }
    return nullptr;
}

QVariantList itemRect(QQuickItem *item)
{
    if (!item || !item->window() || !item->window()->isVisible() || !item->isVisible())
        return {};
    const QPointF topLeft = item->window()->position() + item->mapToScene(QPointF(0, 0));
    return {topLeft.x(), topLeft.y(), item->width(), item->height()};
}

QVariantList windowRect(QQuickWindow *window)
{
    if (!window || !window->isVisible()) return {};
    return {window->position().x(), window->position().y(), window->width(), window->height()};
}

QVariantMap benchTargets(QQuickWindow *home, QQuickWindow *catalog)
{
    QVariantMap targets;
    targets[QStringLiteral("homeWindow")] = windowRect(home);
    targets[QStringLiteral("catalogWindow")] = windowRect(catalog);

    auto add = [&targets](QQuickWindow *window, const QString &role, const char *name) {
        const auto rect = itemRect(findItem(window ? window->contentItem() : nullptr,
                                             QString::fromLatin1(name)));
        if (!rect.isEmpty()) targets[role] = rect;
    };
    add(home, QStringLiteral("openCatalog"), "openCatalog");
    add(home, QStringLiteral("browseVersions"), "browseVersions");
    add(home, QStringLiteral("instanceRegion"), "instanceCombo");
    add(home, QStringLiteral("titleRegion"), "title");
    add(home, QStringLiteral("checkButton"), "checkButton");
    add(home, QStringLiteral("launchButton"), "launchButton");
    add(home, QStringLiteral("accountCombo"), "accountCombo");
    add(home, QStringLiteral("windowCombo"), "windowCombo");
    add(home, QStringLiteral("gameField"), "gameField");
    add(home, QStringLiteral("javaField"), "javaField");
    add(home, QStringLiteral("playerField"), "playerField");

    add(catalog, QStringLiteral("listRegion"), "versionList");
    add(catalog, QStringLiteral("versionRow"), "versionRow");
    add(catalog, QStringLiteral("previewRegion"), "previewWatch");
    add(catalog, QStringLiteral("installButton"), "installButton");
    add(catalog, QStringLiteral("closeCatalog"), "closeCatalog");
    add(catalog, QStringLiteral("confirmInstall"), "confirmInstall");
    add(catalog, QStringLiteral("cancelInstall"), "cancelInstall");
    return targets;
}

QByteArray compactJson(const QVariantMap &map)
{
    return QJsonDocument(QJsonObject::fromVariantMap(map)).toJson(QJsonDocument::Compact);
}

} // namespace

int main(int argc, char **argv)
{
    QElapsedTimer timer;
    timer.start();
#ifdef Q_OS_LINUX
    // 与维护中的 Qt Widgets 启动器相同：KDE 主题插件可能等待会话服务，按需回退通用主题。
    const bool useGenericTheme = !qEnvironmentVariableIsSet("QT_QPA_PLATFORMTHEME")
        && qEnvironmentVariable("XDG_CURRENT_DESKTOP").split(':').contains("KDE");
    if (useGenericTheme) qputenv("QT_QPA_PLATFORMTHEME", "generic");
#endif
    // 固定 Basic 风格，避免不同桌面的 Controls 主题影响对比。
    qputenv("QT_QUICK_CONTROLS_STYLE", "Basic");
    QGuiApplication app(argc, argv);
#ifdef Q_OS_LINUX
    if (useGenericTheme) qunsetenv("QT_QPA_PLATFORMTHEME");
#endif
    app.setApplicationName("Local Launcher");

    const bool measureStartup = app.arguments().contains("--measure-startup");
    const bool measureRestore = app.arguments().contains("--measure-restore");
    const bool benchCoords = app.arguments().contains("--bench-coords");
    const QString fixture = optionValue(app.arguments(), QStringLiteral("--fixture"));

    QuickBridge bridge;
    CatalogSetup catalogSetup;
    catalogSetup.fetch = httpFetch();
    catalogSetup.cache = CatalogCache::defaults();
    catalogSetup.reuseRoot = qEnvironmentVariable("BENCH_REUSE_ROOT");
    catalogSetup.source = DownloadSourcePolicy::automatic(DownloadSource::Official);
    if (!fixture.isEmpty()) {
        // 基准夹具：只把固定版本清单地址改写到本地服务器，其余 URL 由 httpFetch 正常请求。
        catalogSetup.fetch = [fixture](const QUrl &url, QByteArray *body, QString *error) {
            QUrl target = url;
            if (url.toString()
                == QStringLiteral("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json"))
                target = QUrl(fixture + QStringLiteral("/version_manifest_v2.json"));
            return httpFetch()(target, body, error);
        };
    }
    bridge.setCatalogSetup(catalogSetup);
    // 基准夹具的下载接缝：资产对象在安装代码中固定使用官方 resources 主机，
    // 注入的 DownloadFetch 只把该主机的 URL 改写到本地夹具，其余与生产相同。
    DownloadFetch downloadFetch = httpDownloadFetch();
    if (!fixture.isEmpty()) {
        downloadFetch = [fixture](const QUrl &url, const DownloadResume &resume,
                                  DownloadResponse *response, QString *error) {
            QUrl target = url;
            if (url.host().compare(QStringLiteral("resources.download.minecraft.net"),
                                   Qt::CaseInsensitive) == 0)
                target = QUrl(fixture + QStringLiteral("/assets") + url.path());
            return httpDownloadFetch()(target, resume, response, error);
        };
    }
    InstallSetup install;
    install.fetch = catalogSetup.fetch;
    install.download = downloadFetch;
    install.source = DownloadSourcePolicy::automatic(DownloadSource::Official);
    install.gameRoot = qEnvironmentVariable("BENCH_GAME_ROOT", defaultGameRoot());
    install.javaRoot = qEnvironmentVariable("BENCH_JAVA_ROOT", defaultJavaRoot());
    install.systemJava = qEnvironmentVariable("BENCH_SYSTEM_JAVA",
                                              QStandardPaths::findExecutable(QStringLiteral("java")));
    bridge.setInstallSetup(install);
    bridge.setVersionRefreshDelay(1200);
    bridge.setReportHandler([&timer](const Readiness &report) {
        std::printf("restore report: ready=%d version=%s java=%s issues=%lld at %.2f ms\n",
                    report.ready() ? 1 : 0, qPrintable(report.version),
                    qPrintable(report.javaVersion),
                    static_cast<long long>(report.issues.size()),
                    timer.nsecsElapsed() / 1e6);
        std::fflush(stdout);
    });

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("bridge"), &bridge);
    engine.load(QUrl(QStringLiteral("qrc:/Home.qml")));
    if (engine.rootObjects().isEmpty()) return 1;
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    if (!window) return 1;

    bridge.setWindowIntentHandler([&app, window](WindowIntent intent) {
        switch (intent) {
        case WindowIntent::Keep:
            break;
        case WindowIntent::Hide:
            window->hide();
            break;
        case WindowIntent::Restore:
            window->show();
            window->raise();
            window->requestActivate();
            break;
        case WindowIntent::Quit:
            app.quit();
            break;
        }
    });

    if (measureStartup || measureRestore) {
        auto painted = std::make_shared<bool>(false);
        QObject::connect(window, &QQuickWindow::frameSwapped, &app,
                         [&timer, measureStartup, painted]() {
                             if (*painted) return;
                             *painted = true;
                             std::printf("%s first interactive paint: %.2f ms\n",
                                         qPrintable(QGuiApplication::platformName()),
                                         timer.nsecsElapsed() / 1e6);
                             std::fflush(stdout);
                             if (measureStartup)
                                 QTimer::singleShot(0, qApp, [] { QCoreApplication::quit(); });
                         });
    }

    if (benchCoords) {
        auto *catalog = qobject_cast<QQuickWindow *>(bridge.catalogWindow());
        auto *timerPrint = new QTimer(&app);
        timerPrint->setInterval(80);
        QObject::connect(timerPrint, &QTimer::timeout, &app, [&bridge, window, catalog] {
            static QByteArray lastTargets;
            static QByteArray lastState;
            const auto targets = compactJson(benchTargets(window, catalog));
            if (targets != lastTargets) {
                lastTargets = targets;
                std::printf("BENCH_TARGETS %s\n", targets.constData());
                std::fflush(stdout);
            }
            const auto state = compactJson(bridge.benchState());
            if (state != lastState) {
                lastState = state;
                std::printf("BENCH_STATE %s\n", state.constData());
                std::fflush(stdout);
            }
        });
        timerPrint->start();
    }

    bridge.beginBackgroundRefresh();
    return app.exec();
}
