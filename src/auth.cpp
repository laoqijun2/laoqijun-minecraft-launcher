#include "auth.h"

#include "diagnostics.h"
#include "i18n.h"
#include "launch.h"

// 本地接入配置开关：qmake 传 DEFINES+=LAUNCHER_NO_LOCAL_AUTH 时整块跳过，连 auth_local.h
// 是否存在的探测都不进行，彻底不读取本机配置；未定义时行为与原先完全一致。
#if !defined(LAUNCHER_NO_LOCAL_AUTH)
#  if defined(__has_include)
#    if __has_include("auth_local.h")
#      include "auth_local.h"
#      define LAUNCHER_HAS_LOCAL_CLIENT_ID 1
#    endif
#  endif
#endif

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QThread>
#include <QUrlQuery>
#include <QtGlobal>

namespace {
constexpr int pollChunkMs = 100;
constexpr int defaultPollIntervalSeconds = 5;

// 当前线程正在进行的登录的取消标志。真实网络取数（authfetch.cpp）在等待响应期间
// 通过 currentAuthCancelFlag() 读取它，置位时中止在途请求；测试注入的取数实现不读取。
thread_local const std::atomic_bool *t_authCancelFlag = nullptr;

struct AuthCancelScope {
    explicit AuthCancelScope(const std::atomic_bool *flag)
        : previous(t_authCancelFlag)
    {
        t_authCancelFlag = flag;
    }
    ~AuthCancelScope() { t_authCancelFlag = previous; }
    const std::atomic_bool *previous;
};

// 百分号编码的表单字段；空白编码为 %20，避免被当成 +。
QString formEncode(const QList<QPair<QString, QString>> &fields)
{
    QStringList parts;
    parts.reserve(fields.size());
    for (const auto &field : fields) {
        parts << QString::fromLatin1(QUrl::toPercentEncoding(field.first)) + '='
                     + QString::fromLatin1(QUrl::toPercentEncoding(field.second));
    }
    return parts.join('&');
}

QString base64Url(const QByteArray &bytes)
{
    return QString::fromLatin1(bytes.toBase64(QByteArray::Base64UrlEncoding
                                              | QByteArray::OmitTrailingEquals));
}

QByteArray randomBytes(int count)
{
    QByteArray bytes(count, Qt::Uninitialized);
    for (int index = 0; index < count; index += 4) {
        const auto value = QRandomGenerator::system()->generate();
        for (int offset = 0; offset < 4 && index + offset < count; ++offset)
            bytes[index + offset] = char((value >> (offset * 8)) & 0xff);
    }
    return bytes;
}

QString randomToken(int bytes)
{
    return base64Url(randomBytes(bytes));
}

bool isOfficialAddress(const QUrl &url)
{
    return url.scheme() == QStringLiteral("https")
        && msauth::officialHosts().contains(url.host(), Qt::CaseInsensitive);
}

QJsonObject parseObject(const QByteArray &body)
{
    const auto document = QJsonDocument::fromJson(body);
    return document.isObject() ? document.object() : QJsonObject{};
}

QString xuiField(const QJsonObject &json, const QString &field)
{
    const auto xui = json.value("DisplayClaims").toObject().value("xui").toArray();
    if (xui.isEmpty()) return {};
    return xui.first().toObject().value(field).toString();
}
}

const std::atomic_bool *currentAuthCancelFlag()
{
    return t_authCancelFlag;
}

