#include "accountscontroller.h"

#include "appcontroller.h"
#include "auth.h"
#include "credentials.h"
#include "launch.h"

#include <QGuiApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QUrlQuery>
#include <QtTest>

#include <atomic>
#include <condition_variable>
#include <mutex>

namespace {

struct TempHome {
    QTemporaryDir dir;
    QByteArray oldHome;
    QByteArray oldXdg;
    bool hadHome = false;
    bool hadXdg = false;

    TempHome()
    {
        hadHome = qEnvironmentVariableIsSet("HOME");
        hadXdg = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        oldHome = qgetenv("HOME");
        oldXdg = qgetenv("XDG_DATA_HOME");
        qputenv("HOME", dir.path().toUtf8());
        qputenv("XDG_DATA_HOME", (dir.path() + "/share").toUtf8());
    }
    ~TempHome()
    {
        if (hadHome) qputenv("HOME", oldHome); else qunsetenv("HOME");
        if (hadXdg) qputenv("XDG_DATA_HOME", oldXdg); else qunsetenv("XDG_DATA_HOME");
    }
};

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return file.write(bytes) == bytes.size();
}

QString appDataPath(const QString &name)
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/" + name;
}

void respondJson(AuthResponse *response, int status, const QJsonObject &object)
{
    response->status = status;
    response->body = QJsonDocument(object).toJson(QJsonDocument::Compact);
}

// 本地回调模拟：wait() 立即返回浏览器接缝准备好的重定向结果。
class FakeCallback : public AuthCallback {
public:
    QUrl uri = QUrl("http://127.0.0.1:38251/callback");
    QUrl redirect;
    QString error;
    bool cancelled = false;

    QUrl redirectUri() const override { return uri; }
    AuthCallbackResult wait() override
    {
        started.store(true);
        AuthCallbackResult result;
        result.redirect = redirect;
        result.error = error;
        result.cancelled = cancelled;
        return result;
    }
    void cancel() override { cancelled = true; }

    std::atomic_bool started{false};
};

// 阻塞等待直到取消：验证取消/退出不必等浏览器回调超时。
class BlockingCallback : public AuthCallback {
public:
    QUrl uri = QUrl("http://127.0.0.1:38251/callback");

    QUrl redirectUri() const override { return uri; }
    AuthCallbackResult wait() override
    {
        started.store(true);
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait_for(lock, std::chrono::seconds(10), [this] { return cancelled.load(); });
        AuthCallbackResult result;
        result.cancelled = cancelled.load();
        if (!result.cancelled) result.error = "等待超时";
        return result;
    }
    void cancel() override
    {
        cancelled.store(true);
        cv.notify_all();
    }

    std::atomic_bool started{false};
    std::atomic_bool cancelled{false};
    std::mutex mutex;
    std::condition_variable cv;
};

// 录制发往官方服务的请求，注入可控响应与虚构浏览器/本地回调；不联网。
class FakeMicrosoft {
public:
    QMutex mutex;
    QList<AuthRequest> requests;
    QList<QUrl> browserUrls;
    MicrosoftAppConfig config;
    QString callbackUri = "http://127.0.0.1:38251/callback";
    QString verificationUri = "https://www.microsoft.com/link";
    QByteArray microsoftToken = "fake-microsoft-token";
    QByteArray minecraftToken = "fake-minecraft-token";
    QByteArray refreshToken = "fake-refresh-token";
    QString profileName = "Alex";
    QString profileId = "0123456789abcdef0123456789abcdef";
    bool networkFailure = false;
    bool listenerUnavailable = false;
    bool refreshFails = false;
    int deviceTokenDelayMs = 0;
    int deviceExpiresIn = 30;
    std::shared_ptr<FakeCallback> callback;

    FakeMicrosoft() { config.clientId = "fake-client-id"; }

    MicrosoftAuthSetup setup()
    {
        MicrosoftAuthSetup result;
        result.config = config;
        result.http = [this](const AuthRequest &request, AuthResponse *response) {
            QMutexLocker lock(&mutex);
            requests.append(request);
            if (networkFailure) {
                response->error = "模拟网络不可达";
                return false;
            }
            return answer(request, response);
        };
        result.browser = [this](const QUrl &url) {
            QMutexLocker lock(&mutex);
            browserUrls.append(url);
            if (callback && url.path().endsWith("/authorize")) {
                const QUrlQuery query(url);
                callback->redirect =
                    QUrl(callbackUri + "?code=fake-authorization-code&state="
                         + query.queryItemValue("state", QUrl::FullyDecoded));
            }
            return true;
        };
        result.callback = [this](QString *error) -> std::shared_ptr<AuthCallback> {
            QMutexLocker lock(&mutex);
            if (listenerUnavailable) {
                if (error) *error = "监听端口被占用";
                return {};
            }
            callback = std::make_shared<FakeCallback>();
            callback->uri = QUrl(callbackUri);
            return callback;
        };
        return result;
    }

    QList<AuthRequest> recorded()
    {
        QMutexLocker lock(&mutex);
        return requests;
    }
    QList<QUrl> opened()
    {
        QMutexLocker lock(&mutex);
        return browserUrls;
    }

private:
    bool answer(const AuthRequest &request, AuthResponse *response)
    {
        const auto host = request.url.host();
        const auto path = request.url.path();
        if (path.endsWith("/devicecode")) {
            respondJson(response, 200,
                        QJsonObject{{"device_code", "fake-device-code"},
                                    {"user_code", "FAKE-CODE"},
                                    {"verification_uri", verificationUri},
                                    {"expires_in", deviceExpiresIn},
                                    {"interval", 0}});
            return true;
        }
        if (path.endsWith("/oauth2/v2.0/token")) {
            if (request.body.contains("grant_type=refresh_token") && refreshFails) {
                response->status = 401;
                response->body = "{\"error\":\"invalid_grant\"}";
                return true;
            }
            if (deviceTokenDelayMs > 0 && request.body.contains("device_code"))
                QThread::msleep(deviceTokenDelayMs);
            respondJson(response, 200,
                        QJsonObject{{"access_token", QString::fromLatin1(microsoftToken)},
                                    {"refresh_token", QString::fromLatin1(refreshToken)}});
            return true;
        }
        if (host == "user.auth.xboxlive.com" || host == "xsts.auth.xboxlive.com") {
            respondJson(response, 200,
                        QJsonObject{{"Token", "fake-xsts-token"},
                                    {"DisplayClaims",
                                     QJsonObject{{"xui", QJsonArray{QJsonObject{
                                         {"uhs", "fake-uhs"}, {"xid", "fake-xuid"}}}}}}});
            return true;
        }
        if (path.endsWith("/authentication/login_with_xbox")) {
            respondJson(response, 200,
                        QJsonObject{{"access_token", QString::fromLatin1(minecraftToken)}});
            return true;
        }
        if (path.endsWith("/entitlements/mcstore")) {
            respondJson(response, 200,
                        QJsonObject{{"items", QJsonArray{QJsonObject{{"name", "game_minecraft"}}}}});
            return true;
        }
        if (path.endsWith("/minecraft/profile")) {
            respondJson(response, 200,
                        QJsonObject{{"id", profileId}, {"name", profileName}});
            return true;
        }
        response->status = 404;
        return true;
    }
};

