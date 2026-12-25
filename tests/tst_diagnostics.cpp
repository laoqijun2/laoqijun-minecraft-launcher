#include "diagnostics.h"

#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

class TestDiagnostics : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        static QTemporaryDir home;
        QVERIFY(home.isValid());
        qputenv("HOME", home.path().toUtf8());
        qputenv("XDG_DATA_HOME", (home.path() + "/share").toUtf8());
        qputenv("XDG_CONFIG_HOME", (home.path() + "/config").toUtf8());
    }

    void redactsCodesTokensAndQueryParameters()
    {
        diagnostics::clear();
        diagnostics::append(QStringLiteral("auth"),
                            QStringLiteral(
                                "callback http://localhost:46085/?code=SECRET-CODE&state=xyz "
                                "user_code=ABCD-EFGH access_token=TOKENVALUE12345678901234567890"));
        const auto text = diagnostics::recentText();
        QVERIFY(text.contains(QStringLiteral("auth")));
        QVERIFY(!text.contains(QStringLiteral("SECRET-CODE")));
        QVERIFY(!text.contains(QStringLiteral("ABCD-EFGH")));
        QVERIFY(!text.contains(QStringLiteral("TOKENVALUE12345678901234567890")));
        QVERIFY(!text.contains(QStringLiteral("state=xyz")));
        QFile file(diagnostics::logPath());
        QVERIFY(file.exists());
        QCOMPARE(QFileInfo(file).permissions() & (QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                                  | QFileDevice::ReadGroup | QFileDevice::WriteGroup
                                                  | QFileDevice::ReadOther | QFileDevice::WriteOther),
                 QFileDevice::Permissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner));
    }
};

QTEST_GUILESS_MAIN(TestDiagnostics)
#include "tst_diagnostics.moc"