namespace msauth {
QUrl deviceCodeEndpoint(const QString &tenant)
{
    return QUrl(QStringLiteral("https://login.microsoftonline.com/%1/oauth2/v2.0/devicecode")
                    .arg(tenant));
}

QUrl tokenEndpoint(const QString &tenant)
{
    return QUrl(QStringLiteral("https://login.microsoftonline.com/%1/oauth2/v2.0/token")
                    .arg(tenant));
}

QUrl authorizeEndpoint(const QString &tenant)
{
    return QUrl(QStringLiteral("https://login.microsoftonline.com/%1/oauth2/v2.0/authorize")
                    .arg(tenant));
}

QUrl xboxLiveEndpoint()
{
    return QUrl(QStringLiteral("https://user.auth.xboxlive.com/user/authenticate"));
}

QUrl xstsEndpoint()
{
    return QUrl(QStringLiteral("https://xsts.auth.xboxlive.com/xsts/authorize"));
}

QUrl minecraftLoginEndpoint()
{
    return QUrl(QStringLiteral("https://api.minecraftservices.com/authentication/login_with_xbox"));
}

QUrl entitlementsEndpoint()
{
    return QUrl(QStringLiteral("https://api.minecraftservices.com/entitlements/mcstore"));
}

QUrl profileEndpoint()
{
    return QUrl(QStringLiteral("https://api.minecraftservices.com/minecraft/profile"));
}

QStringList officialHosts()
{
    return {QStringLiteral("login.microsoftonline.com"),
            QStringLiteral("user.auth.xboxlive.com"),
            QStringLiteral("xsts.auth.xboxlive.com"),
            QStringLiteral("api.minecraftservices.com")};
}

bool redirectKeepsCredentialsSafe(const QByteArray &verb, const QUrl &from, const QUrl &to)
{
    return verb.compare("GET", Qt::CaseInsensitive) == 0 && to.isValid()
        && to.scheme() == QStringLiteral("https")
        && from.host().compare(to.host(), Qt::CaseInsensitive) == 0
        && officialHosts().contains(to.host(), Qt::CaseInsensitive);
}

bool isOfficialVerificationUri(const QUrl &url)
{
    if (!url.isValid() || url.scheme() != QStringLiteral("https")) return false;
    // 微软设备码页面使用 microsoft.com 及其子域；只接受这一类 HTTPS 入口。
    const auto host = url.host().toLower();
    return host == QStringLiteral("microsoft.com")
        || host.endsWith(QStringLiteral(".microsoft.com"));
}
}

MicrosoftAppConfig MicrosoftAppConfig::fromEnvironment()
{
    MicrosoftAppConfig config;
#ifdef LAUNCHER_HAS_LOCAL_CLIENT_ID
    // 本机未跟踪文件提供项目自己的接入配置；环境变量可覆盖。
    config.clientId = QString::fromLatin1(local_auth::kMicrosoftClientId).trimmed();
#endif
    const auto envClientId = qEnvironmentVariable("LAUNCHER_MS_CLIENT_ID").trimmed();
    if (!envClientId.isEmpty()) config.clientId = envClientId;
    const auto tenant = qEnvironmentVariable("LAUNCHER_MS_TENANT").trimmed();
    if (!tenant.isEmpty()) config.tenant = tenant;
    return config;
}

MicrosoftAuth::MicrosoftAuth() = default;

MicrosoftAuth::~MicrosoftAuth()
{
    cancel();
}

void MicrosoftAuth::setDeviceCodeHandler(
    std::function<void(const QString &, const QUrl &, int)> handler)
{
    deviceCodeHandler = std::move(handler);
}

void MicrosoftAuth::setStatusHandler(std::function<void(const QString &)> handler)
{
    statusHandler = std::move(handler);
}

void MicrosoftAuth::cancel()
{
    cancelRequested.store(true);
    std::shared_ptr<AuthCallback> callback;
    {
        std::lock_guard<std::mutex> lock(callbackMutex);
        callback = activeCallback;
    }
    if (callback) callback->cancel();
}

void MicrosoftAuth::resetCancellation()
{
    cancelRequested.store(false);
}

bool MicrosoftAuth::cancelIfRequested()
{
    if (!cancelRequested.load()) return false;
    fail(MicrosoftAuthFailure::Cancelled,
         i18n::text("accounts.common.cancel.reason"),
         i18n::text("accounts.common.cancel.suggestion"));
    return true;
}

void MicrosoftAuth::reportStatus(const QString &status)
{
    diagnostics::append(QStringLiteral("auth"), status);
    if (statusHandler) statusHandler(status);
}

bool MicrosoftAuth::fail(MicrosoftAuthFailure kind, const QString &reason,
                         const QString &suggestion)
{
    failureKind = kind;
    failureReason = redactSecrets(reason);
    failureSuggestion = suggestion;
    return false;
}

void MicrosoftAuth::clearFailure()
{
    failureKind = MicrosoftAuthFailure::None;
    failureReason.clear();
    failureSuggestion.clear();
}

MicrosoftAuthResult MicrosoftAuth::failedResult() const
{
    MicrosoftAuthResult result;
    result.failure = failureKind;
    result.reason = failureReason;
    result.suggestion = failureSuggestion;
    return result;
}

bool MicrosoftAuth::waitWithCancel(qint64 milliseconds)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < milliseconds) {
        if (cancelRequested.load()) return false;
        QThread::msleep(static_cast<unsigned long>(
            qMin<qint64>(pollChunkMs, milliseconds - timer.elapsed())));
    }
    return !cancelRequested.load();
}

