#include "auth.h"
#include "launch.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>
#include <QUrlQuery>
#include <QtTest>
#include <atomic>
#include <memory>
#include <thread>

// 微软登录的可控验证：注入录制好的官方响应、虚构凭据与本地浏览器/回调接缝。
// 不联网、不链接 Qt Network（与 downloadfetch 的做法一致），只验证应用行为。
namespace {

QJsonObject parse(const QByteArray &bytes)
{
    const auto document = QJsonDocument::fromJson(bytes);
    return document.isObject() ? document.object() : QJsonObject{};
}

void respondJson(AuthResponse *response, int status, const QJsonObject &object)
{
    response->status = status;
    response->body = QJsonDocument(object).toJson(QJsonDocument::Compact);
}

// 本地回调的模拟：wait() 立即返回浏览器接缝已经准备好的重定向结果。
class FakeCallback : public AuthCallback {
public:
    QUrl uri = QUrl(QStringLiteral("http://127.0.0.1:38251/callback"));
    QUrl redirect;
    QString error;
    bool cancelled = false;
    bool cancelCalled = false;

    QUrl redirectUri() const override { return uri; }
    AuthCallbackResult wait() override
    {
        AuthCallbackResult result;
        result.redirect = redirect;
        result.error = error;
        result.cancelled = cancelled || cancelCalled;
        return result;
    }
    void cancel() override { cancelCalled = true; }
};

// 一直等待直到启动器取消：用于验证等待浏览器授权期间的取消。
class BlockingCallback : public AuthCallback {
public:
    QUrl uri = QUrl(QStringLiteral("http://127.0.0.1:38251/callback"));

    QUrl redirectUri() const override { return uri; }
    AuthCallbackResult wait() override
    {
        for (int index = 0; index < 2000 && !cancelled.load(); ++index) QThread::msleep(5);
        AuthCallbackResult result;
        result.cancelled = cancelled.load();
        if (!result.cancelled) result.error = QStringLiteral("测试回调没有收到取消");
        return result;
    }
    void cancel() override { cancelled.store(true); }

    std::atomic_bool cancelled{false};
};

// 录制官方响应与请求的测试环境。所有网络交互都发生在这个类里。
class FakeEnvironment {
public:
    FakeEnvironment() { config.clientId = QStringLiteral("fake-client-id"); }

    MicrosoftAppConfig config;
    QMutex mutex;
    QList<AuthRequest> requests;
    QList<QUrl> browserUrls;
    std::shared_ptr<FakeCallback> callback;

    // 各种可控响应。
    bool networkFailure = false;
    QString networkError = QStringLiteral("模拟网络不可达");
    bool listenerUnavailable = false;
    bool browserUnavailable = false;
    bool declineInBrowser = false;
    bool cancelInBrowser = false;
    bool tamperState = false;
    bool devicePendingOnce = false;
    bool deviceDeclined = false;
    bool deviceExpired = false;
    bool emptyMicrosoftToken = false;
    bool redirectUriMismatch = false;
    bool profileMissing = false;
    bool entitled = true;
    int xstsStatus = 200;
    qint64 xstsError = 0;
    int deviceInterval = 0;
    int deviceExpires = 30;
    int tokenCalls = 0;
    QByteArray microsoftToken = "fake-microsoft-access-token";
    QByteArray minecraftToken = "fake-minecraft-access-token";
    QString profileName = QStringLiteral("Alex");
    QString profileId = QStringLiteral("0123456789abcdef0123456789abcdef");
    QString callbackUri = QStringLiteral("http://127.0.0.1:38251/callback");
    QString verificationUri = QStringLiteral("https://www.microsoft.com/link");

    AuthHttp http()
    {
        return [this](const AuthRequest &request, AuthResponse *response) {
            QMutexLocker lock(&mutex);
            requests.append(request);
            if (networkFailure) {
                response->error = networkError;
                return false;
            }
            return answer(request, response);
        };
    }

