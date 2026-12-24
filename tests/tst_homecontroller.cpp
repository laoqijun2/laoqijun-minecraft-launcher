#include "homecontroller.h"

#include "accounts.h"
#include "credentials.h"
#include "instances.h"
#include "onboarding.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

class HomeControllerTests : public QObject {
    Q_OBJECT

private slots:
    void defaultStateReflectsEmptyLocalSetup()
    {
        HomeController controller;
        QCOMPARE(controller.onboardingCompleted(), false);
        QCOMPARE(controller.instanceCount(), 0);
        QCOMPARE(controller.instanceNames(), QStringList{});
        QCOMPARE(controller.downloadSourceMode(), 0);
        QCOMPARE(controller.appearance(), QString("system"));
        QCOMPARE(controller.accountKind(), QString("离线账号"));
        QVERIFY(!controller.statusText().isEmpty());
        QVERIFY(!controller.colorScheme().isEmpty());
    }

    void reflectsSetupAccountsAndInstances()
    {
        QTemporaryDir versions;
        QVERIFY(versions.isValid());
        const QString versionDir = versions.path() + "/game/versions/1.20.1";
        QVERIFY(QDir().mkpath(versionDir));
        QFile fakeJava(versions.path() + "/java");
        QVERIFY(fakeJava.open(QIODevice::WriteOnly));
        fakeJava.write("#!/bin/sh\n");
        fakeJava.close();

        OnboardingSettings setup;
        setup.completed = true;
        setup.appearance = "dark";
        setup.downloadSourceMode = 2; // 仅 BMCLAPI
        setup.proxyMode = 2;          // 自定义 HTTP
        QString error;
        QVERIFY(saveOnboardingSettings(setup, &error));

        AccountStore accounts;
        QVERIFY(accounts.remember("Steve", &error).isValid());

        InstanceStore instances;
        const auto instance = instances.create(
            {versionDir, "生存世界", versions.path() + "/java"},
            &error);
        QVERIFY2(instance.isValid(), qPrintable(error));

        HomeController controller;
        QCOMPARE(controller.onboardingCompleted(), true);
        QCOMPARE(controller.appearance(), QString("dark"));
        QCOMPARE(controller.downloadSourceMode(), 2);
        QCOMPARE(controller.downloadSourceName(), QString("仅 BMCLAPI"));
        QCOMPARE(controller.proxyName(), QString("HTTP 代理"));
        QCOMPARE(controller.accountName(), QString("Steve"));
        QCOMPARE(controller.accountKind(), QString("离线账号"));
        QCOMPARE(controller.instanceCount(), 1);
        QCOMPARE(controller.instanceNames(), QStringList{"生存世界"});
        QVERIFY(controller.statusText().contains("生存世界"));

        QSignalSpy changed(&controller, &HomeController::changed);
        controller.refresh();
        QCOMPARE(changed.count(), 1);
    }

    void actionsEmitRequests()
    {
        HomeController controller;
        QSignalSpy classic(&controller, &HomeController::openClassicHomeRequested);
        QSignalSpy onboarding(&controller, &HomeController::onboardingRequested);

        controller.openClassicHome();
        controller.reopenOnboarding();
        QCOMPARE(classic.count(), 1);
        QCOMPARE(onboarding.count(), 1);
    }

    void microsoftAccountNameIsShownWithoutLeakingTokens()
    {
        const QString secret = QStringLiteral("SUPER_SECRET_REFRESH_TOKEN");
        CredentialStore store;
        StoredMicrosoftAccount saved;
        saved.key = "msa-key";
        saved.name = "Alex";
        saved.uuid = "msa-key";
        saved.xuid = "xuid-1";
        saved.refreshToken = secret;
        QString error;
        QVERIFY(store.upsertAccount(saved, &error));

        const QString selectionPath =
            QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
            + "/msa-selection.json";
        QFile file(selectionPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(QJsonObject{{"selected", "msa-key"}}).toJson(QJsonDocument::Compact));
        file.close();

        HomeController controller;
        QCOMPARE(controller.accountName(), QString("Alex"));
        QCOMPARE(controller.accountKind(), QString("微软账号"));
        QVERIFY(!controller.statusText().contains(secret));
        QVERIFY(!controller.accountName().contains(secret));
        QVERIFY(!controller.credentialProtection().isEmpty());
    }
};

int main(int argc, char **argv)
{
    static QTemporaryDir userHome;
    qputenv("HOME", userHome.path().toUtf8());
    qputenv("XDG_DATA_HOME", (userHome.path() + "/share").toUtf8());
    qputenv("XDG_CONFIG_HOME", (userHome.path() + "/config").toUtf8());
    QGuiApplication app(argc, argv);
    HomeControllerTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_homecontroller.moc"