bool MicrosoftAuth::send(const AuthRequest &request, AuthResponse *response)
{
    *response = AuthResponse{};
    // 取消后不再发出任何请求。
    if (cancelIfRequested()) return false;
    // 身份验证信息只发往官方服务：地址不符合时在本地拒绝，请求不会离开本机。
    if (!isOfficialAddress(request.url)) {
        return fail(MicrosoftAuthFailure::RequestFailed,
                    i18n::text("accounts.auth.error.target_not_official"),
                    i18n::text("accounts.auth.suggestion.target_not_official"));
    }
    if (!transport) {
        return fail(MicrosoftAuthFailure::RequestFailed,
                    i18n::text("accounts.auth.error.no_transport"),
                    i18n::text("accounts.auth.suggestion.no_transport"));
    }
    // 在调用取数实现期间暴露本轮登录的取消标志：真实取数据此 abort 在途请求。
    AuthCancelScope cancelScope(&cancelRequested);
    if (!transport(request, response)) {
        // 取消导致的中止按取消处理，不显示为网络失败。
        if (cancelIfRequested()) return false;
        const auto detail = response->error.isEmpty() ? i18n::text("accounts.auth.error.network_request_failed")
                                                      : response->error;
        return fail(MicrosoftAuthFailure::RequestFailed,
                    i18n::text("accounts.auth.error.connect_failed").arg(request.url.host(), detail),
                    i18n::text("accounts.auth.suggestion.connect_failed"));
    }
    return true;
}

bool MicrosoftAuth::postForm(const QUrl &url, const QList<QPair<QString, QString>> &fields,
                             AuthResponse *response, QJsonObject *json)
{
    AuthRequest request;
    request.url = url;
    request.verb = "POST";
    request.body = formEncode(fields).toUtf8();
    request.headers.append({QByteArray("Content-Type"),
                            QByteArray("application/x-www-form-urlencoded")});
    request.headers.append({QByteArray("Accept"), QByteArray("application/json")});
    if (!send(request, response)) return false;
    *json = parseObject(response->body);
    return true;
}

bool MicrosoftAuth::postJson(const QUrl &url, const QJsonObject &body, AuthResponse *response,
                             QJsonObject *json)
{
    AuthRequest request;
    request.url = url;
    request.verb = "POST";
    request.body = QJsonDocument(body).toJson(QJsonDocument::Compact);
    request.headers.append({QByteArray("Content-Type"), QByteArray("application/json")});
    request.headers.append({QByteArray("Accept"), QByteArray("application/json")});
    if (!send(request, response)) return false;
    *json = parseObject(response->body);
    return true;
}

bool MicrosoftAuth::getJson(const QUrl &url, const QString &bearer, AuthResponse *response,
                            QJsonObject *json)
{
    AuthRequest request;
    request.url = url;
    request.verb = "GET";
    request.headers.append({QByteArray("Accept"), QByteArray("application/json")});
    // 访问令牌只放在官方服务的 Authorization 头里，不拼进地址。
    request.headers.append({QByteArray("Authorization"),
                            "Bearer " + bearer.toLatin1()});
    if (!send(request, response)) return false;
    *json = parseObject(response->body);
    return true;
}

MicrosoftAuthResult MicrosoftAuth::signIn(MicrosoftAuthMode requested)
{
    clearFailure();
    callbackUnavailable = false;
    pendingRefreshToken.clear();

    if (!appConfig.configured()) {
        MicrosoftAuthResult result;
        result.failure = MicrosoftAuthFailure::MissingRegistration;
        result.reason = redactSecrets(i18n::text("accounts.auth.error.missing_registration"));
        result.suggestion = i18n::text("accounts.auth.suggestion.missing_registration");
        return result;
    }
    // 后台线程可能比「取消登录」点击更晚开始：先确认没有待处理的取消请求。
    if (cancelIfRequested()) return failedResult();

    auto mode = requested;
    if (mode == MicrosoftAuthMode::Auto) {
        mode = callbacks ? MicrosoftAuthMode::AuthorizationCode : MicrosoftAuthMode::DeviceCode;
    }

    QString microsoftToken;
    if (mode == MicrosoftAuthMode::AuthorizationCode) {
        if (!acquireByAuthorizationCode(&microsoftToken)) {
            // 取消（含取数中止）统一以取消结果返回；即使正在改用设备码或网络失败。
            if (cancelIfRequested()) return failedResult();
            // 本机无法监听环回回调时自动改用设备码；这是登录方式的变化，
            // 不是身份的变化，失败原因会在设备码流程里重新说明。
            if (callbackUnavailable) {
                clearFailure();
                reportStatus(i18n::text("accounts.auth.status.callback_unavailable_fallback"));
                if (!acquireByDeviceCode(&microsoftToken)) return failedResult();
            } else {
                return failedResult();
            }
        }
    } else if (!acquireByDeviceCode(&microsoftToken)) {
        if (cancelIfRequested()) return failedResult();
        return failedResult();
    }
    if (cancelIfRequested()) return failedResult();

    MicrosoftIdentity identity;
    if (!exchangeForMinecraft(microsoftToken, &identity)) return failedResult();
    if (cancelIfRequested()) return failedResult();
    identity.refreshToken = pendingRefreshToken;
    pendingRefreshToken.clear();

    MicrosoftAuthResult result;
    result.identity = identity;
    return result;
}

