#include "homecontroller.h"
#include "onboarding.h"
#include "theme.h"

#include <QGuiApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QSignalSpy>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QTest>
#include <QtConcurrentRun>
#include <QFuture>
#include <QFutureWatcher>
#include <QEventLoop>
#include <QTimer>

namespace {
QObject *currentPage(QObject *root)
{
    QObject *pageStack = root->property("pageStack").value<QObject *>();
    return pageStack ? pageStack->property("currentItem").value<QObject *>() : nullptr;
}

QObject *findChildByObjectName(QObject *root, const QString &name)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name)
        return root;
    for (QObject *child : root->children()) {
        if (auto *found = findChildByObjectName(child, name))
            return found;
    }
    return nullptr;
}

QObject *findSummary(QObject *root)
{
    if (!root) return nullptr;
    for (QObject *child : root->findChildren<QObject *>()) {
        if (child->property("summary").isValid()) return child;
    }
    return nullptr;
}
} // namespace

class QmlShellTests : public QObject {
    Q_OBJECT

private slots:
    void loadsKirigamiHomePageWhenOnboardingComplete()
    {
        OnboardingController onboarding;
        HomeController home;
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("needsOnboarding", false);
        engine.rootContext()->setContextProperty("launcher", &onboarding);
        engine.rootContext()->setContextProperty("home", &home);
        engine.rootContext()->setContextProperty("kdeColorScheme", "Breeze");
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY2(!engine.rootObjects().isEmpty(), "Kirigami shell failed to load");
        QObject *root = engine.rootObjects().first();
        QCOMPARE(root->property("onboardingNeeded").toBool(), false);

        QObject *page = currentPage(root);
        QVERIFY(page);
        QCOMPARE(page->objectName(), QString("homePage"));
        QVERIFY(findChildByObjectName(page, "statusLabel"));
        QVERIFY(findChildByObjectName(page, "openClassicButton"));
        QVERIFY(findChildByObjectName(page, "reopenOnboardingButton"));

        QSignalSpy classic(&home, &HomeController::openClassicHomeRequested);
        home.openClassicHome();
        QCOMPARE(classic.count(), 1);

        QSignalSpy changed(root, SIGNAL(onboardingNeededChanged()));
        home.reopenOnboarding();
        QCOMPARE(changed.count(), 1);
        QCOMPARE(root->property("onboardingNeeded").toBool(), true);
        QObject *wizard = currentPage(root);
        QVERIFY(wizard);
        QCOMPARE(wizard->objectName(), QString("onboardingPage"));

        QSignalSpy launchHome(root, SIGNAL(launchHomeRequested()));
        root->setProperty("onboardingNeeded", false);
        QCOMPARE(launchHome.count(), 1);
        QCOMPARE(currentPage(root)->objectName(), QString("homePage"));
    }

    void showsWizardWhenNeededAndSwitchesToHomeOnFinish()
    {
        OnboardingController onboarding;
        HomeController home;
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("needsOnboarding", true);
        engine.rootContext()->setContextProperty("launcher", &onboarding);
        engine.rootContext()->setContextProperty("home", &home);
        engine.rootContext()->setContextProperty("kdeColorScheme", "Breeze");
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY2(!engine.rootObjects().isEmpty(), "Kirigami shell failed to load");
        QObject *root = engine.rootObjects().first();
        QCOMPARE(root->property("onboardingNeeded").toBool(), true);

        QObject *wizard = currentPage(root);
        QVERIFY(wizard);
        QCOMPARE(wizard->objectName(), QString("onboardingPage"));

        QSignalSpy launchHome(root, SIGNAL(launchHomeRequested()));
        QMetaObject::invokeMethod(&onboarding, "finished");
        QCOMPARE(root->property("onboardingNeeded").toBool(), false);
        QObject *page = currentPage(root);
        QVERIFY(page);
        QCOMPARE(page->objectName(), QString("homePage"));
        QVERIFY(launchHome.count() >= 1);
    }

    void onboardingLoginStateIsPersistedAndReflectedOnFinishPage()
    {
        OnboardingController onboarding;
        HomeController home;
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("needsOnboarding", true);
        engine.rootContext()->setContextProperty("launcher", &onboarding);
        engine.rootContext()->setContextProperty("home", &home);
        engine.rootContext()->setContextProperty("kdeColorScheme", "Breeze");
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY2(!engine.rootObjects().isEmpty(), "Kirigami shell failed to load");
        QObject *wizard = currentPage(engine.rootObjects().first());
        QVERIFY(wizard);
        // 跳到「完成」页：summary 需要反映登录结果。
        wizard->setProperty("stepIndex", 4);
        QVERIFY(findSummary(wizard));
        QVERIFY(findSummary(wizard)->property("summary").toString().contains(
                    QStringLiteral("微软账号：未登录")));

        // 与 main.cpp 一样从工作线程排队投递登录状态更新，不得直接跨线程改 GUI 对象。
        QFuture<void> future = QtConcurrent::run([&] {
            QMetaObject::invokeMethod(&onboarding, [&] { onboarding.setLoggedIn(true); },
                                      Qt::QueuedConnection);
        });
        QFutureWatcher<void> watcher;
        QEventLoop loop;
        QObject::connect(&watcher, &QFutureWatcher<void>::finished, &loop, &QEventLoop::quit);
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        timeout.start(5000);
        watcher.setFuture(future);
        loop.exec();
        QTRY_VERIFY_WITH_TIMEOUT(findSummary(wizard) && findSummary(wizard)->property("summary")
                                     .toString().contains(
                                     QStringLiteral("微软账号：已登录")), 5000);
        QVERIFY(onboarding.loggedIn());
        QVERIFY(loadOnboardingSettings().loggedIn);
    }