    AuthBrowser browser()
    {
        return [this](const QUrl &url) {
            if (browserUnavailable) return false;
            QMutexLocker lock(&mutex);
            browserUrls.append(url);
            if (callback && url.path().endsWith(QStringLiteral("/authorize"))) {
                const QUrlQuery query(url);
                const auto state = query.queryItemValue(QStringLiteral("state"), QUrl::FullyDecoded);
                const auto sentState = tamperState ? QStringLiteral("wrong-state") : state;
                if (declineInBrowser) {
                    callback->redirect = QUrl(callbackUri + QStringLiteral("?error=access_denied&state=") + sentState);
                } else if (cancelInBrowser) {
                    callback->cancelled = true;
                } else {
                    callback->redirect =
                        QUrl(callbackUri + QStringLiteral("?code=fake-authorization-code&state=") + sentState);
                }
            }
            return true;
        };
    }

    AuthCallbackFactory callbackFactory()
    {
        return [this](QString *error) -> std::shared_ptr<AuthCallback> {
            QMutexLocker lock(&mutex);
            if (listenerUnavailable) {
                if (error) *error = QStringLiteral("监听端口被占用");
                return {};
            }
            callback = std::make_shared<FakeCallback>();
            callback->uri = QUrl(callbackUri);
            return callback;
        };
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
        if (path.endsWith(QStringLiteral("/devicecode"))) {
            respondJson(response, 200,
                        QJsonObject{{QStringLiteral("device_code"), QStringLiteral("fake-device-code")},
                                    {QStringLiteral("user_code"), QStringLiteral("FAKE-CODE")},
                                    {QStringLiteral("verification_uri"), verificationUri},
                                    {QStringLiteral("expires_in"), deviceExpires},
                                    {QStringLiteral("interval"), deviceInterval}});
            return true;
        }
        if (path.endsWith(QStringLiteral("/oauth2/v2.0/token"))) {
            ++tokenCalls;
            if (request.body.contains("device_code")) {
                if (deviceDeclined) {
                    respondJson(response, 400,
                                QJsonObject{{QStringLiteral("error"), QStringLiteral("authorization_declined")}});
                    return true;
                }
                if (deviceExpired) {
                    respondJson(response, 400,
                                QJsonObject{{QStringLiteral("error"), QStringLiteral("expired_token")}});
                    return true;
                }
                if (devicePendingOnce && tokenCalls == 1) {
                    respondJson(response, 400,
                                QJsonObject{{QStringLiteral("error"), QStringLiteral("authorization_pending")}});
                    return true;
                }
            }
            if (redirectUriMismatch && request.body.contains("redirect_uri")) {
                respondJson(response, 400,
                            QJsonObject{{QStringLiteral("error"), QStringLiteral("invalid_request")},
                                        {QStringLiteral("error_description"),
                                         QStringLiteral("The provided value for the input parameter "
                                                        "'redirect_uri' is not valid. client_id=secret-leak")}});
                return true;
            }
            if (emptyMicrosoftToken) {
                respondJson(response, 200, QJsonObject{});
                return true;
            }
            respondJson(response, 200,
                        QJsonObject{{QStringLiteral("access_token"), QString::fromLatin1(microsoftToken)},
                                    {QStringLiteral("refresh_token"), QStringLiteral("fake-refresh-token")},
                                    {QStringLiteral("expires_in"), 3600}});
            return true;
        }
        if (host == QStringLiteral("user.auth.xboxlive.com")) {
            respondJson(response, 200,
                        QJsonObject{{QStringLiteral("Token"), QStringLiteral("fake-xbl-token")},
                                    {QStringLiteral("DisplayClaims"),
                                     QJsonObject{{QStringLiteral("xui"),
                                                  QJsonArray{QJsonObject{
                                                      {QStringLiteral("uhs"), QStringLiteral("fake-uhs")}}}}}}});
            return true;
        }
        if (host == QStringLiteral("xsts.auth.xboxlive.com")) {
            if (xstsStatus != 200) {
                respondJson(response, xstsStatus,
                            QJsonObject{{QStringLiteral("XErr"), xstsError}});
                return true;
            }
            respondJson(response, 200,
                        QJsonObject{{QStringLiteral("Token"), QStringLiteral("fake-xsts-token")},
                                    {QStringLiteral("DisplayClaims"),
                                     QJsonObject{{QStringLiteral("xui"),
                                                  QJsonArray{QJsonObject{
                                                      {QStringLiteral("uhs"), QStringLiteral("fake-uhs")},
                                                      {QStringLiteral("xid"), QStringLiteral("fake-xuid")}}}}}}});
            return true;
        }
        if (path.endsWith(QStringLiteral("/authentication/login_with_xbox"))) {
            respondJson(response, 200,
                        QJsonObject{{QStringLiteral("access_token"), QString::fromLatin1(minecraftToken)},
                                    {QStringLiteral("username"), profileName}});
            return true;
        }
        if (path.endsWith(QStringLiteral("/entitlements/mcstore"))) {
            respondJson(response, 200,
                        QJsonObject{{QStringLiteral("items"),
                                     entitled ? QJsonArray{QJsonObject{
                                                    {QStringLiteral("name"),
                                                     QStringLiteral("game_minecraft")}}}
                                              : QJsonArray{}}});
            return true;
        }
        if (path.endsWith(QStringLiteral("/minecraft/profile"))) {
            if (profileMissing) {
                respondJson(response, 404, QJsonObject{});
                return true;
            }
            respondJson(response, 200,
                        QJsonObject{{QStringLiteral("id"), profileId},
                                    {QStringLiteral("name"), profileName}});
            return true;
        }
        response->status = 404;
        return true;
    }
};

void configure(MicrosoftAuth &auth, FakeEnvironment &env)
{
    auth.setConfig(env.config);
    auth.setHttp(env.http());
    auth.setBrowser(env.browser());
    auth.setCallbackFactory(env.callbackFactory());
}

bool hasRequestTo(const QList<AuthRequest> &requests, const QString &host, const QString &suffix)
{
    for (const auto &request : requests) {
        if (request.url.host() == host && request.url.path().endsWith(suffix)) return true;
    }
    return false;
}
}