MicrosoftAuthResult MicrosoftAuth::refresh(const QString &refreshToken)
{
    clearFailure();
    cancelRequested.store(false);
    if (!appConfig.configured()) {
        MicrosoftAuthResult result;
        result.failure = MicrosoftAuthFailure::MissingRegistration;
        result.reason = i18n::text("accounts.auth.error.refresh_missing_registration");
        result.suggestion = i18n::text("accounts.auth.suggestion.refresh_missing_registration");
        return result;
    }
    if (refreshToken.isEmpty()) {
        MicrosoftAuthResult result;
        result.failure = MicrosoftAuthFailure::Cancelled;
        result.reason = i18n::text("accounts.auth.error.refresh_no_token");
        result.suggestion = i18n::text("accounts.auth.suggestion.refresh_no_token");
        return result;
    }
    reportStatus(i18n::text("accounts.auth.status.refreshing_silently"));
    AuthResponse response;
    QJsonObject json;
    if (!postForm(msauth::tokenEndpoint(appConfig.tenant),
                  {{QStringLiteral("client_id"), appConfig.clientId},
                   {QStringLiteral("grant_type"), QStringLiteral("refresh_token")},
                   {QStringLiteral("refresh_token"), refreshToken},
                   {QStringLiteral("scope"), appConfig.scopes.join(' ')}},
                  &response, &json)) {
        fail(MicrosoftAuthFailure::RequestFailed,
             i18n::text("accounts.auth.error.refresh_connect_failed"),
             i18n::text("accounts.auth.suggestion.refresh_relogin"));
        return failedResult();
    }
    if (!response.success()) {
        fail(MicrosoftAuthFailure::RequestFailed,
             i18n::text("accounts.auth.error.refresh_http").arg(response.status),
             i18n::text("accounts.auth.suggestion.refresh_relogin"));
        return failedResult();
    }
    const auto accessToken = json.value("access_token").toString();
    if (accessToken.isEmpty()) {
        fail(MicrosoftAuthFailure::InvalidResponse,
             i18n::text("accounts.auth.error.refresh_no_access_token"),
             i18n::text("accounts.auth.suggestion.relogin"));
        return failedResult();
    }
    MicrosoftIdentity identity;
    if (!exchangeForMinecraft(accessToken, &identity)) return failedResult();
    identity.refreshToken = json.value("refresh_token").toString();
    if (identity.refreshToken.isEmpty()) identity.refreshToken = refreshToken;
    MicrosoftAuthResult result;
    result.identity = identity;
    return result;
}