    void conditionalPagesFollowSetupSchemaAndSettings()
    {
        const QString java = QStandardPaths::findExecutable(QStringLiteral("java"));
        if (java.isEmpty()) QSKIP("No system Java runtime available");

        // 旧版/全新 setup.json：schema=1，条件页全部显示。
        QFile::remove(onboardingSettingsPath());
        {
            OnboardingController legacy;
            QVERIFY(legacy.needJavaPage());
            QVERIFY(legacy.needAppearancePage());
            QVERIFY(legacy.needDownloadPage());
        }
        // schema=2 且 Java、外观、下载源/代理均已设置：只保留登录与完成两页。
        QJsonObject saved;
        saved.insert(QStringLiteral("schema"), 2);
        saved.insert(QStringLiteral("completed"), true);
        saved.insert(QStringLiteral("javaPath"), java);
        saved.insert(QStringLiteral("autoDetectJava"), false);
        saved.insert(QStringLiteral("appearance"), QStringLiteral("dark"));
        saved.insert(QStringLiteral("downloadSourceMode"), 1);
        saved.insert(QStringLiteral("proxyMode"), 1);
        QFile file(onboardingSettingsPath());
        QVERIFY(QDir().mkpath(QFileInfo(file.fileName()).absolutePath()));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write(QJsonDocument(saved).toJson(QJsonDocument::Compact)) > 0);
        file.close();

        OnboardingController configured;
        QCOMPARE(configured.needJavaPage(), false);
        QCOMPARE(configured.needAppearancePage(), false);
        QCOMPARE(configured.needDownloadPage(), false);

        HomeController home;
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("needsOnboarding", true);
        engine.rootContext()->setContextProperty("launcher", &configured);
        engine.rootContext()->setContextProperty("home", &home);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY2(!engine.rootObjects().isEmpty(), "Kirigami shell failed to load");
        QObject *wizard = currentPage(engine.rootObjects().first());
        QVERIFY(wizard);
        QCOMPARE(wizard->property("stepCount").toInt(), 2);
        QCOMPARE(wizard->property("currentStep").value<QVariantMap>()
                     .value(QStringLiteral("title")).toString(),
                 QStringLiteral("微软账号"));

        // 完成页显式要求重新配置 Java：Java 页重新出现。
        configured.showJavaPage();
        QCOMPARE(wizard->property("stepCount").toInt(), 3);
        QCOMPARE(wizard->property("currentStep").value<QVariantMap>()
                     .value(QStringLiteral("title")).toString(),
                 QStringLiteral("Java 运行时"));
    }

    void setupAppearanceOverridesColorScheme()
    {
        auto *hints = QGuiApplication::styleHints();
        QVERIFY(hints);
        const auto originalPalette = QGuiApplication::palette();
        const auto original = hints->colorScheme();
        const auto restore = qScopeGuard([&] {
            kde_theme::applyAppearanceOverride(QStringLiteral("system"));
            QGuiApplication::setPalette(originalPalette);
            hints->setColorScheme(original);
        });

        kde_theme::applyAppearanceOverride(QStringLiteral("dark"));
        QCOMPARE(kde_theme::colorSchemeName(), QStringLiteral("Breeze Dark"));
        QCOMPARE(QGuiApplication::palette().color(QPalette::Window).name(),
                 QStringLiteral("#202326"));
        kde_theme::applyAppearanceOverride(QStringLiteral("light"));
        QCOMPARE(kde_theme::colorSchemeName(), QStringLiteral("Breeze Light"));
        QCOMPARE(QGuiApplication::palette().color(QPalette::Window).name(),
                 QStringLiteral("#efefef"));
        kde_theme::applyAppearanceOverride(QStringLiteral("system"));
        QVERIFY(kde_theme::colorSchemeName() != QStringLiteral("Breeze Light"));
    }
};

int main(int argc, char **argv)
{
    static QTemporaryDir userHome;
    qputenv("HOME", userHome.path().toUtf8());
    qputenv("XDG_DATA_HOME", (userHome.path() + "/share").toUtf8());
    qputenv("XDG_CONFIG_HOME", (userHome.path() + "/config").toUtf8());
    QGuiApplication app(argc, argv);
    QmlShellTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_qmlshell.moc"