class AuthTests : public QObject {
    Q_OBJECT

private slots:
    void authorizationCodeSignInConfirmsIdentity()
    {
        FakeEnvironment env;
        MicrosoftAuth auth;
        configure(auth, env);

        const auto result = auth.signIn();
        QVERIFY2(result.ok(), qPrintable(result.reason));
        QCOMPARE(result.identity.name, env.profileName);
        QCOMPARE(result.identity.uuid, env.profileId);
        QCOMPARE(result.identity.accessToken, env.minecraftToken);
        QCOMPARE(result.identity.xuid, QStringLiteral("fake-xuid"));

        // 授权码 + PKCE 换取微软令牌，再依次走 Xbox Live、XSTS、Minecraft 登录、资格与档案。
        const auto requests = env.recorded();
        QCOMPARE(requests.size(), 6);
        QCOMPARE(requests.at(0).url, msauth::tokenEndpoint(QStringLiteral("consumers")));
        QCOMPARE(requests.at(1).url, msauth::xboxLiveEndpoint());
        QCOMPARE(requests.at(2).url, msauth::xstsEndpoint());
        QCOMPARE(requests.at(3).url, msauth::minecraftLoginEndpoint());
        QCOMPARE(requests.at(4).url, msauth::entitlementsEndpoint());
        QCOMPARE(requests.at(5).url, msauth::profileEndpoint());
        QCOMPARE(requests.at(0).verb, QByteArray("POST"));
        QCOMPARE(requests.at(1).verb, QByteArray("POST"));
        QCOMPARE(requests.at(2).verb, QByteArray("POST"));
        QCOMPARE(requests.at(3).verb, QByteArray("POST"));
        QVERIFY(requests.at(0).body.contains("code=fake-authorization-code"));
        QVERIFY(requests.at(0).body.contains("client_id=fake-client-id"));
        QVERIFY(requests.at(0).body.contains("code_verifier="));
        QCOMPARE(requests.at(4).verb, QByteArray("GET"));
        QCOMPARE(requests.at(5).verb, QByteArray("GET"));

        // 系统浏览器承接登录：打开官方授权页，带上 PKCE 与 state。
        const auto opened = env.opened();
        QCOMPARE(opened.size(), 1);
        const auto authorize = opened.first();
        QCOMPARE(authorize.host(), QStringLiteral("login.microsoftonline.com"));
        QVERIFY(authorize.path().endsWith(QStringLiteral("/authorize")));
        const QUrlQuery query(authorize);
        QCOMPARE(query.queryItemValue(QStringLiteral("client_id")), QStringLiteral("fake-client-id"));
        QCOMPARE(query.queryItemValue(QStringLiteral("response_type")), QStringLiteral("code"));
        QCOMPARE(query.queryItemValue(QStringLiteral("code_challenge_method")), QStringLiteral("S256"));
        QVERIFY(!query.queryItemValue(QStringLiteral("code_challenge")).isEmpty());
        QVERIFY(!query.queryItemValue(QStringLiteral("state")).isEmpty());
        QVERIFY(query.queryItemValue(QStringLiteral("scope")).contains(QStringLiteral("XboxLive.signin")));
        QCOMPARE(query.queryItemValue(QStringLiteral("redirect_uri")), env.callbackUri);
    }