bool MicrosoftAuth::acquireByAuthorizationCode(QString *microsoftToken)
{
    if (!callbacks) {
        return fail(MicrosoftAuthFailure::RequestFailed,
                    i18n::text("accounts.auth.error.no_callback_impl"),
                    i18n::text("accounts.auth.suggestion.no_callback_impl"));
    }
    QString callbackError;
    auto callback = callbacks(&callbackError);
    if (!callback) {
        callbackUnavailable = true;
        return fail(MicrosoftAuthFailure::RequestFailed,
                    i18n::text("accounts.auth.error.callback_setup_failed")
                        .arg(callbackError.isEmpty() ? i18n::text("accounts.auth.error.callback_port_unavailable")
                                                     : callbackError),
                    i18n::text("accounts.auth.suggestion.callback_setup_failed"));
    }
    {
        std::lock_guard<std::mutex> lock(callbackMutex);
        activeCallback = callback;
    }
    const auto releaseCallback = [this] {
        std::lock_guard<std::mutex> lock(callbackMutex);
        activeCallback.reset();
    };
    // 取消可能发生在回调监听建立之前：这时主动结束这次等待。
    if (cancelIfRequested()) {
        callback->cancel();
        releaseCallback();
        return false;
    }

    const auto verifier = randomToken(48);
    const auto challenge = base64Url(
        QCryptographicHash::hash(verifier.toLatin1(), QCryptographicHash::Sha256));
    const auto state = randomToken(16);
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("client_id"), appConfig.clientId);
    query.addQueryItem(QStringLiteral("response_type"), QStringLiteral("code"));
    query.addQueryItem(QStringLiteral("redirect_uri"), callback->redirectUri().toString());
    query.addQueryItem(QStringLiteral("response_mode"), QStringLiteral("query"));
    query.addQueryItem(QStringLiteral("scope"), appConfig.scopes.join(' '));
    query.addQueryItem(QStringLiteral("state"), state);
    query.addQueryItem(QStringLiteral("code_challenge"), challenge);
    query.addQueryItem(QStringLiteral("code_challenge_method"), QStringLiteral("S256"));
    query.addQueryItem(QStringLiteral("prompt"), QStringLiteral("select_account"));
    auto authorize = msauth::authorizeEndpoint(appConfig.tenant);
    authorize.setQuery(query);

    reportStatus(i18n::text("accounts.auth.status.waiting_for_browser"));
    if (cancelIfRequested()) {
        callback->cancel();
        releaseCallback();
        return false;
    }
    if (!openBrowser || !openBrowser(authorize)) {
        callback->cancel();
        releaseCallback();
        return fail(MicrosoftAuthFailure::RequestFailed,
                    i18n::text("accounts.auth.error.browser_open_failed"),
                    i18n::text("accounts.auth.suggestion.browser_open_failed"));
    }

    const auto answer = callback->wait();
    releaseCallback();
    if (cancelRequested.load() || answer.cancelled)
        return fail(MicrosoftAuthFailure::Cancelled,
                    i18n::text("accounts.common.cancel.reason"),
                    i18n::text("accounts.common.cancel.suggestion"));
    if (!answer.error.isEmpty())
        return fail(MicrosoftAuthFailure::RequestFailed,
                    i18n::text("accounts.auth.error.browser_wait_failed").arg(answer.error),
                    i18n::text("accounts.auth.suggestion.browser_wait_failed"));
    diagnostics::append(QStringLiteral("auth"), i18n::text("accounts.auth.diagnostic.callback_received"));
    if (!answer.redirect.isValid())
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    i18n::text("accounts.auth.error.invalid_callback"),
                    i18n::text("accounts.auth.suggestion.relogin"));

    const QUrlQuery redirected(answer.redirect);
    const auto error = redirected.queryItemValue(QStringLiteral("error"), QUrl::FullyDecoded);
    if (!error.isEmpty()) {
        if (error == QStringLiteral("access_denied")
            || error == QStringLiteral("consent_required")) {
            return fail(MicrosoftAuthFailure::Cancelled,
                        i18n::text("accounts.auth.error.user_cancelled"),
                        i18n::text("accounts.common.cancel.suggestion"));
        }
        return fail(MicrosoftAuthFailure::RequestFailed,
                    i18n::text("accounts.auth.error.provider_error"),
                    i18n::text("accounts.auth.suggestion.relogin"));
    }
    if (redirected.queryItemValue(QStringLiteral("state"), QUrl::FullyDecoded) != state) {
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    i18n::text("accounts.auth.error.state_mismatch"),
                    i18n::text("accounts.auth.suggestion.state_mismatch"));
    }
    const auto code = redirected.queryItemValue(QStringLiteral("code"), QUrl::FullyDecoded);
    if (code.isEmpty())
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    i18n::text("accounts.auth.error.callback_missing_code"),
                    i18n::text("accounts.auth.suggestion.relogin"));

    reportStatus(i18n::text("accounts.auth.status.exchanging_code"));
    AuthResponse response;
    QJsonObject json;
    if (!postForm(msauth::tokenEndpoint(appConfig.tenant),
                  {{QStringLiteral("client_id"), appConfig.clientId},
                   {QStringLiteral("grant_type"), QStringLiteral("authorization_code")},
                   {QStringLiteral("code"), code},
                   {QStringLiteral("redirect_uri"), callback->redirectUri().toString()},
                   {QStringLiteral("code_verifier"), verifier},
                   {QStringLiteral("scope"), appConfig.scopes.join(' ')}},
                  &response, &json)) {
        return false;
    }
    if (!response.success()) {
        diagnostics::append(QStringLiteral("auth"),
                            i18n::text("accounts.auth.diagnostic.code_exchange_failed").arg(response.status));
        // 不复述官方错误文本：其中可能含有这次登录的地址或参数；
        // 但 redirect_uri 不匹配需要给出可操作的注册指引。
        if (response.body.contains("redirect_uri")
            && response.body.contains("invalid_request")) {
            return fail(MicrosoftAuthFailure::RequestFailed,
                        i18n::text("accounts.auth.error.redirect_uri_mismatch"),
                        i18n::text("accounts.auth.suggestion.redirect_uri_mismatch"));
        }
        // 不复述官方错误文本：其中可能含有这次登录的地址或参数。
        return fail(MicrosoftAuthFailure::RequestFailed,
                    i18n::text("accounts.auth.error.signin_http").arg(response.status),
                    i18n::text("accounts.auth.suggestion.relogin_on_network_error"));
    }
    const auto token = json.value("access_token").toString();
    if (token.isEmpty())
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    i18n::text("accounts.auth.error.signin_no_access_token"),
                    i18n::text("accounts.auth.suggestion.relogin"));
    *microsoftToken = token;
    pendingRefreshToken = json.value("refresh_token").toString();
    diagnostics::append(QStringLiteral("auth"), i18n::text("accounts.auth.diagnostic.code_exchange_success"));
    return true;
}

