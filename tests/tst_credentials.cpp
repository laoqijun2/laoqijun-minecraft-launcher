#include "credentials.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

#ifdef Q_OS_UNIX
#  include <sys/stat.h>
#endif

// 本测试工程定义 LAUNCHER_NO_KEYCHAIN，刻意关闭 QtKeychain 路径，
// 确定性覆盖 ADR-0003 的本地 AES-256-GCM 回退存储。
#ifndef LAUNCHER_NO_KEYCHAIN
#error "凭据测试必须定义 LAUNCHER_NO_KEYCHAIN 以固定本地加密路径"
#endif

namespace {
constexpr auto kSentinelToken = "SENTINEL_REFRESH_TOKEN_DO_NOT_LEAK_9f8e7d";
constexpr auto kSentinelToken2 = "SECOND_SENTINEL_REFRESH_TOKEN_4c1b2a";

StoredMicrosoftAccount makeAccount(const QString &key, const QString &name,
                                   const QString &token, const QString &uuid)
{
    StoredMicrosoftAccount account;
    account.key = key;
    account.name = name;
    account.uuid = uuid;
    account.xuid = QStringLiteral("2533274800000001");
    account.refreshToken = token;
    return account;
}

void putFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("fixture file could not be written");
}

void flipByte(const QString &path, int offset)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadWrite)) qFatal("fixture file could not be opened");
    QByteArray bytes = file.readAll();
    if (offset < 0 || offset >= bytes.size()) qFatal("fixture offset out of range");
    bytes[offset] = static_cast<char>(bytes.at(offset) ^ 0x01);
    file.seek(0);
    if (file.write(bytes) != bytes.size()) qFatal("fixture file could not be written");
}

void assertRedacted(const QString &error)
{
    QVERIFY(!error.isEmpty());
    QVERIFY(!error.contains(QLatin1String(kSentinelToken)));
    QVERIFY(!error.contains(QLatin1String(kSentinelToken2)));
    QVERIFY(!error.contains(QStringLiteral("refreshToken")));
}
}

class CredentialTests : public QObject {
    Q_OBJECT

private slots:
    void jsonRoundTrip()
    {
        auto original = makeAccount(QStringLiteral("uuid-1"), QStringLiteral("Steve"),
                                          QLatin1String(kSentinelToken),
                                          QStringLiteral("00000000-0000-4000-8000-000000000001"));
        original.updatedAt = QDateTime::fromString(QStringLiteral("2026-12-24T10:20:30.456Z"),
                                                   Qt::ISODateWithMs);
        const auto json = original.toJson();
        QCOMPARE(json.value(QStringLiteral("key")).toString(), original.key);
        QCOMPARE(json.value(QStringLiteral("refreshToken")).toString(), original.refreshToken);
        QCOMPARE(json.value(QStringLiteral("updatedAt")).toString(),
                 QStringLiteral("2026-12-24T10:20:30.456Z"));

        const auto restored = StoredMicrosoftAccount::fromJson(json);
        QCOMPARE(restored.key, original.key);
        QCOMPARE(restored.name, original.name);
        QCOMPARE(restored.uuid, original.uuid);
        QCOMPARE(restored.xuid, original.xuid);
        QCOMPARE(restored.refreshToken, original.refreshToken);
        QCOMPARE(restored.updatedAt, original.updatedAt);

        const auto empty = StoredMicrosoftAccount::fromJson(QJsonObject{});
        QVERIFY(empty.key.isEmpty());
        QVERIFY(empty.refreshToken.isEmpty());
        QVERIFY(!empty.updatedAt.isValid());
    }

    void emptyStoreLoadsWithoutCreatingFiles()
    {
        QTemporaryDir temp;
        CredentialStore store(temp.path());
        QCOMPARE(store.protectionLevel(), QStringLiteral("local-encrypted"));
        QVERIFY(!store.useSystemStore());

        QVector<StoredMicrosoftAccount> accounts;
        QString error;
        QVERIFY2(store.loadAccounts(&accounts, &error), qPrintable(error));
        QVERIFY(accounts.isEmpty());
        QVERIFY(!QFile::exists(temp.filePath(QStringLiteral("master.key"))));
        QVERIFY(!QFile::exists(temp.filePath(QStringLiteral("accounts.enc"))));
    }