const QString kUuidA = "0123456789abcdef0123456789abcdef";
const QString kUuidB = "fedcba9876543210fedcba9876543210";

void seedMicrosoftAccount(const QString &key, const QString &uuid, const QString &name,
                          const QString &refreshToken, bool select)
{
    StoredMicrosoftAccount account;
    account.key = key;
    account.name = name;
    account.uuid = uuid;
    account.xuid = "xuid-" + name;
    account.refreshToken = refreshToken;
    CredentialStore store;
    QString error;
    QVERIFY2(store.upsertAccount(account, &error), qPrintable(error));
    if (select) QVERIFY(saveCredentialSelection(key));
}

} // namespace

class AccountsControllerTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        qunsetenv("LAUNCHER_SOURCE");
    }

    // ---- 离线账号 ----
    void offlineAccountCreateSelectRenameDelete()
    {
        TempHome home;
        AccountsController ctrl;
        QSignalSpy identitySpy(&ctrl, &AccountsController::currentIdentityChanged);
        QSignalSpy accountsSpy(&ctrl, &AccountsController::accountsChanged);
        QCOMPARE(ctrl.currentAccountKind(), QString("none"));
        QCOMPARE(ctrl.currentAccountName(), QString());
        QCOMPARE(ctrl.selectedAccountKey(), QString());
        QCOMPARE(ctrl.offlineAccounts(), QStringList());
        QCOMPARE(ctrl.currentIdentity().username, QString());
        QCOMPARE(ctrl.currentIdentity().online, false);
        QCOMPARE(ctrl.signedInMicrosoft(), false);
        QCOMPARE(ctrl.credentialProtection(), QString("disabled"));
        QVERIFY(ctrl.credentialProtectionText().contains("未启用"));

        QVERIFY(ctrl.createOrSelectOfflineAccount("Alice"));
        QCOMPARE(ctrl.offlineAccounts(), QStringList{"Alice"});
        QCOMPARE(ctrl.currentAccountKind(), QString("offline"));
        QCOMPARE(ctrl.currentAccountName(), QString("Alice"));
        QCOMPARE(ctrl.selectedAccountKey(), offlineUuid("Alice"));
        QVERIFY(ctrl.currentIdentity().username == "Alice");
        QCOMPARE(ctrl.currentIdentity().online, false);
        QCOMPARE(ctrl.currentIdentity().uuid, QString());
        QVERIFY(ctrl.statusText().contains("已保存离线账号 Alice"));
        QCOMPARE(ctrl.failureText(), QString());
        QVERIFY(identitySpy.count() >= 1);
        QVERIFY(accountsSpy.count() >= 1);
        const auto list = ctrl.offlineAccountList();
        QCOMPARE(list.size(), 1);
        QCOMPARE(list.first().toMap().value("name").toString(), QString("Alice"));
        QCOMPARE(list.first().toMap().value("selected").toBool(), true);

        // 新建第二个并选中（首尾空白被裁剪）；同名复用不产生第二个身份。
        QVERIFY(ctrl.createOrSelectOfflineAccount("  Bob  "));
        QCOMPARE(ctrl.offlineAccounts(), (QStringList{"Alice", "Bob"}));
        QCOMPARE(ctrl.currentAccountName(), QString("Bob"));
        QVERIFY(ctrl.statusText().contains("已保存离线账号 Bob"));
        QVERIFY(ctrl.createOrSelectOfflineAccount("Alice"));
        QCOMPARE(ctrl.offlineAccounts().size(), 2);
        QCOMPARE(ctrl.currentAccountName(), QString("Alice"));
        QVERIFY(ctrl.statusText().contains("已切换到离线账号 Alice"));
        QCOMPARE(AccountStore().accounts().size(), 2);
        QCOMPARE(AccountStore().selected().name, QString("Alice"));

        // 校验：空、过长、含空白都拒绝且不改变选择。
        QVERIFY(!ctrl.createOrSelectOfflineAccount("   "));
        QVERIFY(ctrl.failureText().contains("1–16"));
        QVERIFY(!ctrl.failureSuggestion().isEmpty());
        QCOMPARE(ctrl.currentAccountName(), QString("Alice"));
        QVERIFY(!ctrl.createOrSelectOfflineAccount("has space"));
        QVERIFY(ctrl.failureText().contains("1–16"));
        QVERIFY(!ctrl.createOrSelectOfflineAccount(QString(17, 'x')));
        QVERIFY(ctrl.failureText().contains("1–16"));
        QCOMPARE(ctrl.offlineAccounts().size(), 2);
        QCOMPARE(ctrl.currentAccountName(), QString("Alice"));

        // 重命名：uuid 随玩家名变化，选择跟随到新名；旧账号消失。
        const QString aliceUuid = offlineUuid("Alice");
        const QString bobUuid = offlineUuid("Bob");
        QVERIFY(ctrl.renameOfflineAccount(aliceUuid, "Alicia"));
        QVERIFY(ctrl.offlineAccounts().contains("Alicia"));
        QVERIFY(!ctrl.offlineAccounts().contains("Alice"));
        QCOMPARE(ctrl.offlineAccounts().size(), 2);
        QCOMPARE(ctrl.currentAccountName(), QString("Alicia"));
        QCOMPARE(ctrl.selectedAccountKey(), offlineUuid("Alicia"));
        QCOMPARE(ctrl.currentIdentity().username, QString("Alicia"));
        QVERIFY(ctrl.statusText().contains("重命名"));
        QVERIFY(ctrl.failureText().isEmpty());
        QCOMPARE(AccountStore().selected().name, QString("Alicia"));
        // 重命名到已存在账号：拒绝，不丢账号。
        QVERIFY(!ctrl.renameOfflineAccount(offlineUuid("Alicia"), "Bob"));
        QVERIFY(ctrl.failureText().contains("同名"));
        QCOMPARE(ctrl.offlineAccounts().size(), 2);
        QCOMPARE(ctrl.currentAccountName(), QString("Alicia"));
        // 非法新名拒绝。
        QVERIFY(!ctrl.renameOfflineAccount(offlineUuid("Alicia"), " "));
        QVERIFY(ctrl.failureText().contains("1–16"));
        // 未知账号拒绝。
        QVERIFY(!ctrl.renameOfflineAccount("no-such-uuid", "X"));
        QVERIFY(ctrl.failureText().contains("没有保存过"));

        // 删除非当前账号：当前选择不变。
        QVERIFY(ctrl.removeOfflineAccount(offlineUuid("Bob")));
        QCOMPARE(ctrl.offlineAccounts(), QStringList{"Alicia"});
        QCOMPARE(ctrl.currentAccountName(), QString("Alicia"));
        QVERIFY(ctrl.statusText().contains("已删除离线账号 Bob"));
        // 删除当前账号：允许空选择，不自动改用别的身份。
        QVERIFY(ctrl.removeOfflineAccount(offlineUuid("Alicia")));
        QCOMPARE(ctrl.offlineAccounts(), QStringList());
        QCOMPARE(ctrl.currentAccountKind(), QString("none"));
        QCOMPARE(ctrl.currentAccountName(), QString());
        QCOMPARE(ctrl.currentIdentity().username, QString());
        QVERIFY(ctrl.statusText().contains("当前没有选中的账号"));
        QVERIFY(ctrl.statusText().contains("Alicia"));
        QCOMPARE(AccountStore().selected().isValid(), false);
        QVERIFY(!ctrl.removeOfflineAccount("Alicia"));
        QVERIFY(ctrl.failureText().contains("没有保存过"));

        // 选择与重启恢复：新建 Carol 并选中；新控制器读取同一份 accounts.json。
        QVERIFY(ctrl.createOrSelectOfflineAccount("Carol"));
        {
            AccountsController restarted;
            QCOMPARE(restarted.offlineAccounts(), QStringList{"Carol"});
            QCOMPARE(restarted.currentAccountKind(), QString("offline"));
            QCOMPARE(restarted.currentAccountName(), QString("Carol"));
            QCOMPARE(restarted.currentIdentity().username, QString("Carol"));
            QVERIFY(restarted.currentIdentity().uuid.isEmpty());
            QCOMPARE(restarted.currentIdentity().online, false);
        }
    }

    void selectOfflineAccountByKeyOrName()
    {
        TempHome home;
        AccountsController ctrl;
        QVERIFY(ctrl.createOrSelectOfflineAccount("Alice"));
        QVERIFY(ctrl.createOrSelectOfflineAccount("Bob"));
        QVERIFY(ctrl.selectAccount(offlineUuid("Alice")));
        QCOMPARE(ctrl.currentAccountName(), QString("Alice"));
        QVERIFY(ctrl.statusText().contains("已切换到离线账号 Alice"));
        // 也接受玩家名兜底。
        QVERIFY(ctrl.selectAccount("Bob"));
        QCOMPARE(ctrl.currentAccountName(), QString("Bob"));
        QVERIFY(!ctrl.selectAccount("Nobody"));
        QVERIFY(ctrl.failureText().contains("没有保存过"));
        QCOMPARE(ctrl.currentAccountName(), QString("Bob"));
        QVERIFY(!ctrl.selectAccount(""));
        QCOMPARE(ctrl.currentAccountName(), QString("Bob"));
    }

    // ---- 微软浏览器登录：成功、持久化、身份契约 ----
    void microsoftBrowserSignInSuccessAndPersistence()
    {
        TempHome home;
        FakeMicrosoft ms;
        auto setup = ms.setup();
        setup.enableCredentialPersistence = true;
        AccountsController ctrl(setup);
        QSignalSpy identitySpy(&ctrl, &AccountsController::currentIdentityChanged);
        QSignalSpy accountsSpy(&ctrl, &AccountsController::accountsChanged);
        QSignalSpy stateSpy(&ctrl, &AccountsController::signInStateChanged);
        QCOMPARE(ctrl.credentialProtection(), QString("local-encrypted"));
        QVERIFY(ctrl.credentialProtectionText().contains("AES-256-GCM"));
        QCOMPARE(ctrl.microsoftConfigured(), true);

        ctrl.signInMicrosoft();
        QVERIFY(ctrl.signInPending());
        QVERIFY(ctrl.statusText().contains("正在打开系统浏览器"));
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.signInPending(), 8000);
        QCOMPARE(ctrl.signedInMicrosoft(), true);
        QCOMPARE(ctrl.currentAccountKind(), QString("microsoft"));
        QCOMPARE(ctrl.currentAccountName(), QString("Alex"));
        QCOMPARE(ctrl.selectedAccountKey(), "msa:" + kUuidA);
        QCOMPARE(ctrl.failureText(), QString());
        QVERIFY(ctrl.statusText().contains("将以微软账号 Alex 启动"));
        QVERIFY(!ctrl.statusText().contains(QString::fromLatin1(ms.minecraftToken)));
        QVERIFY(!ctrl.statusText().contains("fake-refresh-token"));
        QVERIFY(stateSpy.count() >= 2);
        QVERIFY(identitySpy.count() >= 1);
        QVERIFY(accountsSpy.count() >= 1);

        const LaunchIdentity identity = ctrl.currentIdentity();
        QCOMPARE(identity.online, true);
        QCOMPARE(identity.username, QString("Alex"));
        QCOMPARE(identity.uuid, kUuidA);
        QCOMPARE(identity.accessToken, QString::fromLatin1(ms.minecraftToken));
        QCOMPARE(identity.userType, QString("msa"));
        QCOMPARE(identity.xuid, QString("fake-xuid"));
        QCOMPARE(identity.clientId, QString("fake-client-id"));

        QVERIFY(!ms.opened().isEmpty());
        QVERIFY(ms.opened().first().toString().contains("login.microsoftonline.com"));
        QVERIFY(ms.opened().first().toString().contains("code_challenge="));
        QVERIFY(ms.opened().first().toString().contains("code_challenge_method=S256"));
        const auto requests = ms.recorded();
        QVERIFY(!requests.isEmpty());
        for (const auto &request : requests) {
            QVERIFY2(msauth::officialHosts().contains(request.url.host()),
                     qPrintable(request.url.toString()));
        }

        // 凭据已持久化：刷新令牌只存在加密载荷中，接口与提示不泄露。
        QVector<StoredMicrosoftAccount> stored;
        QString error;
        QVERIFY2(CredentialStore().loadAccounts(&stored, &error), qPrintable(error));
        QCOMPARE(stored.size(), 1);
        QCOMPARE(stored.first().key, kUuidA);
        QCOMPARE(stored.first().name, QString("Alex"));
        QVERIFY(!stored.first().refreshToken.isEmpty());
        QCOMPARE(loadCredentialSelection(), kUuidA);
        const auto list = ctrl.microsoftAccountList();
        QCOMPARE(list.size(), 1);
        const auto item = list.first().toMap();
        QCOMPARE(item.value("name").toString(), QString("Alex"));
        QCOMPARE(item.value("selected").toBool(), true);
        QCOMPARE(item.value("online").toBool(), true);
        QCOMPARE(item.value("needsRelogin").toBool(), false);
        QCOMPARE(item.value("sessionOnly").toBool(), false);
        QCOMPARE(item.value("key").toString(), "msa:" + kUuidA);

        // 重启：自动恢复并静默刷新；不重新打开浏览器。
        FakeMicrosoft restartedMs;
        auto restartedSetup = restartedMs.setup();
        restartedSetup.enableCredentialPersistence = true;
        AccountsController restarted(restartedSetup);
        QTRY_VERIFY_WITH_TIMEOUT(!restarted.refreshPending() && restarted.signedInMicrosoft(), 8000);
        QCOMPARE(restarted.currentAccountName(), QString("Alex"));
        QCOMPARE(restarted.selectedAccountKey(), "msa:" + kUuidA);
        QCOMPARE(restarted.currentIdentity().online, true);
        QCOMPARE(restarted.currentIdentity().accessToken, QString::fromLatin1(restartedMs.minecraftToken));
        QVERIFY(restarted.statusText().contains("已自动恢复微软账号 Alex 的登录状态"));
        QVERIFY(restarted.statusText().contains("local-encrypted"));
        QVERIFY(restartedMs.opened().isEmpty());
        // 刷新令牌已轮换并写回凭据库。
        QVector<StoredMicrosoftAccount> refreshed;
        QVERIFY(CredentialStore().loadAccounts(&refreshed, &error));
        QCOMPARE(refreshed.size(), 1);
        QCOMPARE(refreshed.first().refreshToken, QString::fromLatin1(restartedMs.refreshToken));
    }

    // 会话级登录（未启用持久化）：可启动、可显示，但不写凭据库；重启后不恢复。
    void sessionOnlySignInDoesNotPersist()
    {
        TempHome home;
        FakeMicrosoft ms;
        auto setup = ms.setup();
        setup.enableCredentialPersistence = false;
        AccountsController ctrl(setup);
        QCOMPARE(ctrl.credentialProtection(), QString("disabled"));
        QVERIFY(ctrl.credentialProtectionText().contains("未启用"));

        ctrl.signInMicrosoft();
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.signInPending() && ctrl.signedInMicrosoft(), 8000);
        QCOMPARE(ctrl.currentAccountName(), QString("Alex"));
        const LaunchIdentity identity = ctrl.currentIdentity();
        QCOMPARE(identity.online, true);
        QCOMPARE(identity.uuid, kUuidA);
        QCOMPARE(ctrl.selectedAccountKey(), "msa:" + kUuidA);

        // 会话列表补一行，标出 sessionOnly；凭据库与选择文件不落盘。
        const auto list = ctrl.microsoftAccountList();
        QCOMPARE(list.size(), 1);
        QCOMPARE(list.first().toMap().value("sessionOnly").toBool(), true);
        QCOMPARE(list.first().toMap().value("online").toBool(), true);
        QCOMPARE(list.first().toMap().value("selected").toBool(), true);
        QVector<StoredMicrosoftAccount> stored;
        QVERIFY(CredentialStore().loadAccounts(&stored));
        QCOMPARE(stored.size(), 0);
        QCOMPARE(loadCredentialSelection(), QString());
        QCOMPARE(QFileInfo::exists(appDataPath("msa-selection.json")), false);

        // 不落盘：新控制器不知道这次会话身份，也不自动改用离线身份。
        AccountsController restarted;
        QCOMPARE(restarted.currentAccountKind(), QString("none"));
        QCOMPARE(restarted.signedInMicrosoft(), false);
    }

    // 登录失败/网络失败：保留原离线选择，展示脱敏原因与恢复建议，可重试；不泄露令牌。
    void microsoftFailureKeepsChosenIdentityAndCanRetry()
    {
        TempHome home;
        AccountsController ctrl;
        QVERIFY(ctrl.createOrSelectOfflineAccount("Alice"));
        FakeMicrosoft ms;
        ms.networkFailure = true;
        ctrl.setMicrosoftAuthSetup(ms.setup());
        QVERIFY(!ctrl.signedInMicrosoft());

        ctrl.signInMicrosoft();
        QVERIFY(ctrl.signInPending());
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.signInPending(), 8000);
        QCOMPARE(ctrl.currentAccountKind(), QString("offline"));
        QCOMPARE(ctrl.currentAccountName(), QString("Alice"));
        QCOMPARE(ctrl.currentIdentity().username, QString("Alice"));
        QCOMPARE(ctrl.currentIdentity().online, false);
        QCOMPARE(ctrl.signedInMicrosoft(), false);
        QCOMPARE(ctrl.hasFailure(), true);
        QCOMPARE(ctrl.statusText(), QString("微软登录未完成。"));
        QVERIFY(!ctrl.failureText().isEmpty());
        QVERIFY(!ctrl.failureSuggestion().isEmpty());
        QVERIFY(!ctrl.failureText().contains(QString::fromLatin1(ms.minecraftToken)));
        QVERIFY(!ctrl.failureText().contains(QString::fromLatin1(ms.microsoftToken)));
        QVERIFY(!ctrl.failureSuggestion().contains(QString::fromLatin1(ms.minecraftToken)));
        QVERIFY(!ctrl.statusText().contains(QString::fromLatin1(ms.minecraftToken)));
        QVERIFY(ctrl.microsoftAccountList().isEmpty());
        // 失败不写凭据、不改离线账号。
        QVector<StoredMicrosoftAccount> stored;
        QVERIFY(CredentialStore().loadAccounts(&stored));
        QCOMPARE(stored.size(), 0);

        // 重试成功：切换到新登录的微软身份，清除失败提示。
        ms.networkFailure = false;
        ctrl.signInMicrosoft();
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.signInPending() && ctrl.signedInMicrosoft(), 8000);
        QCOMPARE(ctrl.currentAccountKind(), QString("microsoft"));
        QCOMPARE(ctrl.currentAccountName(), QString("Alex"));
        QCOMPARE(ctrl.currentIdentity().online, true);
        QCOMPARE(ctrl.currentIdentity().username, QString("Alex"));
        QCOMPARE(ctrl.hasFailure(), false);
        QCOMPARE(ctrl.failureText(), QString());
        QCOMPARE(ctrl.failureSuggestion(), QString());
        QCOMPARE(ctrl.offlineAccounts(), QStringList{"Alice"});
    }

    // 缺少 Client ID：不发出任何请求、不打开浏览器，展示可执行的说明。
    void signInWithoutRegistrationExplainsGap()
    {
        TempHome home;
        int httpCalls = 0;
        int browserCalls = 0;
        MicrosoftAuthSetup setup;
        setup.http = [&httpCalls](const AuthRequest &, AuthResponse *) {
            ++httpCalls;
            return false;
        };
        setup.browser = [&browserCalls](const QUrl &) {
            ++browserCalls;
            return true;
        };
        AccountsController ctrl(setup);
        QCOMPARE(ctrl.microsoftConfigured(), false);
        ctrl.signInMicrosoft();
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.signInPending(), 5000);
        QVERIFY(ctrl.hasFailure());
        QVERIFY(ctrl.failureText().contains("Client ID"));
        QVERIFY(!ctrl.failureSuggestion().isEmpty());
        QVERIFY(ctrl.failureSuggestion().contains("离线账号"));
        QCOMPARE(httpCalls, 0);
        QCOMPARE(browserCalls, 0);
        QCOMPARE(ctrl.signedInMicrosoft(), false);
        QCOMPARE(ctrl.currentAccountKind(), QString("none"));
    }

    // 取消登录：保留原离线身份，结果说明已取消且不切换身份。
    void cancellingMicrosoftSignInKeepsChosenIdentity()
    {
        TempHome home;
        AccountsController ctrl;
        QVERIFY(ctrl.createOrSelectOfflineAccount("Alice"));
        FakeMicrosoft ms;
        ms.listenerUnavailable = true;
        ms.deviceTokenDelayMs = 800;
        ctrl.setMicrosoftAuthSetup(ms.setup());

        ctrl.signInMicrosoft();
        QVERIFY(ctrl.signInPending());
        // 自动回落到设备码；等待面板显示后取消。
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.deviceCodeMode(), 8000);
        QCOMPARE(ctrl.deviceCode(), QString("FAKE-CODE"));
        ctrl.cancelSignIn();
        QVERIFY(ctrl.statusText().contains("正在取消"));
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.signInPending(), 8000);
        QCOMPARE(ctrl.deviceCodeMode(), false);
        QCOMPARE(ctrl.deviceCode(), QString());
        QCOMPARE(ctrl.signedInMicrosoft(), false);
        QCOMPARE(ctrl.currentAccountKind(), QString("offline"));
        QCOMPARE(ctrl.currentAccountName(), QString("Alice"));
        QCOMPARE(ctrl.currentIdentity().username, QString("Alice"));
        QVERIFY(ctrl.hasFailure());
        QVERIFY(ctrl.failureText().contains("取消"));
        QVERIFY(ctrl.failureSuggestion().contains("重新登录"));
        QCOMPARE(ctrl.microsoftAccountList().size(), 0);
    }

    // 取消阻塞中的浏览器回调：立即返回并保持原身份；cancelBackgroundWorkAndWait 有界收尾。
    void cancellingBlockingBrowserCallbackReturnsPromptly()
    {
        TempHome home;
        AccountsController ctrl;
        QVERIFY(ctrl.createOrSelectOfflineAccount("Alice"));
        MicrosoftAuthSetup setup;
        setup.config.clientId = "fake-client-id";
        auto blocking = std::make_shared<BlockingCallback>();
        setup.http = [](const AuthRequest &, AuthResponse *response) {
            response->error = "测试中不应发出请求";
            return false;
        };
        setup.browser = [](const QUrl &) { return true; };
        setup.callback = [blocking](QString *) -> std::shared_ptr<AuthCallback> { return blocking; };
        ctrl.setMicrosoftAuthSetup(setup);

        QElapsedTimer timer;
        timer.start();
        ctrl.signInMicrosoft();
        QVERIFY(ctrl.signInPending());
        // 等待后台线程真正阻塞在本地回调上（否则取消可能发生在请求开始之前）。
        QTRY_VERIFY_WITH_TIMEOUT(blocking->started.load(), 3000);
        QVERIFY(timer.elapsed() < 5000);
        ctrl.cancelSignIn();
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.signInPending(), 1500);
        QVERIFY2(timer.elapsed() < 4000, qPrintable(QString::number(timer.elapsed())));
        QVERIFY(blocking->cancelled.load());
        QCOMPARE(ctrl.currentAccountName(), QString("Alice"));
        QVERIFY(ctrl.failureText().contains("取消"));
        QVERIFY(!ctrl.signedInMicrosoft());
        // 账户选择仍可正常使用。
        QVERIFY(ctrl.createOrSelectOfflineAccount("Bob"));
        QCOMPARE(ctrl.currentAccountName(), QString("Bob"));
    }

    // 登录过程中切换身份：静默取消登录（不显示失败），随后登录结果不会覆盖新选择。
    void identitySwitchDuringSignInCancelsSilently()
    {
        TempHome home;
        FakeMicrosoft ms;
        ms.listenerUnavailable = true;
        ms.deviceTokenDelayMs = 1500;
        auto setup = ms.setup();
        setup.enableCredentialPersistence = false;
        AccountsController ctrl(setup);
        QVERIFY(ctrl.createOrSelectOfflineAccount("Alice"));
        ctrl.signInMicrosoft();
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.deviceCodeMode(), 8000);
        QVERIFY(ctrl.createOrSelectOfflineAccount("Bob"));
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.signInPending(), 8000);
        QCOMPARE(ctrl.currentAccountKind(), QString("offline"));
        QCOMPARE(ctrl.currentAccountName(), QString("Bob"));
        QCOMPARE(ctrl.signedInMicrosoft(), false);
        QCOMPARE(ctrl.failureText(), QString());
        QCOMPARE(ctrl.currentIdentity().username, QString("Bob"));
        QCOMPARE(ctrl.microsoftAccountList().size(), 0);
    }

    // 设备码：显示代码/验证地址/倒计时，复制与打开，完成后清除面板并登录。
    void deviceCodeFlowShowsCodeCountsDownCopiesAndOpens()
    {
        TempHome home;
        FakeMicrosoft ms;
        ms.deviceTokenDelayMs = 1500;
        auto setup = ms.setup();
        setup.enableCredentialPersistence = false;
        AccountsController ctrl(setup);
        QStringList copied;
        QList<QUrl> opened;
        ctrl.setClipboardWriter([&copied](const QString &text) { copied << text; });
        ctrl.setUrlOpener([&opened](const QUrl &url) {
            opened << url;
            return true;
        });
        QSignalSpy deviceSpy(&ctrl, &AccountsController::deviceCodeChanged);

        ctrl.signInWithDeviceCode();
        QVERIFY(ctrl.signInPending());
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.deviceCodeMode(), 8000);
        QCOMPARE(ctrl.deviceCode(), QString("FAKE-CODE"));
        QCOMPARE(ctrl.deviceVerificationUri(), QString("https://www.microsoft.com/link"));
        QVERIFY(ctrl.deviceCodeExpiresIn() > 0);
        QVERIFY(ctrl.deviceCodeExpiresIn() <= 30);
        QVERIFY(ctrl.statusText().contains("FAKE-CODE"));
        QVERIFY(ctrl.statusText().contains("在浏览器打开"));
        QVERIFY(ctrl.statusText().contains("https://www.microsoft.com/link"));
        QVERIFY(deviceSpy.count() >= 1);

        // 倒计时递减由控制器驱动。
        const int initial = ctrl.deviceCodeExpiresIn();
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.deviceCodeExpiresIn() < initial, 3000);
        QVERIFY(ctrl.deviceCodeExpiresIn() >= 0);

        // 复制只复制设备码；打开只打开微软官方验证地址。
        ctrl.copyDeviceCode();
        QCOMPARE(copied, QStringList{"FAKE-CODE"});
        QVERIFY(ctrl.statusText().contains("设备码已复制到剪贴板"));
        ctrl.openDeviceVerificationUri();
        QCOMPARE(opened.size(), 1);
        QCOMPARE(opened.first(), QUrl("https://www.microsoft.com/link"));

        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.signInPending(), 10000);
        QCOMPARE(ctrl.signedInMicrosoft(), true);
        QCOMPARE(ctrl.currentAccountName(), QString("Alex"));
        QCOMPARE(ctrl.currentAccountKind(), QString("microsoft"));
        QCOMPARE(ctrl.deviceCodeMode(), false);
        QCOMPARE(ctrl.deviceCode(), QString());
        QCOMPARE(ctrl.deviceVerificationUri(), QString());
        QCOMPARE(ctrl.deviceCodeExpiresIn(), 0);
        QCOMPARE(ctrl.failureText(), QString());
        QVERIFY(ctrl.statusText().contains("将以微软账号 Alex 启动"));
    }

    // 设备码到期：控制器自动取消并提示重新获取，不切换身份。
    void deviceCodeExpiryCancelsLogin()
    {
        TempHome home;
        FakeMicrosoft ms;
        ms.deviceTokenDelayMs = 3500;
        ms.deviceExpiresIn = 1;
        auto setup = ms.setup();
        setup.enableCredentialPersistence = false;
        AccountsController ctrl(setup);
        QVERIFY(ctrl.createOrSelectOfflineAccount("Alice"));
        ctrl.signInWithDeviceCode();
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.deviceCodeMode(), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.hasFailure() && ctrl.failureText().contains("设备码已过期"), 4000);
        QVERIFY(ctrl.failureSuggestion().contains("设备码登录"));
        QCOMPARE(ctrl.deviceCodeMode(), false);
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.signInPending(), 8000);
        QCOMPARE(ctrl.signedInMicrosoft(), false);
        QCOMPARE(ctrl.currentAccountKind(), QString("offline"));
        QCOMPARE(ctrl.currentAccountName(), QString("Alice"));
        QVERIFY(ctrl.failureText().contains("设备码已过期"));
        QVERIFY(ctrl.failureSuggestion().contains("设备码登录"));
        QCOMPARE(ctrl.statusText(), QString("微软登录未完成。"));
    }

    // 启动时恢复 + 静默刷新成功；刷新失败时切换账号或重新登录。
    void startupRestoresAndRefreshesSilently()
    {
        TempHome home;
        // 先保存一个离线账号与一个微软账号，并选中微软账号。
        {
            AccountStore offline;
            QVERIFY(offline.add("OfflineBob").isValid());
        }
        seedMicrosoftAccount(kUuidA, kUuidA, "Alex", "stored-refresh-token", true);

        FakeMicrosoft ms;
        auto setup = ms.setup();
        setup.enableCredentialPersistence = true;
        AccountsController ctrl(setup);
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.refreshPending() && ctrl.signedInMicrosoft(), 8000);
        QCOMPARE(ctrl.currentAccountKind(), QString("microsoft"));
        QCOMPARE(ctrl.currentAccountName(), QString("Alex"));
        QCOMPARE(ctrl.selectedAccountKey(), "msa:" + kUuidA);
        QVERIFY(ctrl.statusText().contains("已自动恢复微软账号 Alex 的登录状态"));
        QVERIFY(ctrl.statusText().contains("local-encrypted"));
        QCOMPARE(ctrl.failureText(), QString());
        QCOMPARE(ctrl.currentIdentity().online, true);
        QCOMPARE(ctrl.offlineAccounts(), QStringList{"OfflineBob"});
        const LaunchIdentity identity = ctrl.currentIdentity();
        QCOMPARE(identity.accessToken, QString::fromLatin1(ms.minecraftToken));
        // 静默刷新没有打开浏览器，只访问官方主机，且带上了保存的刷新令牌。
        QVERIFY(ms.opened().isEmpty());
        bool sawRefreshGrant = false;
        for (const auto &request : ms.recorded()) {
            QVERIFY(msauth::officialHosts().contains(request.url.host()));
            if (request.url.path().endsWith("/oauth2/v2.0/token")
                && request.body.contains("refresh_token=stored-refresh-token"))
                sawRefreshGrant = true;
        }
        QVERIFY(sawRefreshGrant);
        // 刷新后的令牌已写回凭据库，选择保持不变。
        QVector<StoredMicrosoftAccount> stored;
        QVERIFY(CredentialStore().loadAccounts(&stored));
        QCOMPARE(stored.size(), 1);
        QCOMPARE(stored.first().refreshToken, QString::fromLatin1(ms.refreshToken));
        QCOMPARE(loadCredentialSelection(), kUuidA);
    }

    // 引导保存账号后：main.cpp 调用 refresh() 即可读取并静默恢复（无需重启）。
    void refreshPicksUpOnboardingSavedAccount()
    {
        TempHome home;
        FakeMicrosoft ms;
        auto setup = ms.setup();
        setup.enableCredentialPersistence = true;
        AccountsController ctrl(setup);
        QCOMPARE(ctrl.currentAccountKind(), QString("none"));
        QCOMPARE(ctrl.signedInMicrosoft(), false);

        // 模拟引导完成登录：凭据库与选择文件写入（不经过旧 Home）。
        seedMicrosoftAccount(kUuidA, kUuidA, "Alex", "onboarding-refresh-token", true);
        ctrl.refresh();
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.refreshPending() && ctrl.signedInMicrosoft(), 8000);
        QCOMPARE(ctrl.currentAccountKind(), QString("microsoft"));
        QCOMPARE(ctrl.currentAccountName(), QString("Alex"));
        QCOMPARE(ctrl.selectedAccountKey(), "msa:" + kUuidA);
        QVERIFY(ctrl.statusText().contains("已自动恢复微软账号 Alex 的登录状态"));
        QCOMPARE(ctrl.failureText(), QString());
    }

    // 静默刷新失败：保留所选微软账号并标为需重新登录，不自动改用离线身份。
    void refreshFailureKeepsMicrosoftAccountSelected()
    {
        TempHome home;
        {
            AccountStore offline;
            QVERIFY(offline.add("OfflineBob").isValid());
        }
        seedMicrosoftAccount(kUuidA, kUuidA, "Alex", "expired-refresh-token", true);

        FakeMicrosoft ms;
        ms.refreshFails = true;
        auto setup = ms.setup();
        setup.enableCredentialPersistence = true;
        AccountsController ctrl(setup);
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.refreshPending() && ctrl.hasFailure(), 8000);
        QCOMPARE(ctrl.currentAccountKind(), QString("microsoft"));
        QCOMPARE(ctrl.selectedAccountKey(), "msa:" + kUuidA);
        QCOMPARE(ctrl.currentAccountName(), QString("Alex"));
        QCOMPARE(ctrl.signedInMicrosoft(), false);
        QCOMPARE(ctrl.microsoftNeedsRelogin(), true);
        QCOMPARE(ctrl.statusText(), QString("微软登录未完成。"));
        QVERIFY(!ctrl.failureText().isEmpty());
        QVERIFY(ctrl.failureSuggestion().contains("重新登录"));
        QVERIFY(ctrl.failureSuggestion().contains("不会自动改用离线身份"));
        QVERIFY(!ctrl.failureText().contains("expired-refresh-token"));

        // 需要重新登录时绝不回落为离线身份（即便存在已选离线账号）。
        const LaunchIdentity identity = ctrl.currentIdentity();
        QCOMPARE(identity.online, false);
        QCOMPARE(identity.username, QString());
        QCOMPARE(identity.accessToken, QString());

        // 账号列表：微软账号在最前且带「需重新登录」语义；离线账号仍在。
        const auto list = ctrl.microsoftAccountList();
        QCOMPARE(list.size(), 1);
        const auto item = list.first().toMap();
        QCOMPARE(item.value("name").toString(), QString("Alex"));
        QCOMPARE(item.value("selected").toBool(), true);
        QCOMPARE(item.value("online").toBool(), false);
        QCOMPARE(item.value("needsRelogin").toBool(), true);
        QCOMPARE(ctrl.offlineAccounts(), QStringList{"OfflineBob"});
        QCOMPARE(AccountStore().selected().isValid(), false);
        // 账号与选择仍保留在凭据库/选择文件中，等待重新登录或刷新。
        QVector<StoredMicrosoftAccount> stored;
        QVERIFY(CredentialStore().loadAccounts(&stored));
        QCOMPARE(stored.size(), 1);
        QCOMPARE(stored.first().key, kUuidA);
        QCOMPARE(loadCredentialSelection(), kUuidA);

        // 再次 refresh() 不会反复重试并覆盖「需重新登录」；可以选择离线账号脱困。
        ctrl.refresh();
        QCOMPARE(ctrl.currentAccountKind(), QString("microsoft"));
        QCOMPARE(ctrl.microsoftNeedsRelogin(), true);
        QCOMPARE(ctrl.selectedAccountKey(), "msa:" + kUuidA);
        QVERIFY(ctrl.selectAccount(offlineUuid("OfflineBob")));
        QCOMPARE(ctrl.currentAccountKind(), QString("offline"));
        QCOMPARE(ctrl.currentAccountName(), QString("OfflineBob"));
        QCOMPARE(ctrl.currentIdentity().username, QString("OfflineBob"));
        QCOMPARE(loadCredentialSelection(), QString());
        // 切回微软账号（刷新仍失败）：重新尝试刷新并再次标为需重新登录。
        QVERIFY(ctrl.selectAccount("msa:" + kUuidA));
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.refreshPending() && ctrl.hasFailure(), 8000);
        QCOMPARE(ctrl.microsoftNeedsRelogin(), true);
        QCOMPARE(ctrl.currentAccountKind(), QString("microsoft"));
        QCOMPARE(ctrl.currentIdentity().username, QString());
    }

    // 多账号并存：再次登录追加账号；切换账号静默刷新；登出非当前账号不影响当前身份。
    void multiAccountSwitchRefreshAndSignOut()
    {
        TempHome home;
        FakeMicrosoft ms;
        auto setup = ms.setup();
        setup.enableCredentialPersistence = true;
        AccountsController ctrl(setup);

        // 账号 A：Alex 登录。
        ctrl.signInMicrosoft();
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.signInPending() && ctrl.signedInMicrosoft(), 8000);
        QCOMPARE(ctrl.currentAccountName(), QString("Alex"));
        QCOMPARE(ctrl.microsoftAccountList().size(), 1);

        // 账号 B：Bobby 登录；两个账号并存，当前切到 Bobby。
        ms.profileName = "Bobby";
        ms.profileId = kUuidB;
        ctrl.signInMicrosoft();
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.signInPending() && ctrl.signedInMicrosoft()
                                     && ctrl.currentAccountName() == "Bobby", 8000);
        QCOMPARE(ctrl.selectedAccountKey(), "msa:" + kUuidB);
        QCOMPARE(ctrl.microsoftAccountList().size(), 2);
        QCOMPARE(loadCredentialSelection(), kUuidB);
        QVector<StoredMicrosoftAccount> stored;
        QVERIFY(CredentialStore().loadAccounts(&stored));
        QCOMPARE(stored.size(), 2);
        const auto list = ctrl.microsoftAccountList();
        QCOMPARE(list.at(0).toMap().value("name").toString(), QString("Alex"));
        QCOMPARE(list.at(0).toMap().value("online").toBool(), false);
        QCOMPARE(list.at(0).toMap().value("needsRelogin").toBool(), false);
        QCOMPARE(list.at(1).toMap().value("name").toString(), QString("Bobby"));
        QCOMPARE(list.at(1).toMap().value("selected").toBool(), true);
        QCOMPARE(list.at(1).toMap().value("online").toBool(), true);

        // 切换回 Alex：需要静默刷新；刷新期间不算已登录；完成后切到 Alex。
        ms.profileName = "Alex";
        ms.profileId = kUuidA;
        QVERIFY(ctrl.selectAccount("msa:" + kUuidA));
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.refreshPending() && ctrl.signedInMicrosoft()
                                     && ctrl.currentAccountName() == "Alex", 8000);
        QCOMPARE(ctrl.selectedAccountKey(), "msa:" + kUuidA);
        QCOMPARE(ctrl.currentIdentity().online, true);
        QCOMPARE(ctrl.currentIdentity().username, QString("Alex"));
        QVERIFY(ctrl.statusText().contains("已刷新微软账号 Alex 的登录状态"));
        QCOMPARE(ctrl.failureText(), QString());
        QCOMPARE(ctrl.microsoftAccountList().size(), 2);
        QCOMPARE(loadCredentialSelection(), kUuidA);

        // 登出非当前账号 Bobby：当前身份与选择保持不变。
        ctrl.signOutMicrosoftAccount("msa:" + kUuidB);
        QCOMPARE(ctrl.microsoftAccountList().size(), 1);
        QCOMPARE(ctrl.currentAccountKind(), QString("microsoft"));
        QCOMPARE(ctrl.currentAccountName(), QString("Alex"));
        QCOMPARE(ctrl.signedInMicrosoft(), true);
        QCOMPARE(ctrl.selectedAccountKey(), "msa:" + kUuidA);
        QVERIFY(ctrl.statusText().contains("已退出微软账号 Bobby 并删除本机保存的登录凭据"));
        QVERIFY(!ctrl.statusText().contains("回到离线账号"));
        QVERIFY(CredentialStore().loadAccounts(&stored));
        QCOMPARE(stored.size(), 1);
        QCOMPARE(stored.first().key, kUuidA);

        // 登出当前账号（没有离线账号）：清空选择与凭据。
        ctrl.signOutMicrosoftAccount();
        QCOMPARE(ctrl.microsoftAccountList().size(), 0);
        QCOMPARE(ctrl.currentAccountKind(), QString("none"));
        QCOMPARE(ctrl.currentAccountName(), QString());
        QCOMPARE(ctrl.signedInMicrosoft(), false);
        QCOMPARE(ctrl.currentIdentity().online, false);
        QCOMPARE(ctrl.currentIdentity().username, QString());
        QVERIFY(ctrl.statusText().contains("当前没有选中的账号"));
        QVERIFY(CredentialStore().loadAccounts(&stored));
        QCOMPARE(stored.size(), 0);
        QCOMPARE(loadCredentialSelection(), QString());
        ctrl.signOutMicrosoftAccount();
        QVERIFY(ctrl.failureText().contains("没有选中的微软账号"));
    }

    // 登出当前微软账号且存在离线账号：回到离线账号并清除微软选择；重启后仍是离线账号。
    void signOutMicrosoftFallsBackToOffline()
    {
        TempHome home;
        FakeMicrosoft ms;
        auto setup = ms.setup();
        setup.enableCredentialPersistence = true;
        AccountsController ctrl(setup);
        QVERIFY(ctrl.createOrSelectOfflineAccount("Alice"));
        ctrl.signInMicrosoft();
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.signInPending() && ctrl.signedInMicrosoft(), 8000);
        QCOMPARE(ctrl.currentAccountKind(), QString("microsoft"));
        QCOMPARE(ctrl.selectedAccountKey(), "msa:" + kUuidA);
        QVERIFY(ctrl.createOrSelectOfflineAccount("Bob"));
        QCOMPARE(ctrl.currentAccountKind(), QString("offline"));
        QVERIFY(ctrl.selectAccount("msa:" + kUuidA));
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.signedInMicrosoft(), 8000);
        QCOMPARE(ctrl.currentAccountKind(), QString("microsoft"));

        ctrl.signOutMicrosoftAccount();
        QCOMPARE(ctrl.currentAccountKind(), QString("offline"));
        QCOMPARE(ctrl.currentAccountName(), QString("Bob"));
        QCOMPARE(ctrl.signedInMicrosoft(), false);
        QCOMPARE(ctrl.selectedAccountKey(), offlineUuid("Bob"));
        QCOMPARE(ctrl.statusText(), QString("已退出微软账号并删除本机保存的登录凭据；当前回到离线账号。"));
        QCOMPARE(ctrl.currentIdentity().username, QString("Bob"));
        QCOMPARE(ctrl.currentIdentity().online, false);
        QCOMPARE(ctrl.microsoftAccountList().size(), 0);
        QCOMPARE(loadCredentialSelection(), QString());
        QCOMPARE(AccountStore().selected().name, QString("Bob"));

        // 重启：离线账号仍被选中，不会因残留的微软选择而切回微软账号。
        {
            AccountsController restarted;
            QCOMPARE(restarted.currentAccountKind(), QString("offline"));
            QCOMPARE(restarted.currentAccountName(), QString("Bob"));
            QCOMPARE(restarted.signedInMicrosoft(), false);
        }
    }

    // 手动刷新：成功更新身份与凭据；无刷新令牌时要求重新登录；取消刷新不切换身份。
    void manualRefreshSuccessAndMissingToken()
    {
        TempHome home;
        FakeMicrosoft ms;
        auto setup = ms.setup();
        setup.enableCredentialPersistence = true;
        AccountsController ctrl(setup);
        ctrl.signInMicrosoft();
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.signInPending() && ctrl.signedInMicrosoft(), 8000);
        QCOMPARE(ctrl.currentIdentity().accessToken, QString::fromLatin1(ms.minecraftToken));

        // 手动刷新：令牌轮换后仍以同一账号在线。
        ms.minecraftToken = "fake-minecraft-token-2";
        ms.refreshToken = "rotated-refresh-token";
        QSignalSpy stateSpy(&ctrl, &AccountsController::signInStateChanged);
        ctrl.refreshMicrosoftAccount();
        QVERIFY(ctrl.refreshPending());
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.refreshPending() && ctrl.signedInMicrosoft(), 8000);
        QCOMPARE(ctrl.currentIdentity().accessToken, QString("fake-minecraft-token-2"));
        QVERIFY(ctrl.statusText().contains("已刷新微软账号 Alex 的登录状态"));
        QVERIFY(ctrl.statusText().contains("local-encrypted"));
        QVERIFY(stateSpy.count() >= 2);
        QVector<StoredMicrosoftAccount> stored;
        QVERIFY(CredentialStore().loadAccounts(&stored));
        QCOMPARE(stored.size(), 1);
        QCOMPARE(stored.first().refreshToken, QString("rotated-refresh-token"));
        QCOMPARE(ctrl.failureText(), QString());

        // 没有保存刷新凭据的账号：拒绝并提示重新登录，不改变当前身份。
        {
            TempHome other;
            seedMicrosoftAccount(kUuidB, kUuidB, "NoToken", QString(), true);
            FakeMicrosoft inactive;
            auto inactiveSetup = inactive.setup();
            inactiveSetup.enableCredentialPersistence = true;
            AccountsController ctrl2(inactiveSetup);
            // 启动时会因为没有刷新令牌而标记需重新登录（不发起刷新）。
            QCOMPARE(ctrl2.currentAccountKind(), QString("microsoft"));
            QCOMPARE(ctrl2.signedInMicrosoft(), false);
            QCOMPARE(ctrl2.microsoftNeedsRelogin(), true);
            QVERIFY(ctrl2.failureText().contains("需要重新登录"));
            QVERIFY(inactive.recorded().isEmpty());
            ctrl2.refreshMicrosoftAccount();
            QVERIFY(ctrl2.failureText().contains("没有保存刷新凭据"));
            QVERIFY(ctrl2.failureSuggestion().contains("重新登录"));
            QCOMPARE(ctrl2.currentAccountKind(), QString("microsoft"));
            QCOMPARE(ctrl2.currentIdentity().username, QString());
            QVERIFY(inactive.recorded().isEmpty());
        }
    }

    // 任务注册：登录进行中在 AppController 登记「微软登录」，完成后注销。
    void signInRegistersCancelableTask()
    {
        TempHome home;
        AppController app(home.dir.filePath("quit.json"));
        FakeMicrosoft ms;
        ms.listenerUnavailable = true;
        ms.deviceTokenDelayMs = 1200;
        auto setup = ms.setup();
        setup.enableCredentialPersistence = false;
        AccountsController ctrl(setup, &app);
        QCOMPARE(app.activeTaskCount(), 0);

        ctrl.signInMicrosoft();
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.deviceCodeMode(), 8000);
        QCOMPARE(app.activeTaskCount(), 1);
        QVERIFY(app.busySummary().contains("微软登录"));
        QVERIFY(app.hasActiveTasks());

        // 取消登录后任务注销，退出等待不会因它变长。
        ctrl.cancelSignIn();
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.signInPending(), 8000);
        QCOMPARE(app.activeTaskCount(), 0);
        QVERIFY(!app.hasActiveTasks());

        // 正常登录同样注销任务。
        ms.listenerUnavailable = false;
        ctrl.signInMicrosoft();
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.signInPending() && ctrl.signedInMicrosoft(), 8000);
        QCOMPARE(app.activeTaskCount(), 0);
    }

    // 启动时刷新也会登记任务；cancelBackgroundWorkAndWait 立即取消并等待收尾。
    void startupRefreshRegistersTaskAndCancelWork()
    {
        TempHome home;
        seedMicrosoftAccount(kUuidA, kUuidA, "Alex", "stored-refresh-token", true);
        AppController app(home.dir.filePath("quit.json"));
        MicrosoftAuthSetup setup;
        setup.config.clientId = "fake-client-id";
        setup.enableCredentialPersistence = true;
        auto blocking = std::make_shared<BlockingCallback>();
        setup.http = [blocking](const AuthRequest &request, AuthResponse *response) {
            // 刷新请求在返回前阻塞，模拟慢网络；取消通过 MicrosoftAuth 的取消标志中止等待。
            if (request.url.path().endsWith("/oauth2/v2.0/token")) {
                for (int i = 0; i < 2000; ++i) {
                    if (currentAuthCancelFlag() && currentAuthCancelFlag()->load())
                        break;
                    QThread::msleep(2);
                }
                response->error = "已取消";
                return false;
            }
            response->status = 404;
            return true;
        };
        setup.browser = [](const QUrl &) { return true; };
        setup.callback = [blocking](QString *) -> std::shared_ptr<AuthCallback> { return blocking; };
        AccountsController ctrl(setup, &app);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.refreshPending() && app.activeTaskCount() == 1, 3000);
        QVERIFY(app.busySummary().contains("微软登录"));
        QElapsedTimer timer;
        timer.start();
        QVERIFY(ctrl.cancelBackgroundWorkAndWait(1500));
        QVERIFY2(timer.elapsed() < 2000, qPrintable(QString::number(timer.elapsed())));
        QCOMPARE(app.activeTaskCount(), 0);
        QCOMPARE(ctrl.signedInMicrosoft(), false);
        // 选中的微软账号仍在，但没有任何有效在线身份（不回落为离线身份）。
        QCOMPARE(ctrl.currentAccountKind(), QString("microsoft"));
        QCOMPARE(ctrl.currentIdentity().online, false);
        QCOMPARE(ctrl.currentIdentity().username, QString());
    }
};

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName("laoqijun");
    QCoreApplication::setApplicationName("tst_accountscontroller");
    AccountsControllerTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_accountscontroller.moc"