    void signInOnlyContactsOfficialServices()
    {
        FakeEnvironment env;
        MicrosoftAuth auth;
        configure(auth, env);
        QVERIFY(auth.signIn().ok());

        const auto requests = env.recorded();
        QVERIFY(!requests.isEmpty());
        for (const auto &request : requests) {
            // 只发往官方服务：不是镜像或下载源，也没有把凭据拼进地址。
            QVERIFY2(msauth::officialHosts().contains(request.url.host()),
                     qPrintable(request.url.toString()));
            QCOMPARE(request.url.scheme(), QStringLiteral("https"));
            QVERIFY(!request.url.toString().contains(QString::fromLatin1(env.microsoftToken)));
            QVERIFY(!request.url.toString().contains(QString::fromLatin1(env.minecraftToken)));
            for (const auto &header : request.headers) {
                if (header.first.toLower() == "authorization") {
                    // 启动凭据只在访问 Minecraft 官方服务时作为 Bearer 令牌出现。
                    QCOMPARE(request.url.host(), QStringLiteral("api.minecraftservices.com"));
                }
            }
        }
        // 微软访问令牌只出现在发往 Xbox Live 的令牌交换请求体里。
        for (const auto &request : requests) {
            if (request.body.contains(env.microsoftToken))
                QCOMPARE(request.url.host(), QStringLiteral("user.auth.xboxlive.com"));
        }
    }

    void authorizationDeclinedByPlayerIsCancelled()
    {
        FakeEnvironment env;
        env.declineInBrowser = true;
        MicrosoftAuth auth;
        configure(auth, env);

        const auto result = auth.signIn();
        QCOMPARE(result.failure, MicrosoftAuthFailure::Cancelled);
        QVERIFY(result.reason.contains(QStringLiteral("取消")));
        // 不复述回调地址里的原始授权参数。
        QVERIFY(!result.reason.contains(QStringLiteral("access_denied")));
        QVERIFY(result.suggestion.contains(QStringLiteral("离线")));
        QVERIFY(!result.identity.isValid());
        QVERIFY(env.recorded().isEmpty());
    }