    void upsertLoadAndRemove()
    {
        QTemporaryDir temp;
        QString error;
        const auto alice = makeAccount(QStringLiteral("home-alice"), QStringLiteral("Alice"),
                                       QLatin1String(kSentinelToken),
                                       QStringLiteral("00000000-0000-4000-8000-000000000001"));
        const auto bob = makeAccount(QStringLiteral("home-bob"), QStringLiteral("Bob"),
                                     QLatin1String(kSentinelToken2),
                                     QStringLiteral("00000000-0000-4000-8000-000000000002"));
        {
            CredentialStore store(temp.path());
            QVERIFY2(store.upsertAccount(alice, &error), qPrintable(error));
            QVERIFY2(store.upsertAccount(bob, &error), qPrintable(error));

            QVector<StoredMicrosoftAccount> loaded;
            QVERIFY2(store.loadAccounts(&loaded, &error), qPrintable(error));
            QCOMPARE(loaded.size(), 2);
            QCOMPARE(loaded.at(0).key, alice.key);
            QCOMPARE(loaded.at(0).refreshToken, alice.refreshToken);
            QVERIFY(loaded.at(0).updatedAt.isValid());
            QCOMPARE(loaded.at(1).key, bob.key);
            QCOMPARE(loaded.at(1).refreshToken, bob.refreshToken);
        }
        {
            // 换一个实例重新打开：重启后刷新令牌与身份都保留。
            CredentialStore restarted(temp.path());
            QVector<StoredMicrosoftAccount> loaded;
            QVERIFY2(restarted.loadAccounts(&loaded, &error), qPrintable(error));
            QCOMPARE(loaded.size(), 2);
            QCOMPARE(loaded.at(0).name, QStringLiteral("Alice"));
            QCOMPARE(loaded.at(0).xuid, alice.xuid);
            QCOMPARE(loaded.at(0).refreshToken, QLatin1String(kSentinelToken));
            QCOMPARE(loaded.at(1).refreshToken, QLatin1String(kSentinelToken2));
        }
        {
            CredentialStore store(temp.path());
            auto refreshed = alice;
            refreshed.name = QStringLiteral("AliceNew");
            refreshed.refreshToken = QStringLiteral("ROTATED_TOKEN_VALUE");
            QVERIFY2(store.upsertAccount(refreshed, &error), qPrintable(error));

            QVector<StoredMicrosoftAccount> loaded;
            QVERIFY2(store.loadAccounts(&loaded, &error), qPrintable(error));
            QCOMPARE(loaded.size(), 2); // 同名 key 更新，不产生重复账号
            QCOMPARE(loaded.at(0).key, alice.key);
            QCOMPARE(loaded.at(0).name, QStringLiteral("AliceNew"));
            QCOMPARE(loaded.at(0).refreshToken, QStringLiteral("ROTATED_TOKEN_VALUE"));
            QCOMPARE(loaded.at(1).key, bob.key);

            QVERIFY2(store.removeAccount(alice.key, &error), qPrintable(error));
            QVERIFY2(store.loadAccounts(&loaded, &error), qPrintable(error));
            QCOMPARE(loaded.size(), 1);
            QCOMPARE(loaded.at(0).key, bob.key);

            // 删除最后一个账号后清空持久化载荷。
            QVERIFY2(store.removeAccount(bob.key, &error), qPrintable(error));
            QVERIFY2(store.loadAccounts(&loaded, &error), qPrintable(error));
            QVERIFY(loaded.isEmpty());
            QVERIFY(!QFile::exists(temp.filePath(QStringLiteral("accounts.enc"))));
        }
        {
            CredentialStore restarted(temp.path());
            QVector<StoredMicrosoftAccount> loaded;
            QVERIFY2(restarted.loadAccounts(&loaded, &error), qPrintable(error));
            QVERIFY(loaded.isEmpty());
        }
    }

