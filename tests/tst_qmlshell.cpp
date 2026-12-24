#include "homecontroller.h"
#include "onboarding.h"

#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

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
