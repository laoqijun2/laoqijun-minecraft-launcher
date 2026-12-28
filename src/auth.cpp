#include "auth.h"

#include "diagnostics.h"
#include "launch.h"

#if defined(__has_include)
#  if __has_include("auth_local.h")
#    include "auth_local.h"
#    define LAUNCHER_HAS_LOCAL_CLIENT_ID 1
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
         QStringLiteral("已取消微软登录，本次没有切换身份。"),
         QStringLiteral("可以重新登录微软账号，或手动改选已保存的离线账号。"));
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
                    QStringLiteral("登录请求的目标不是官方服务，已中止本次登录。"),
                    QStringLiteral("请检查网络设置后重试；启动器不会把登录凭据发往其他地址。"));
    }
    if (!transport) {
        return fail(MicrosoftAuthFailure::RequestFailed,
                    QStringLiteral("没有可用的网络取数实现，无法完成微软登录。"),
                    QStringLiteral("请重新启动启动器后重试。"));
    }
    // 在调用取数实现期间暴露本轮登录的取消标志：真实取数据此 abort 在途请求。
    AuthCancelScope cancelScope(&cancelRequested);
    if (!transport(request, response)) {
        // 取消导致的中止按取消处理，不显示为网络失败。
        if (cancelIfRequested()) return false;
        const auto detail = response->error.isEmpty() ? QStringLiteral("网络请求失败")
                                                      : response->error;
        return fail(MicrosoftAuthFailure::RequestFailed,
                    QStringLiteral("无法连接 %1：%2").arg(request.url.host(), detail),
                    QStringLiteral("检查网络连接后重试；也可以手动改选已保存的离线账号。"));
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
        result.reason = redactSecrets(QStringLiteral(
            "缺少项目自己的微软应用接入配置（Client ID），无法开始微软登录。"));
        result.suggestion = QStringLiteral(
            "配置项目应用的 Client ID 与 Minecraft 应用白名单后重试；"
            "也可以手动改选已保存的离线账号。");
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
                reportStatus(QStringLiteral("无法建立本地登录回调，改用设备码登录…"));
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
        result.reason = QStringLiteral("缺少项目自己的微软应用接入配置，无法刷新登录状态。");
        result.suggestion = QStringLiteral("配置接入配置后重新登录微软账号，或手动改选离线账号。");
        return result;
    }
    if (refreshToken.isEmpty()) {
        MicrosoftAuthResult result;
        result.failure = MicrosoftAuthFailure::Cancelled;
        result.reason = QStringLiteral("没有保存的刷新令牌，需要重新登录微软账号。");
        result.suggestion = QStringLiteral("重新登录微软账号；本次不会自动改用离线身份。");
        return result;
    }
    reportStatus(QStringLiteral("正在静默刷新微软登录状态…"));
    AuthResponse response;
    QJsonObject json;
    if (!postForm(msauth::tokenEndpoint(appConfig.tenant),
                  {{QStringLiteral("client_id"), appConfig.clientId},
                   {QStringLiteral("grant_type"), QStringLiteral("refresh_token")},
                   {QStringLiteral("refresh_token"), refreshToken},
                   {QStringLiteral("scope"), appConfig.scopes.join(' ')}},
                  &response, &json)) {
        fail(MicrosoftAuthFailure::RequestFailed,
             QStringLiteral("刷新微软登录状态失败，无法连接官方服务。"),
             QStringLiteral("请重新登录微软账号；本次不会自动改用离线身份。"));
        return failedResult();
    }
    if (!response.success()) {
        fail(MicrosoftAuthFailure::RequestFailed,
             QStringLiteral("刷新微软登录状态失败（HTTP %1）。").arg(response.status),
             QStringLiteral("请重新登录微软账号；本次不会自动改用离线身份。"));
        return failedResult();
    }
    const auto accessToken = json.value("access_token").toString();
    if (accessToken.isEmpty()) {
        fail(MicrosoftAuthFailure::InvalidResponse,
             QStringLiteral("微软刷新令牌没有返回访问令牌。"),
             QStringLiteral("请重新登录微软账号。"));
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
                    QStringLiteral("没有可用的本地回调实现，无法使用授权码登录。"),
                    QStringLiteral("改用设备码登录方式，或检查本机网络设置后重试。"));
    }
    QString callbackError;
    auto callback = callbacks(&callbackError);
    if (!callback) {
        callbackUnavailable = true;
        return fail(MicrosoftAuthFailure::RequestFailed,
                    QStringLiteral("无法在本地建立登录回调：%1")
                        .arg(callbackError.isEmpty() ? QStringLiteral("监听端口不可用")
                                                     : callbackError),
                    QStringLiteral("确认本机允许监听环回地址后重试，或改用设备码登录。"));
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

    reportStatus(QStringLiteral("正在等待系统浏览器完成微软登录…"));
    if (cancelIfRequested()) {
        callback->cancel();
        releaseCallback();
        return false;
    }
    if (!openBrowser || !openBrowser(authorize)) {
        callback->cancel();
        releaseCallback();
        return fail(MicrosoftAuthFailure::RequestFailed,
                    QStringLiteral("无法打开系统浏览器，微软登录没有开始。"),
                    QStringLiteral("确认系统默认浏览器可用后重试，或改用设备码登录。"));
    }

    const auto answer = callback->wait();
    releaseCallback();
    if (cancelRequested.load() || answer.cancelled)
        return fail(MicrosoftAuthFailure::Cancelled,
                    QStringLiteral("已取消微软登录，本次没有切换身份。"),
                    QStringLiteral("可以重新登录微软账号，或手动改选已保存的离线账号。"));
    if (!answer.error.isEmpty())
        return fail(MicrosoftAuthFailure::RequestFailed,
                    QStringLiteral("等待系统浏览器授权失败：%1").arg(answer.error),
                    QStringLiteral("重试登录；如果反复失败，检查本机是否允许监听环回地址。"));
    diagnostics::append(QStringLiteral("auth"), QStringLiteral("本机回调已收到授权结果"));
    if (!answer.redirect.isValid())
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    QStringLiteral("没有收到有效的登录回调。"),
                    QStringLiteral("请重新登录微软账号。"));

    const QUrlQuery redirected(answer.redirect);
    const auto error = redirected.queryItemValue(QStringLiteral("error"), QUrl::FullyDecoded);
    if (!error.isEmpty()) {
        if (error == QStringLiteral("access_denied")
            || error == QStringLiteral("consent_required")) {
            return fail(MicrosoftAuthFailure::Cancelled,
                        QStringLiteral("你在浏览器中取消了微软登录授权。"),
                        QStringLiteral("可以重新登录微软账号，或手动改选已保存的离线账号。"));
        }
        return fail(MicrosoftAuthFailure::RequestFailed,
                    QStringLiteral("微软登录返回了错误，已中止本次登录。"),
                    QStringLiteral("请重新登录微软账号。"));
    }
    if (redirected.queryItemValue(QStringLiteral("state"), QUrl::FullyDecoded) != state) {
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    QStringLiteral("登录回调的状态码不匹配，已中止本次登录。"),
                    QStringLiteral("请重新登录；如果反复出现，先关闭其他登录窗口。"));
    }
    const auto code = redirected.queryItemValue(QStringLiteral("code"), QUrl::FullyDecoded);
    if (code.isEmpty())
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    QStringLiteral("登录回调没有包含授权码。"),
                    QStringLiteral("请重新登录微软账号。"));

    reportStatus(QStringLiteral("正在用授权码换取微软访问令牌…"));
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
                            QStringLiteral("授权码换取令牌失败：HTTP %1").arg(response.status));
        // 不复述官方错误文本：其中可能含有这次登录的地址或参数；
        // 但 redirect_uri 不匹配需要给出可操作的注册指引。
        if (response.body.contains("redirect_uri")
            && response.body.contains("invalid_request")) {
            return fail(MicrosoftAuthFailure::RequestFailed,
                        QStringLiteral("微软登录的重定向 URI 与应用注册不匹配（redirect_uri）。"),
                        QStringLiteral(
                            "请在 Microsoft Entra 应用的「公共客户端/本机」平台登记 http://localhost"
                            "（无端口、无路径），启动器使用 http://localhost:<随机端口>/ 回调；"
                            "保存后等待数分钟再重试，或改用设备码登录。"));
        }
        // 不复述官方错误文本：其中可能含有这次登录的地址或参数。
        return fail(MicrosoftAuthFailure::RequestFailed,
                    QStringLiteral("微软登录请求失败（HTTP %1）。").arg(response.status),
                    QStringLiteral("请重新登录微软账号；如果反复失败，检查网络后重试。"));
    }
    const auto token = json.value("access_token").toString();
    if (token.isEmpty())
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    QStringLiteral("微软登录没有返回访问令牌。"),
                    QStringLiteral("请重新登录微软账号。"));
    *microsoftToken = token;
    pendingRefreshToken = json.value("refresh_token").toString();
    diagnostics::append(QStringLiteral("auth"), QStringLiteral("授权码换取令牌成功"));
    return true;
}