    void saveAccountsEmptyRemovesPayload()
    {
        QTemporaryDir temp;
        CredentialStore store(temp.path());
        QString error;
        const auto account = makeAccount(QStringLiteral("only-key"), QStringLiteral("Steve"),
                                         QLatin1String(kSentinelToken), QStringLiteral("uuid-1"));
        QVERIFY2(store.upsertAccount(account, &error), qPrintable(error));
        QVERIFY(QFile::exists(temp.filePath(QStringLiteral("accounts.enc"))));

        QVERIFY2(store.saveAccounts({}, &error), qPrintable(error));
        QVERIFY(!QFile::exists(temp.filePath(QStringLiteral("accounts.enc"))));

        QVector<StoredMicrosoftAccount> loaded;
        QVERIFY2(store.loadAccounts(&loaded, &error), qPrintable(error));
        QVERIFY(loaded.isEmpty());
    }

    void tamperDetection()
    {
        QTemporaryDir temp;
        const QString path = temp.filePath(QStringLiteral("accounts.enc"));
        CredentialStore store(temp.path());
        QString error;
        const auto account = makeAccount(QStringLiteral("key-1"), QStringLiteral("Steve"),
                                         QLatin1String(kSentinelToken), QStringLiteral("uuid-1"));
        QVERIFY2(store.upsertAccount(account, &error), qPrintable(error));
        const QByteArray original = [&path]() {
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) qFatal("cannot read accounts.enc");
            return file.readAll();
        }();
        QVERIFY(original.size() > 28);
        // 布局：12 字节 IV + 16 字节 GCM 标签 + JSON 密文。
        QVector<StoredMicrosoftAccount> savedAccounts;
        QVERIFY2(store.loadAccounts(&savedAccounts, &error), qPrintable(error));
        QCOMPARE(savedAccounts.size(), 1);
        QCOMPARE(original.size(), 12 + 16
                 + QJsonDocument(QJsonArray{savedAccounts.at(0).toJson()})
                       .toJson(QJsonDocument::Compact).size());

