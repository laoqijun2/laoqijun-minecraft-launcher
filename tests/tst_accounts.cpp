#include "accounts.h"
#include "launch.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

// 保存离线账号与恢复选择只做本地文件读写：本测试工程不链接 Qt Network，
// 因此这条路径不可能依赖网络，断网时同样可用。
#ifdef QT_NETWORK_LIB
#error "离线账号的测试不应链接 Qt Network"
#endif

namespace {
void putFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("fixture file could not be written");
}
}

class AccountTests : public QObject {
    Q_OBJECT

private slots:
    void savedAccountsKeepDistinctStableIdentities()
    {
        QTemporaryDir temp;
        AccountStore store(temp.filePath("accounts.json"));
        QVERIFY(store.accounts().isEmpty());
        QVERIFY(!store.hasSelection());

        QString error;
        const auto alice = store.add(QStringLiteral("Alice"), &error);
        QVERIFY2(alice.isValid(), qPrintable(error));
        QCOMPARE(alice.name, QStringLiteral("Alice"));
        QCOMPARE(alice.uuid, offlineUuid(QStringLiteral("Alice")));

        const auto bob = store.add(QStringLiteral("Bob"), &error);
        QVERIFY2(bob.isValid(), qPrintable(error));
        QVERIFY(alice.uuid != bob.uuid);
        QCOMPARE(store.accounts().size(), 2);

        // 身份与启动时写入游戏的 --uuid 相同；Player 的期望值来自 Java 公式。
        const auto player = store.add(QStringLiteral("Player"), &error);
        QCOMPARE(player.uuid, QStringLiteral("a01e3843-e521-3998-958a-f459800e4d11"));

        // 添加账号不改变当前选择，只有显式选择才切换身份。
        QVERIFY(!store.hasSelection());
    }

    void duplicateNamesReuseTheSamePlayer()
    {
        QTemporaryDir temp;
        AccountStore store(temp.filePath("accounts.json"));
        const auto first = store.remember(QStringLiteral("Steve"));
        QVERIFY(first.isValid());
        QCOMPARE(store.selected().uuid, first.uuid);

        const auto trimmed = store.add(QStringLiteral("  Steve  "));
        QCOMPARE(trimmed.uuid, first.uuid);
        QCOMPARE(store.accounts().size(), 1);
        QCOMPARE(store.accounts().first().name, QStringLiteral("Steve"));

        // Minecraft 的离线身份区分大小写，大小写不同就是另一名玩家。
        const auto lower = store.add(QStringLiteral("steve"));
        QVERIFY(lower.uuid != first.uuid);
        QCOMPARE(store.accounts().size(), 2);
    }

    void selectionSurvivesRestart()
    {
        QTemporaryDir temp;
        const auto path = temp.filePath("accounts.json");
        QString aliceUuid;
        {
            AccountStore store(path);
            aliceUuid = store.add(QStringLiteral("Alice")).uuid;
            const auto bobUuid = store.add(QStringLiteral("Bob")).uuid;
            QVERIFY(store.select(bobUuid));
            QCOMPARE(store.selected().uuid, bobUuid);
        }
        {
            // 重启启动器：只凭本地文件恢复上次的有效选择。
            AccountStore restarted(path);
            QCOMPARE(restarted.accounts().size(), 2);
            QCOMPARE(restarted.selected().name, QStringLiteral("Bob"));
            QVERIFY(restarted.select(aliceUuid));
        }
        {
            AccountStore again(path);
            QCOMPARE(again.selected().name, QStringLiteral("Alice"));
            // 来回切换后每名玩家的身份保持稳定。
            QCOMPARE(again.selected().uuid, offlineUuid(QStringLiteral("Alice")));
            const auto bob = again.accounts().at(1);
            QCOMPARE(bob.uuid, offlineUuid(QStringLiteral("Bob")));
            QVERIFY(bob.uuid != again.selected().uuid);
        }
    }

    void staleSelectionIsNotRestored()
    {
        QTemporaryDir temp;
        const auto path = temp.filePath("accounts.json");
        const auto alice = offlineUuid(QStringLiteral("Alice"));
        putFile(path, QStringLiteral(R"({
            "schema": 1,
            "selected": "00000000-0000-0000-0000-000000000000",
            "accounts": [
              {"name": "Alice", "uuid": "%1"},
              {"name": "Mallory", "uuid": "wrong"},
              {"name": "Alice", "uuid": "%1"}
            ]
        })").arg(alice).toUtf8());
        AccountStore store(path);
        // 身份与玩家名不一致的条目被丢弃，重复条目不会产生第二名玩家。
        QCOMPARE(store.accounts().size(), 1);
        QCOMPARE(store.accounts().first().name, QStringLiteral("Alice"));
        // 过期或未知的选择不会被恢复成别的身份。
        QVERIFY(!store.hasSelection());
        QVERIFY(!store.selected().isValid());
    }

    void failedOperationsKeepTheCurrentSelection()
    {
        QTemporaryDir temp;
        AccountStore store(temp.filePath("accounts.json"));
        const auto alice = store.remember(QStringLiteral("Alice"));
        QVERIFY(alice.isValid());

        QString error;
        QVERIFY(!store.add(QString(), &error).isValid());
        QVERIFY(!error.isEmpty());
        error.clear();
        QVERIFY(!store.add(QStringLiteral("this name is far too long"), &error).isValid());
        QVERIFY(!error.isEmpty());
        error.clear();
        QVERIFY(!store.add(QStringLiteral("has space"), &error).isValid());
        QVERIFY(!error.isEmpty());
        error.clear();
        QVERIFY(!store.select(QStringLiteral("00000000-0000-0000-0000-000000000000"), &error));
        QVERIFY(!error.isEmpty());

        // 任何失败都不会自动换号：微软登录接入后沿用同一条规则，
        // 由玩家决定重试或改选，而不是自动改用离线身份。
        QCOMPARE(store.accounts().size(), 1);
        QCOMPARE(store.selected().uuid, alice.uuid);
    }

    void accountFileStaysInTheIsolatedApplicationData()
    {
        AccountStore store;
        const auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QVERIFY(!base.isEmpty());
        QCOMPARE(QFileInfo(store.filePath()).absolutePath(), base);
        // main() 把 HOME/XDG_DATA_HOME 指向临时目录，测试不会写入真实用户目录。
        QVERIFY2(store.filePath().startsWith(qEnvironmentVariable("XDG_DATA_HOME")),
                 qPrintable(store.filePath()));
        QVERIFY(store.add(QStringLiteral("Alex")).isValid());
        QVERIFY(QFileInfo::exists(store.filePath()));
        QFile file(store.filePath());
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto document = QJsonDocument::fromJson(file.readAll());
        QVERIFY(document.isObject());
        QCOMPARE(document.object().value("selected").toString(), QString());
        QCOMPARE(document.object().value("accounts").toArray().size(), 1);
    }
};

int main(int argc, char **argv)
{
    // 账号文件写在应用数据目录：把 HOME 与 XDG_DATA_HOME 指向临时目录以隔离测试。
    static QTemporaryDir userHome;
    qputenv("HOME", userHome.path().toUtf8());
    qputenv("XDG_DATA_HOME", (userHome.path() + "/share").toUtf8());
    QCoreApplication app(argc, argv);
    AccountTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_accounts.moc"