bool MicrosoftAuth::acquireByDeviceCode(QString *microsoftToken)
{
    reportStatus(QStringLiteral("正在向微软登录服务申请设备码…"));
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
                    QStringLiteral("无法申请设备码（HTTP %1）。").arg(response.status),
                    QStringLiteral("检查网络后重试；也可以改选已保存的离线账号。"));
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
                    QStringLiteral("微软登录服务返回的设备码信息不完整。"),
                    QStringLiteral("请重新登录微软账号。"));
    }
    // 显示或打开验证地址之前先确认它是微软的 HTTPS 官方入口：
    // 官方响应里的其他地址一律不展示、不打开。
    if (!msauth::isOfficialVerificationUri(verificationUri)) {
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    QStringLiteral("微软登录服务返回的验证地址不是官方入口，已中止本次登录。"),
                    QStringLiteral("请重新登录微软账号；如果反复出现，检查网络设置。"));
    }
    if (cancelIfRequested()) return false;
    if (interval < 0) interval = 0;
    if (deviceCodeHandler) deviceCodeHandler(userCode, verificationUri, expiresIn);
    diagnostics::append(QStringLiteral("auth"),
                        QStringLiteral("设备码已签发，有效期 %1 秒").arg(expiresIn));

    reportStatus(QStringLiteral("正在等待系统浏览器完成微软登录…"));
    if (cancelIfRequested()) return false;
    if (!openBrowser || !openBrowser(verificationUri))
        return fail(MicrosoftAuthFailure::RequestFailed,
                    QStringLiteral("无法打开系统浏览器，微软登录没有开始。"),
                    QStringLiteral("确认系统默认浏览器可用后重试。"));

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
                        QStringLiteral("等待微软登录授权超时。"),
                        QStringLiteral("请重新登录微软账号；也可以改选已保存的离线账号。"));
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
                            QStringLiteral("微软登录没有返回访问令牌。"),
                            QStringLiteral("请重新登录微软账号。"));
            *microsoftToken = token;
            pendingRefreshToken = tokenJson.value("refresh_token").toString();
            diagnostics::append(QStringLiteral("auth"), QStringLiteral("设备码换取令牌成功"));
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
                        QStringLiteral("你在浏览器中取消了微软登录授权。"),
                        QStringLiteral("可以重新登录微软账号，或手动改选已保存的离线账号。"));
        }
        if (error == QStringLiteral("expired_token")) {
            return fail(MicrosoftAuthFailure::RequestFailed,
                        QStringLiteral("微软登录代码已过期，本次没有完成登录。"),
                        QStringLiteral("请重新登录微软账号获取新的代码。"));
        }
        // 不复述官方错误文本：其中可能含有这次登录的地址或参数。
        return fail(MicrosoftAuthFailure::RequestFailed,
                    QStringLiteral("微软登录请求失败（HTTP %1）。").arg(tokenResponse.status),
                    QStringLiteral("请重新登录微软账号；如果反复失败，检查网络后重试。"));
    }
}