    void authorizationStateMismatchAbortsBeforeTokenExchange()
    {
        FakeEnvironment env;
        env.tamperState = true;
        MicrosoftAuth auth;
        configure(auth, env);

        const auto result = auth.signIn();
        QCOMPARE(result.failure, MicrosoftAuthFailure::InvalidResponse);
        QVERIFY(result.reason.contains(QStringLiteral("状态码")));
        QVERIFY(!result.identity.isValid());
        QVERIFY(env.recorded().isEmpty());
    }

    void callbackCancellationKeepsNoIdentity()
    {
        FakeEnvironment env;
        env.cancelInBrowser = true;
        MicrosoftAuth auth;
        configure(auth, env);

        const auto result = auth.signIn();
        QCOMPARE(result.failure, MicrosoftAuthFailure::Cancelled);
        QVERIFY(result.reason.contains(QStringLiteral("取消")));
        QVERIFY(!result.identity.isValid());
        QVERIFY(env.recorded().isEmpty());
    }

    void cancellingBeforeTheWorkerStartsIsHonoured()
    {
        FakeEnvironment env;
        MicrosoftAuth auth;
        configure(auth, env);
        // 界面在启动后台线程前清除旧状态，随后立即取消：线程开始后必须看到取消请求。
        auth.resetCancellation();
        auth.cancel();
        const auto result = auth.signIn();
        QCOMPARE(result.failure, MicrosoftAuthFailure::Cancelled);
        QVERIFY(result.reason.contains(QStringLiteral("取消")));
        QVERIFY(env.recorded().isEmpty());
        QVERIFY(env.opened().isEmpty());
    }

    void unofficialVerificationUriIsRejected()
    {
        FakeEnvironment env;
        env.verificationUri = QStringLiteral("https://example.invalid/device");
        MicrosoftAuth auth;
        auth.setConfig(env.config);
        auth.setHttp(env.http());
        auth.setBrowser(env.browser());
        auth.setCallbackFactory({});
        bool codeShown = false;
        auth.setDeviceCodeHandler(
            [&codeShown](const QString &, const QUrl &, int) { codeShown = true; });

        const auto result = auth.signIn();
        QCOMPARE(result.failure, MicrosoftAuthFailure::InvalidResponse);
        QVERIFY(result.reason.contains(QStringLiteral("验证地址")));
        QVERIFY(!codeShown);
        QVERIFY(env.opened().isEmpty());
        QCOMPARE(env.recorded().size(), 1);  // 只申请了设备码，没有继续轮询
        QCOMPARE(env.tokenCalls, 0);
    }

    void cancelWhileWaitingForBrowserStopsTheFlow()
    {
        FakeEnvironment env;
        auto blocking = std::make_shared<BlockingCallback>();
        MicrosoftAuth auth;
        auth.setConfig(env.config);
        auth.setHttp(env.http());
        auth.setBrowser([](const QUrl &) { return true; });
        auth.setCallbackFactory(
            [blocking](QString *) -> std::shared_ptr<AuthCallback> { return blocking; });

        std::thread canceller([&auth] {
            QThread::msleep(50);
            auth.cancel();
        });
        const auto result = auth.signIn();
        canceller.join();

        QCOMPARE(result.failure, MicrosoftAuthFailure::Cancelled);
        QVERIFY(result.reason.contains(QStringLiteral("取消")));
        QVERIFY(!result.identity.isValid());
        QVERIFY(env.recorded().isEmpty());
    }

    void missingRegistrationMakesNoRequests()
    {
        FakeEnvironment env;
        env.config.clientId.clear();
        MicrosoftAuth auth;
        configure(auth, env);

        const auto result = auth.signIn();
        QCOMPARE(result.failure, MicrosoftAuthFailure::MissingRegistration);
        QVERIFY(result.reason.contains(QStringLiteral("接入配置")));
        QVERIFY(result.suggestion.contains(QStringLiteral("Client ID")));
        QVERIFY(env.recorded().isEmpty());
        QVERIFY(env.opened().isEmpty());
    }