bool MicrosoftAuth::acquireByDeviceCode(QString *microsoftToken)
{
    reportStatus(i18n::text("accounts.auth.status.requesting_device_code"));
    AuthResponse response;
    QJsonObject json;
    if (!postForm(msauth::deviceCodeEndpoint(appConfig.tenant),
                  {{QStringLiteral("client_id"), appConfig.clientId},
                   {QStringLiteral("scope"), appConfig.scopes.join(' ')}},
                  &response, &json)) {
        return false;
    }
    if (!response.success()) {
        // 不复述官方错误文本：其中可能含有这次登录的地址或参数。
        return fail(MicrosoftAuthFailure::RequestFailed,
                    i18n::text("accounts.auth.error.device_code_request_failed").arg(response.status),
                    i18n::text("accounts.auth.suggestion.device_code_request_failed"));
    }
    const auto deviceCode = json.value("device_code").toString();
    const auto userCode = json.value("user_code").toString();
    auto verificationUri = QUrl(json.value("verification_uri").toString());
    if (!verificationUri.isValid())
        verificationUri = QUrl(json.value("verification_url").toString());
    int expiresIn = json.value("expires_in").toInt(900);
    int interval = json.value("interval").toInt(defaultPollIntervalSeconds);
    if (deviceCode.isEmpty() || userCode.isEmpty()) {
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    i18n::text("accounts.auth.error.device_code_incomplete"),
                    i18n::text("accounts.auth.suggestion.relogin"));
    }
    // 显示或打开验证地址之前先确认它是微软的 HTTPS 官方入口：
    // 官方响应里的其他地址一律不展示、不打开。
    if (!msauth::isOfficialVerificationUri(verificationUri)) {
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    i18n::text("accounts.auth.error.verification_uri_not_official"),
                    i18n::text("accounts.auth.suggestion.verification_uri_not_official"));
    }
    if (cancelIfRequested()) return false;
    if (interval < 0) interval = 0;
    if (deviceCodeHandler) deviceCodeHandler(userCode, verificationUri, expiresIn);
    diagnostics::append(QStringLiteral("auth"),
                        i18n::text("accounts.auth.diagnostic.device_code_issued").arg(expiresIn));

    reportStatus(i18n::text("accounts.auth.status.waiting_for_browser"));
    if (cancelIfRequested()) return false;
    if (!openBrowser || !openBrowser(verificationUri))
        return fail(MicrosoftAuthFailure::RequestFailed,
                    i18n::text("accounts.auth.error.browser_open_failed"),
                    i18n::text("accounts.auth.suggestion.browser_open_failed_device_code"));

    QElapsedTimer elapsed;
    elapsed.start();
    const auto budget = static_cast<qint64>(qMax(1, expiresIn)) * 1000;
    while (true) {
        if (cancelIfRequested()) return false;
        if (!waitWithCancel(static_cast<qint64>(interval) * 1000)) {
            cancelIfRequested();
            return false;
        }
        if (elapsed.elapsed() >= budget) {
            return fail(MicrosoftAuthFailure::RequestFailed,
                        i18n::text("accounts.auth.error.device_code_wait_timeout"),
                        i18n::text("accounts.auth.suggestion.device_code_wait_timeout"));
        }
        AuthResponse tokenResponse;
        QJsonObject tokenJson;
        if (!postForm(msauth::tokenEndpoint(appConfig.tenant),
                      {{QStringLiteral("client_id"), appConfig.clientId},
                       {QStringLiteral("grant_type"),
                        QStringLiteral("urn:ietf:params:oauth:grant-type:device_code")},
                       {QStringLiteral("device_code"), deviceCode}},
                      &tokenResponse, &tokenJson)) {
            return false;
        }
        if (tokenResponse.success()) {
            if (cancelIfRequested()) return false;
            const auto token = tokenJson.value("access_token").toString();
            if (token.isEmpty())
                return fail(MicrosoftAuthFailure::InvalidResponse,
                            i18n::text("accounts.auth.error.signin_no_access_token"),
                            i18n::text("accounts.auth.suggestion.relogin"));
            *microsoftToken = token;
            pendingRefreshToken = tokenJson.value("refresh_token").toString();
            diagnostics::append(QStringLiteral("auth"), i18n::text("accounts.auth.diagnostic.device_code_exchange_success"));
            return true;
        }
        const auto error = tokenJson.value("error").toString();
        if (error == QStringLiteral("authorization_pending")) continue;
        if (error == QStringLiteral("slow_down")) {
            interval += 5;
            continue;
        }
        if (error == QStringLiteral("authorization_declined")) {
            return fail(MicrosoftAuthFailure::Cancelled,
                        i18n::text("accounts.auth.error.user_cancelled"),
                        i18n::text("accounts.common.cancel.suggestion"));
        }
        if (error == QStringLiteral("expired_token")) {
            return fail(MicrosoftAuthFailure::RequestFailed,
                        i18n::text("accounts.auth.error.device_code_expired"),
                        i18n::text("accounts.auth.suggestion.device_code_expired"));
        }
        // 不复述官方错误文本：其中可能含有这次登录的地址或参数。
        return fail(MicrosoftAuthFailure::RequestFailed,
                    i18n::text("accounts.auth.error.signin_http").arg(tokenResponse.status),
                    i18n::text("accounts.auth.suggestion.relogin_on_network_error"));
    }
}