        struct Case { const char *name; int kind; };
        const Case cases[] = {{"ciphertext", 0}, {"tag", 1}, {"iv", 2}, {"truncated", 3}};
        for (const auto &item : cases) {
            QByteArray tampered = original;
            switch (item.kind) {
            case 0: flipByte(path, tampered.size() - 1); break;
            case 1: flipByte(path, 12); break;
            case 2: flipByte(path, 0); break;
            case 3: tampered.chop(4); break;
            }
            if (item.kind == 3) putFile(path, tampered);

            QVector<StoredMicrosoftAccount> loaded;
            QString tamperError;
            QVERIFY2(!store.loadAccounts(&loaded, &tamperError), item.name);
            QVERIFY(loaded.isEmpty());
            assertRedacted(tamperError);
        }
    }

    void masterKeyPermissionsAndNoPlaintext()
    {
        QTemporaryDir temp;
        CredentialStore store(temp.path());
        QString error;
        const auto account = makeAccount(QStringLiteral("key-perm"), QStringLiteral("Alex"),
                                         QLatin1String(kSentinelToken), QStringLiteral("uuid-perm"));
        QVERIFY2(store.upsertAccount(account, &error), qPrintable(error));

        const QString keyPath = temp.filePath(QStringLiteral("master.key"));
        const QString dataPath = temp.filePath(QStringLiteral("accounts.enc"));
        const QFileInfo keyInfo(keyPath);
        const QFileInfo dataInfo(dataPath);
        const auto ownerOnly = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
        const auto wide = QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup
                        | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther;
        QCOMPARE(keyInfo.permissions() & ownerOnly, ownerOnly);
        QCOMPARE(keyInfo.permissions() & wide, QFileDevice::Permissions{});
        QCOMPARE(dataInfo.permissions() & ownerOnly, ownerOnly);
        QCOMPARE(dataInfo.permissions() & wide, QFileDevice::Permissions{});
#ifdef Q_OS_UNIX
        // 直接核对 POSIX 模式位 0600，而不是仅依赖 Qt 的权限别名。
        struct stat keyStat = {};
        QCOMPARE(::stat(QFile::encodeName(keyPath).constData(), &keyStat), 0);
        QCOMPARE(keyStat.st_mode & 0777, 0600);
        struct stat dataStat = {};
        QCOMPARE(::stat(QFile::encodeName(dataPath).constData(), &dataStat), 0);
        QCOMPARE(dataStat.st_mode & 0777, 0600);
#endif

        const QByteArray keyBytes = [&keyPath]() {
            QFile file(keyPath);
            if (!file.open(QIODevice::ReadOnly)) qFatal("cannot read master.key");
            return file.readAll();
        }();
        QCOMPARE(keyBytes.size(), 32);
        const QByteArray dataBytes = [&dataPath]() {
            QFile file(dataPath);
            if (!file.open(QIODevice::ReadOnly)) qFatal("cannot read accounts.enc");
            return file.readAll();
        }();
        QVERIFY(!dataBytes.contains(QByteArray(kSentinelToken)));
        QVERIFY(!dataBytes.contains(QByteArray("Alex")));
        QVERIFY(!dataBytes.contains(QByteArray("key-perm")));
        QVERIFY(!keyBytes.contains(QByteArray(kSentinelToken)));

        // 再次写入复用同一主密钥，但使用新的随机 IV。
        auto updated = account;
        updated.refreshToken = QStringLiteral("ANOTHER_TOKEN_VALUE");
        QVERIFY2(store.upsertAccount(updated, &error), qPrintable(error));
        QFile keyAgain(keyPath);
        QVERIFY(keyAgain.open(QIODevice::ReadOnly));
        QCOMPARE(keyAgain.readAll(), keyBytes);
        QFile dataAgain(dataPath);
        QVERIFY(dataAgain.open(QIODevice::ReadOnly));
        QVERIFY(dataAgain.readAll() != dataBytes);
    }

    void errorRedactionAndInvalidInputs()
    {
        QTemporaryDir temp;
        CredentialStore store(temp.path());
        QString error;
        const auto account = makeAccount(QStringLiteral("key-redact"), QStringLiteral("Redact"),
                                         QLatin1String(kSentinelToken), QStringLiteral("uuid-redact"));
        QVERIFY2(store.upsertAccount(account, &error), qPrintable(error));

        QVERIFY(!store.upsertAccount({}, &error));
        assertRedacted(error);
        QVERIFY(!store.removeAccount({}, &error));
        assertRedacted(error);
        QVERIFY(!store.loadAccounts(nullptr, &error));
        assertRedacted(error);

        // 主密钥损坏：拒绝解密，不泄露载荷内容。
        const QString keyPath = temp.filePath(QStringLiteral("master.key"));
        putFile(keyPath, QByteArray(10, 'x'));
        QVector<StoredMicrosoftAccount> loaded;
        QVERIFY(!store.loadAccounts(&loaded, &error));
        QVERIFY(loaded.isEmpty());
        assertRedacted(error);

        // 主密钥权限过宽：拒绝读取。
        QFile::setPermissions(keyPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                      | QFileDevice::ReadOther);
        QVERIFY(!store.loadAccounts(&loaded, &error));
        assertRedacted(error);
        QVERIFY(error.contains(QStringLiteral("权限")));
    }

    void preferSystemStoreAndCacheReset()
    {
        QTemporaryDir temp;
        CredentialStore store(temp.path());
        QString error;
        store.setPreferSystemStore(true);
        QCOMPARE(store.protectionLevel(), QStringLiteral("local-encrypted"));
        QVERIFY(!store.useSystemStore());
        store.setPreferSystemStore(false);
        QCOMPARE(store.protectionLevel(), QStringLiteral("local-encrypted"));
        QVERIFY(!store.useSystemStore());
        store.forgetPasswordCache();

        const auto account = makeAccount(QStringLiteral("key-cache"), QStringLiteral("Cache"),
                                         QLatin1String(kSentinelToken), QStringLiteral("uuid-cache"));
        QVERIFY2(store.upsertAccount(account, &error), qPrintable(error));
        QVERIFY2(store.removeAccount(QStringLiteral("unknown-key"), &error), qPrintable(error));
        store.forgetPasswordCache();

        QVector<StoredMicrosoftAccount> loaded;
        QVERIFY2(store.loadAccounts(&loaded, &error), qPrintable(error));
        QCOMPARE(loaded.size(), 1);
        QCOMPARE(loaded.at(0).refreshToken, QLatin1String(kSentinelToken));
    }
};

QTEST_MAIN(CredentialTests)
#include "tst_credentials.moc"