    void listenerFailureFallsBackToDeviceCode()
    {
        FakeEnvironment env;
        env.listenerUnavailable = true;
        MicrosoftAuth auth;
        configure(auth, env);

        const auto result = auth.signIn();
        QVERIFY2(result.ok(), qPrintable(result.reason));
        const auto requests = env.recorded();
        QVERIFY(!requests.isEmpty());
        QCOMPARE(requests.first().url, msauth::deviceCodeEndpoint(QStringLiteral("consumers")));
        const auto opened = env.opened();
        QCOMPARE(opened.size(), 1);
        QCOMPARE(opened.first(), QUrl(env.verificationUri));
    }

    void deviceCodePollsUntilAuthorized()
    {
        FakeEnvironment env;
        env.devicePendingOnce = true;
        MicrosoftAuth auth;
        auth.setConfig(env.config);
        auth.setHttp(env.http());
        auth.setBrowser(env.browser());
        // 没有本地回调实现时自动使用设备码流程。
        QString userCode;
        QUrl verificationUri;
        int expiresIn = 0;
        auth.setDeviceCodeHandler([&](const QString &code, const QUrl &uri, int seconds) {
            userCode = code;
            verificationUri = uri;
            expiresIn = seconds;
        });

        const auto result = auth.signIn();
        QVERIFY2(result.ok(), qPrintable(result.reason));
        QCOMPARE(userCode, QStringLiteral("FAKE-CODE"));
        QCOMPARE(verificationUri, QUrl(env.verificationUri));
        QCOMPARE(expiresIn, env.deviceExpires);
        // 先返回授权等待，再取得令牌；浏览器打开的是设备码验证地址。
        QCOMPARE(env.tokenCalls, 2);
        QCOMPARE(env.opened().size(), 1);
        QCOMPARE(env.opened().first(), QUrl(env.verificationUri));
        QCOMPARE(result.identity.name, env.profileName);
    }

    void deviceCodeDeclinedByPlayerIsCancelled()
    {
        FakeEnvironment env;
        env.deviceDeclined = true;
        MicrosoftAuth auth;
        auth.setConfig(env.config);
        auth.setHttp(env.http());
        auth.setBrowser(env.browser());
        auth.setCallbackFactory({});

        const auto result = auth.signIn();
        QCOMPARE(result.failure, MicrosoftAuthFailure::Cancelled);
        QVERIFY(result.reason.contains(QStringLiteral("取消")));
        QVERIFY(!result.identity.isValid());
    }

    void deviceCodeExpiryAsksToRetry()
    {
        FakeEnvironment env;
        env.deviceExpired = true;
        MicrosoftAuth auth;
        auth.setConfig(env.config);
        auth.setHttp(env.http());
        auth.setBrowser(env.browser());
        auth.setCallbackFactory({});

        const auto result = auth.signIn();
        QCOMPARE(result.failure, MicrosoftAuthFailure::RequestFailed);
        QVERIFY(result.reason.contains(QStringLiteral("过期")));
        QVERIFY(result.suggestion.contains(QStringLiteral("重新登录")));
    }

    void networkFailureIsReportedAndRetrySucceeds()
    {
        FakeEnvironment env;
        MicrosoftAuth auth;
        configure(auth, env);

        env.networkFailure = true;
        const auto failed = auth.signIn();
        QCOMPARE(failed.failure, MicrosoftAuthFailure::RequestFailed);
        QVERIFY(failed.reason.contains(QStringLiteral("无法连接")));
        QVERIFY(failed.suggestion.contains(QStringLiteral("重试")));
        QVERIFY(!failed.identity.isValid());

        env.networkFailure = false;
        const auto retried = auth.signIn();
        QVERIFY2(retried.ok(), qPrintable(retried.reason));
        QCOMPARE(retried.identity.name, env.profileName);
    }