bool MicrosoftAuth::exchangeForMinecraft(const QString &microsoftToken,
                                         MicrosoftIdentity *identity)
{
    if (cancelIfRequested()) return false;
    reportStatus(i18n::text("accounts.auth.status.verifying_xbox_live"));
    AuthResponse response;
    QJsonObject json;
    const QJsonObject xboxLiveBody{
        {QStringLiteral("Properties"),
         QJsonObject{{QStringLiteral("AuthMethod"), QStringLiteral("RPS")},
                     {QStringLiteral("SiteName"), QStringLiteral("user.auth.xboxlive.com")},
                     {QStringLiteral("RpsTicket"), QStringLiteral("d=") + microsoftToken}}},
        {QStringLiteral("RelyingParty"), QStringLiteral("http://auth.xboxlive.com")},
        {QStringLiteral("TokenType"), QStringLiteral("JWT")}};
    if (!postJson(msauth::xboxLiveEndpoint(), xboxLiveBody, &response, &json)) return false;
    if (!response.success()) {
        return fail(MicrosoftAuthFailure::RequestFailed,
                    i18n::text("accounts.auth.error.xbox_live_http").arg(response.status),
                    i18n::text("accounts.auth.suggestion.retry_network"));
    }
    const auto xboxLiveToken = json.value("Token").toString();
    const auto userHash = xuiField(json, QStringLiteral("uhs"));
    auto xuid = xuiField(json, QStringLiteral("xid"));
    if (xboxLiveToken.isEmpty() || userHash.isEmpty())
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    i18n::text("accounts.auth.error.xbox_live_incomplete"),
                    i18n::text("accounts.auth.suggestion.relogin"));
    if (cancelIfRequested()) return false;

    reportStatus(i18n::text("accounts.auth.status.confirming_xbox_identity"));
    const QJsonObject xstsBody{
        {QStringLiteral("Properties"),
         QJsonObject{{QStringLiteral("SandboxId"), QStringLiteral("RETAIL")},
                     {QStringLiteral("UserTokens"), QJsonArray{xboxLiveToken}}}},
        {QStringLiteral("RelyingParty"), QStringLiteral("rp://api.minecraftservices.com/")},
        {QStringLiteral("TokenType"), QStringLiteral("JWT")}};
    if (!postJson(msauth::xstsEndpoint(), xstsBody, &response, &json)) return false;
    if (!response.success()) {
        // XErr 的数值超过 32 位有符号整数范围，按 64 位比较。
        const auto xerr = json.value("XErr").toVariant().toLongLong();
        if (xerr == 2148916233) {
            return fail(MicrosoftAuthFailure::EntitlementUnconfirmed,
                        i18n::text("accounts.auth.error.no_xbox_profile"),
                        i18n::text("accounts.auth.suggestion.no_xbox_profile"));
        }
        if (xerr == 2148916235) {
            return fail(MicrosoftAuthFailure::RequestFailed,
                        i18n::text("accounts.auth.error.region_unavailable"),
                        i18n::text("accounts.auth.suggestion.region_unavailable"));
        }
        if (xerr == 2148916238) {
            return fail(MicrosoftAuthFailure::RequestFailed,
                        i18n::text("accounts.auth.error.child_account"),
                        i18n::text("accounts.auth.suggestion.child_account"));
        }
        return fail(MicrosoftAuthFailure::RequestFailed,
                    xerr != 0
                        ? i18n::text("accounts.auth.error.xbox_auth_http_xerr")
                              .arg(response.status).arg(xerr)
                        : i18n::text("accounts.auth.error.xbox_auth_http").arg(response.status),
                    i18n::text("accounts.auth.suggestion.retry_network"));
    }
    const auto xstsToken = json.value("Token").toString();
    if (xstsToken.isEmpty())
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    i18n::text("accounts.auth.error.xbox_auth_no_token"),
                    i18n::text("accounts.auth.suggestion.relogin"));
    if (xuid.isEmpty()) xuid = xuiField(json, QStringLiteral("xid"));
    if (cancelIfRequested()) return false;

    reportStatus(i18n::text("accounts.auth.status.signing_in_minecraft"));
    const QJsonObject loginBody{
        {QStringLiteral("identityToken"),
         QStringLiteral("XBL3.0 x=%1;%2").arg(userHash, xstsToken)}};
    if (!postJson(msauth::minecraftLoginEndpoint(), loginBody, &response, &json)) return false;
    if (!response.success()) {
        if (response.status == 401 || response.status == 403) {
            return fail(MicrosoftAuthFailure::EntitlementUnconfirmed,
                        i18n::text("accounts.auth.error.minecraft_login_rejected"),
                        i18n::text("accounts.auth.suggestion.minecraft_login_rejected"));
        }
        return fail(MicrosoftAuthFailure::RequestFailed,
                    i18n::text("accounts.auth.error.minecraft_login_http").arg(response.status),
                    i18n::text("accounts.auth.suggestion.retry_network"));
    }
    const auto minecraftToken = json.value("access_token").toString();
    if (minecraftToken.isEmpty())
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    i18n::text("accounts.auth.error.minecraft_login_no_token"),
                    i18n::text("accounts.auth.suggestion.relogin"));
    if (cancelIfRequested()) return false;

    reportStatus(i18n::text("accounts.auth.status.confirming_minecraft_entitlement"));
    if (!getJson(msauth::entitlementsEndpoint(), minecraftToken, &response, &json)) return false;
    if (!response.success()) {
        if (response.status == 401) {
            return fail(MicrosoftAuthFailure::RequestFailed,
                        i18n::text("accounts.auth.error.minecraft_token_rejected"),
                        i18n::text("accounts.auth.suggestion.relogin"));
        }
        return fail(MicrosoftAuthFailure::RequestFailed,
                    i18n::text("accounts.auth.error.minecraft_entitlement_http")
                        .arg(response.status),
                    i18n::text("accounts.auth.suggestion.retry_network"));
    }
    if (json.value("items").toArray().isEmpty()) {
        return fail(MicrosoftAuthFailure::EntitlementUnconfirmed,
                    i18n::text("accounts.auth.error.no_minecraft_java"),
                    i18n::text("accounts.auth.suggestion.no_minecraft_java"));
    }

    reportStatus(i18n::text("accounts.auth.status.reading_minecraft_profile"));
    if (!getJson(msauth::profileEndpoint(), minecraftToken, &response, &json)) return false;
    if (response.status == 404) {
        return fail(MicrosoftAuthFailure::EntitlementUnconfirmed,
                    i18n::text("accounts.auth.error.no_minecraft_profile"),
                    i18n::text("accounts.auth.suggestion.no_minecraft_profile"));
    }
    if (!response.success())
        return fail(MicrosoftAuthFailure::RequestFailed,
                    i18n::text("accounts.auth.error.minecraft_profile_http").arg(response.status),
                    i18n::text("accounts.auth.suggestion.retry_network"));

    MicrosoftIdentity found;
    found.name = json.value("name").toString();
    found.uuid = json.value("id").toString();
    found.accessToken = minecraftToken;
    found.xuid = xuid;
    if (!found.isValid())
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    i18n::text("accounts.auth.error.minecraft_profile_incomplete"),
                    i18n::text("accounts.auth.suggestion.relogin"));
    if (cancelIfRequested()) return false;
    *identity = found;
    return true;
}