bool MicrosoftAuth::exchangeForMinecraft(const QString &microsoftToken,
                                         MicrosoftIdentity *identity)
{
    if (cancelIfRequested()) return false;
    reportStatus(QStringLiteral("正在向 Xbox Live 验证微软账号…"));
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
                    QStringLiteral("Xbox Live 登录失败（HTTP %1）。").arg(response.status),
                    QStringLiteral("重试微软登录；如果反复失败，检查网络后重试。"));
    }
    const auto xboxLiveToken = json.value("Token").toString();
    const auto userHash = xuiField(json, QStringLiteral("uhs"));
    auto xuid = xuiField(json, QStringLiteral("xid"));
    if (xboxLiveToken.isEmpty() || userHash.isEmpty())
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    QStringLiteral("Xbox Live 返回的身份信息不完整。"),
                    QStringLiteral("请重新登录微软账号。"));
    if (cancelIfRequested()) return false;

    reportStatus(QStringLiteral("正在确认 Xbox 身份…"));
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
                        QStringLiteral("无法确认游戏资格：这个微软账号还没有 Xbox 档案。"),
                        QStringLiteral("先在微软网站创建 Xbox 账户后重试；"
                                       "登录失败不会自动改用离线身份。"));
        }
        if (xerr == 2148916235) {
            return fail(MicrosoftAuthFailure::RequestFailed,
                        QStringLiteral("Xbox Live 在你所在的地区不可用。"),
                        QStringLiteral("换用其他网络或账号后重试；"
                                       "本次不会自动改用离线身份。"));
        }
        if (xerr == 2148916238) {
            return fail(MicrosoftAuthFailure::RequestFailed,
                        QStringLiteral("这个未成年账号需要先由家庭组允许 Xbox Live 登录。"),
                        QStringLiteral("请家庭组管理员允许后重试；"
                                       "本次不会自动改用离线身份。"));
        }
        return fail(MicrosoftAuthFailure::RequestFailed,
                    QStringLiteral("Xbox 身份验证失败（HTTP %1%2）")
                        .arg(response.status)
                        .arg(xerr != 0 ? QStringLiteral("，XErr %1").arg(xerr) : QString()),
                    QStringLiteral("重试微软登录；如果反复失败，检查网络后重试。"));
    }
    const auto xstsToken = json.value("Token").toString();
    if (xstsToken.isEmpty())
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    QStringLiteral("Xbox 身份验证没有返回令牌。"),
                    QStringLiteral("请重新登录微软账号。"));
    if (xuid.isEmpty()) xuid = xuiField(json, QStringLiteral("xid"));
    if (cancelIfRequested()) return false;

    reportStatus(QStringLiteral("正在登录 Minecraft 官方服务…"));
    const QJsonObject loginBody{
        {QStringLiteral("identityToken"),
         QStringLiteral("XBL3.0 x=%1;%2").arg(userHash, xstsToken)}};
    if (!postJson(msauth::minecraftLoginEndpoint(), loginBody, &response, &json)) return false;
    if (!response.success()) {
        if (response.status == 401 || response.status == 403) {
            return fail(MicrosoftAuthFailure::EntitlementUnconfirmed,
                        QStringLiteral("无法确认游戏资格：Minecraft 官方服务没有接受这次登录，"
                                       "这个账号可能没有 Minecraft Java 版。"),
                        QStringLiteral("确认使用的微软账号已购买游戏后重试；"
                                       "本次不会自动改用离线身份。"));
        }
        return fail(MicrosoftAuthFailure::RequestFailed,
                    QStringLiteral("Minecraft 登录失败（HTTP %1）。").arg(response.status),
                    QStringLiteral("重试微软登录；如果反复失败，检查网络后重试。"));
    }
    const auto minecraftToken = json.value("access_token").toString();
    if (minecraftToken.isEmpty())
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    QStringLiteral("Minecraft 登录没有返回访问令牌。"),
                    QStringLiteral("请重新登录微软账号。"));
    if (cancelIfRequested()) return false;

    reportStatus(QStringLiteral("正在确认 Minecraft 游戏资格…"));
    if (!getJson(msauth::entitlementsEndpoint(), minecraftToken, &response, &json)) return false;
    if (!response.success()) {
        if (response.status == 401) {
            return fail(MicrosoftAuthFailure::RequestFailed,
                        QStringLiteral("Minecraft 服务拒绝了登录令牌（HTTP 401）。"),
                        QStringLiteral("请重新登录微软账号。"));
        }
        return fail(MicrosoftAuthFailure::RequestFailed,
                    QStringLiteral("无法确认 Minecraft 游戏资格（HTTP %1）。")
                        .arg(response.status),
                    QStringLiteral("重试微软登录；如果反复失败，检查网络后重试。"));
    }
    if (json.value("items").toArray().isEmpty()) {
        return fail(MicrosoftAuthFailure::EntitlementUnconfirmed,
                    QStringLiteral("无法确认游戏资格：这个微软账号没有 Minecraft Java 版。"),
                    QStringLiteral("确认账号已购买游戏后重试；"
                                   "本次不会自动改用离线身份。"));
    }

    reportStatus(QStringLiteral("正在读取 Minecraft 档案…"));
    if (!getJson(msauth::profileEndpoint(), minecraftToken, &response, &json)) return false;
    if (response.status == 404) {
        return fail(MicrosoftAuthFailure::EntitlementUnconfirmed,
                    QStringLiteral("无法确认游戏资格：这个账号没有 Minecraft 档案。"),
                    QStringLiteral("确认账号已创建 Minecraft 档案后重试；"
                                   "本次不会自动改用离线身份。"));
    }
    if (!response.success())
        return fail(MicrosoftAuthFailure::RequestFailed,
                    QStringLiteral("读取 Minecraft 档案失败（HTTP %1）。").arg(response.status),
                    QStringLiteral("重试微软登录；如果反复失败，检查网络后重试。"));

    MicrosoftIdentity found;
    found.name = json.value("name").toString();
    found.uuid = json.value("id").toString();
    found.accessToken = minecraftToken;
    found.xuid = xuid;
    if (!found.isValid())
        return fail(MicrosoftAuthFailure::InvalidResponse,
                    QStringLiteral("Minecraft 档案信息不完整。"),
                    QStringLiteral("请重新登录微软账号。"));
    if (cancelIfRequested()) return false;
    *identity = found;
    return true;
}