    void entitlementMissingCannotConfirmQualification()
    {
        FakeEnvironment env;
        env.entitled = false;
        MicrosoftAuth auth;
        configure(auth, env);

        const auto result = auth.signIn();
        QCOMPARE(result.failure, MicrosoftAuthFailure::EntitlementUnconfirmed);
        QVERIFY(result.reason.contains(QStringLiteral("没有 Minecraft Java 版")));
        QVERIFY(result.suggestion.contains(QStringLiteral("不会自动改用离线身份")));
        QVERIFY(!result.identity.isValid());
        // 资格未确认时不再读取档案。
        QVERIFY(!hasRequestTo(env.recorded(), QStringLiteral("api.minecraftservices.com"),
                              QStringLiteral("/minecraft/profile")));
    }

    void missingProfileCannotConfirmQualification()
    {
        FakeEnvironment env;
        env.profileMissing = true;
        MicrosoftAuth auth;
        configure(auth, env);

        const auto result = auth.signIn();
        QCOMPARE(result.failure, MicrosoftAuthFailure::EntitlementUnconfirmed);
        QVERIFY(result.reason.contains(QStringLiteral("没有 Minecraft 档案")));
        QVERIFY(!result.identity.isValid());
    }

    void missingXboxAccountIsExplained()
    {
        FakeEnvironment env;
        env.xstsStatus = 401;
        env.xstsError = 2148916233;
        MicrosoftAuth auth;
        configure(auth, env);

        const auto result = auth.signIn();
        QCOMPARE(result.failure, MicrosoftAuthFailure::EntitlementUnconfirmed);
        QVERIFY(result.reason.contains(QStringLiteral("Xbox 档案")));
        QVERIFY(result.suggestion.contains(QStringLiteral("不会自动改用离线身份")));
    }

    void browserOpenFailureIsReported()
    {
        FakeEnvironment env;
        env.browserUnavailable = true;
        MicrosoftAuth auth;
        configure(auth, env);

        const auto result = auth.signIn();
        QCOMPARE(result.failure, MicrosoftAuthFailure::RequestFailed);
        QVERIFY(result.reason.contains(QStringLiteral("浏览器")));
        QVERIFY(env.recorded().isEmpty());
    }

    void invalidTokenResponseIsRejected()
    {
        FakeEnvironment env;
        env.emptyMicrosoftToken = true;
        MicrosoftAuth auth;
        configure(auth, env);

        const auto result = auth.signIn();
        QCOMPARE(result.failure, MicrosoftAuthFailure::InvalidResponse);
        QVERIFY(result.reason.contains(QStringLiteral("访问令牌")));
        QVERIFY(!result.identity.isValid());
    }

    void failureMessagesAreRedacted()
    {
        FakeEnvironment env;
        env.networkFailure = true;
        env.networkError = QStringLiteral(
            "连接中断 accessToken=fake-secret-value refresh_token: fake-refresh-value");
        MicrosoftAuth auth;
        configure(auth, env);

        const auto result = auth.signIn();
        QCOMPARE(result.failure, MicrosoftAuthFailure::RequestFailed);
        QVERIFY(result.reason.contains(QStringLiteral("[已隐藏]")));
        QVERIFY(!result.reason.contains(QStringLiteral("fake-secret-value")));
        QVERIFY(!result.reason.contains(QStringLiteral("fake-refresh-value")));
    }

    void crossDomainRedirectsAreNotFollowed()
    {
        const QUrl entitlements = msauth::entitlementsEndpoint();
        const QUrl sameHost(QStringLiteral("https://api.minecraftservices.com/account"));
        const QUrl otherHost(QStringLiteral("https://example.invalid/collect"));
        const QUrl downgraded(QStringLiteral("http://api.minecraftservices.com/account"));
        QVERIFY(msauth::redirectKeepsCredentialsSafe("GET", entitlements, sameHost));
        QVERIFY(!msauth::redirectKeepsCredentialsSafe("GET", entitlements, otherHost));
        QVERIFY(!msauth::redirectKeepsCredentialsSafe("GET", entitlements, downgraded));
        QVERIFY(!msauth::redirectKeepsCredentialsSafe("POST", entitlements, sameHost));
        // 不同官方主机之间也不互相转交登录凭据。
        QVERIFY(!msauth::redirectKeepsCredentialsSafe("GET", entitlements,
                                                      msauth::xstsEndpoint()));
    }

