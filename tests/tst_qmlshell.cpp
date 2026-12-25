#include "credentials.h"
#include "homecontroller.h"
#include "onboarding.h"
#include "theme.h"

#include <QGuiApplication>
#include <QQuickItem>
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

    void showsWizardWhenNeededAndSwitchesToHomeOnFinish_data()
    {
        QTest::addColumn<bool>("finishWhileSigningIn");
        QTest::newRow("login-before-finish") << false;
        QTest::newRow("login-after-finish") << true;
    }

    void showsWizardWhenNeededAndSwitchesToHomeOnFinish()
    {
        QFETCH(bool, finishWhileSigningIn);
        QTemporaryDir appData;
        QVERIFY(appData.isValid());
        const auto previousDataHome = qgetenv("XDG_DATA_HOME");
        qputenv("XDG_DATA_HOME", appData.path().toUtf8());
        const auto restoreDataHome = qScopeGuard([&] { qputenv("XDG_DATA_HOME", previousDataHome); });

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
        QVERIFY(!home.onboardingCompleted());
        QCOMPARE(home.accountName(), QString("未选择"));
        onboarding.setSignInPending(true);
        if (finishWhileSigningIn)
            onboarding.finish();

        CredentialStore store;
        StoredMicrosoftAccount account;
        account.key = "wizard-account";
        account.uuid = account.key;
        account.name = "Alex";
        account.xuid = "wizard-xuid";
        account.refreshToken = "fixture-refresh-token";
        QString error;
        QVERIFY2(store.upsertAccount(account, &error), qPrintable(error));
        QVERIFY(saveCredentialSelection(account.key));
        onboarding.setSignInPending(false);
        onboarding.setLoggedIn(true);
        emit onboarding.microsoftAccountSaved();
        if (!finishWhileSigningIn)
            onboarding.finish();
        QCOMPARE(root->property("onboardingNeeded").toBool(), false);
        QObject *page = currentPage(root);
        QVERIFY(page);
        QCOMPARE(page->objectName(), QString("homePage"));
        QVERIFY(loadOnboardingSettings().completed);
        QVERIFY(home.onboardingCompleted());
        QCOMPARE(home.accountName(), account.name);
        QCOMPARE(home.accountKind(), QString("微软账号"));
        QCOMPARE(launchHome.count(), 1);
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

    void deviceCodeStatusAndSignalsReachQmlFromWorker()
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
        wizard->setProperty("stepIndex", wizard->property("stepCount").toInt() - 2);
        QTRY_VERIFY(findChildByObjectName(wizard, "deviceCard"));
        QTRY_VERIFY(findChildByObjectName(wizard, "deviceCode"));

        QSignalSpy browser(&onboarding, &OnboardingController::requestMicrosoftSignIn);
        QSignalSpy device(&onboarding, &OnboardingController::requestDeviceCodeSignIn);
        QSignalSpy cancel(&onboarding, &OnboardingController::cancelMicrosoftSignIn);
        QMetaObject::invokeMethod(&onboarding, "signInMicrosoft");
        QCOMPARE(browser.count(), 1);
        QVERIFY(onboarding.signInPending());
        QMetaObject::invokeMethod(&onboarding, "cancelSignIn");
        QCOMPARE(cancel.count(), 1);
        QMetaObject::invokeMethod(&onboarding, "setSignInPending", Q_ARG(bool, false));

        QMetaObject::invokeMethod(&onboarding, "signInWithDeviceCode");
        QCOMPARE(device.count(), 1);

        // 与 main.cpp 一样从工作线程排队投递状态与设备码，QML 必须可见。
        QFuture<void> future = QtConcurrent::run([&] {
            QMetaObject::invokeMethod(&onboarding, [&] {
                onboarding.setStatus(QStringLiteral("正在等待设备码授权…"));
                onboarding.setDeviceCode(QStringLiteral("ABCD-EFGH"),
                                          QStringLiteral("https://www.microsoft.com/link"),
                                          600);
            }, Qt::QueuedConnection);
        });
        future.waitForFinished();
        QTRY_COMPARE(onboarding.deviceCode(), QStringLiteral("ABCD-EFGH"));
        QTRY_COMPARE(onboarding.deviceVerificationUri(),
                     QStringLiteral("https://www.microsoft.com/link"));
        QTRY_COMPARE(onboarding.deviceCodeExpiresIn(), 600);
        QTRY_VERIFY(onboarding.deviceCodeMode());
        QObject *codeLabel = findChildByObjectName(wizard, "deviceCode");
        QVERIFY(codeLabel);
        QTRY_COMPARE(codeLabel->property("text").toString(), QStringLiteral("ABCD-EFGH"));
        auto *card = qobject_cast<QQuickItem *>(findChildByObjectName(wizard, "deviceCard"));
        auto *codeItem = qobject_cast<QQuickItem *>(codeLabel);
        QVERIFY(card);
        QVERIFY(codeItem);
        // 关键回归：AbstractCard 必须把 contentItem 计入高度，子元素不能堆在 y=0。
        QTRY_VERIFY(card->height() > 50);
        QVERIFY(codeItem->y() > 0);
        QVERIFY(codeItem->height() > 20);
        QVERIFY(findChildByObjectName(wizard, "copyDeviceCode"));
        QVERIFY(findChildByObjectName(wizard, "openDeviceUri"));
        // 状态文本只显示一次，且登录进行中只有一个「取消登录」按钮。
        int statusLabels = 0;
        int cancelButtons = 0;
        for (QObject *child : wizard->findChildren<QObject *>()) {
            const auto labelText = child->property("text").toString();
            if (child->objectName() == QStringLiteral("wizardStatusLabel")
                && labelText.contains(QStringLiteral("正在等待设备码授权")))
                ++statusLabels;
            if (QString::fromLatin1(child->metaObject()->className()).contains("Button")
                && labelText == QStringLiteral("取消登录"))
                ++cancelButtons;
        }
        QCOMPARE(statusLabels, 1);
        QCOMPARE(cancelButtons, 1);
        auto *browserButton = findChildByObjectName(wizard, "browserSignInButton");
        auto *cancelButton = findChildByObjectName(wizard, "cancelSignInButton");
        QVERIFY(browserButton && cancelButton);
        QVERIFY(!browserButton->property("enabled").toBool());
        QVERIFY(cancelButton->property("visible").toBool());
        // 复制代码等状态更新不得把倒计时拨回初始值。
        QObject *loginPage = nullptr;
        for (QObject *child : wizard->findChildren<QObject *>()) {
            if (child->property("remainingSeconds").isValid()) {
                loginPage = child;
                break;
            }
        }
        QVERIFY(loginPage);
        QCOMPARE(loginPage->property("remainingSeconds").toInt(), 600);
        QTRY_VERIFY(onboarding.statusText().contains(QStringLiteral("设备码授权")));
        QTest::qWait(1200);
        const int beforeCopy = loginPage->property("remainingSeconds").toInt();
        QVERIFY(beforeCopy < 600);
        QMetaObject::invokeMethod(&onboarding, "copyDeviceCode");
        QVERIFY(loginPage->property("remainingSeconds").toInt() <= beforeCopy);
        QMetaObject::invokeMethod(&onboarding, "clearDeviceCode");
        QVERIFY(!onboarding.deviceCodeMode());
    }

    void finishPageSummaryCardHasPositiveHeight()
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
        wizard->setProperty("stepIndex", wizard->property("stepCount").toInt() - 1);
        auto *card = qobject_cast<QQuickItem *>(findChildByObjectName(wizard, "summaryCard"));
        auto *summary = qobject_cast<QQuickItem *>(findChildByObjectName(wizard, "summaryLabel"));
        QVERIFY(card && summary);
        QTRY_VERIFY(card->height() > 40);
        QVERIFY(summary->height() > 20);
        QVERIFY(summary->y() >= 0);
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