    void officialEndpointsAreHttpsAndMatchAllowlist()
    {
        QCOMPARE(msauth::officialHosts().size(), 4);
        const QList<QUrl> endpoints{msauth::deviceCodeEndpoint(QStringLiteral("consumers")),
                                    msauth::tokenEndpoint(QStringLiteral("consumers")),
                                    msauth::authorizeEndpoint(QStringLiteral("consumers")),
                                    msauth::xboxLiveEndpoint(), msauth::xstsEndpoint(),
                                    msauth::minecraftLoginEndpoint(), msauth::entitlementsEndpoint(),
                                    msauth::profileEndpoint()};
        for (const auto &url : endpoints) {
            QCOMPARE(url.scheme(), QStringLiteral("https"));
            QVERIFY(msauth::officialHosts().contains(url.host()));
        }
    }

    void signInExposesRefreshTokenForPersistence()
    {
        FakeEnvironment env;
        MicrosoftAuth auth;
        auth.setConfig(env.config);
        auth.setHttp(env.http());
        auth.setBrowser(env.browser());
        auth.setCallbackFactory(env.callbackFactory());
        const auto result = auth.signIn();
        QVERIFY(result.ok());
        QCOMPARE(result.identity.refreshToken, QStringLiteral("fake-refresh-token"));
    }

    void refreshTokenSilentlyRestoresIdentity()
    {
        FakeEnvironment env;
        MicrosoftAuth auth;
        auth.setConfig(env.config);
        auth.setHttp(env.http());
        const auto result = auth.refresh(QStringLiteral("saved-refresh-token"));
        QVERIFY2(result.ok(), qPrintable(result.reason));
        QCOMPARE(result.identity.name, env.profileName);
        QCOMPARE(result.identity.refreshToken, QStringLiteral("fake-refresh-token"));
        const auto recorded = env.recorded();
        QVERIFY(!recorded.isEmpty());
        QVERIFY(recorded.first().body.contains("grant_type=refresh_token"));
        QVERIFY(recorded.first().body.contains("saved-refresh-token"));
        QVERIFY(recorded.first().url.host() == QStringLiteral("login.microsoftonline.com"));
    }

    void refreshFailureRequiresReloginWithoutOfflineFallback()
    {
        FakeEnvironment env;
        env.networkFailure = true;
        MicrosoftAuth auth;
        auth.setConfig(env.config);
        auth.setHttp(env.http());
        const auto result = auth.refresh(QStringLiteral("saved-refresh-token"));
        QVERIFY(!result.ok());
        QVERIFY(result.identity.accessToken.isEmpty());
        QVERIFY(result.reason.contains(QStringLiteral("重新登录")) || result.suggestion.contains(QStringLiteral("重新登录")));
    }

    void redirectUriMismatchExplainsRegistrationWithoutEchoingRawError()
    {
        FakeEnvironment env;
        env.redirectUriMismatch = true;
        MicrosoftAuth auth;
        auth.setConfig(env.config);
        auth.setHttp(env.http());
        auth.setBrowser(env.browser());
        auth.setCallbackFactory(env.callbackFactory());
        const auto result = auth.signIn();
        QVERIFY(!result.ok());
        QCOMPARE(result.failure, MicrosoftAuthFailure::RequestFailed);
        QVERIFY(result.reason.contains(QStringLiteral("重定向 URI")));
        QVERIFY(result.suggestion.contains(QStringLiteral("http://localhost")));
        QVERIFY(!result.reason.contains(QStringLiteral("client_id=secret-leak")));
        QVERIFY(!result.suggestion.contains(QStringLiteral("client_id=secret-leak")));
    }
};

QTEST_GUILESS_MAIN(AuthTests)

#include "tst_auth.moc"
