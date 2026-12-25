#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>

class QJsonObject;

// 微软登录与 Minecraft 官方资格验证。
//
// 流程分两段：
// 1) 由系统浏览器完成微软登录，取得微软访问令牌。优先使用授权码 + PKCE，
//    授权结果经本机环回回调送回；无法建立本地回调时改用设备码流程
//    （浏览器里输入启动器显示的代码）。
// 2) 依次向 Xbox Live、XSTS 和 Minecraft 官方服务换取游戏身份，并确认游戏资格。
//
// 身份验证信息只发送到 msauth::officialHosts() 列出的官方地址，下载镜像不参与登录。
// 网络取数、系统浏览器与本地回调都是可注入接缝（与 downloadfetch 的做法一致）：
// 自动化测试注入录制响应与虚构凭据，不联网；真实实现放在 authfetch.cpp，仅主程序链接。
//
// 未配置项目自己的接入配置（Client ID）时不会发出任何登录请求。正式接入资格下的
// 真实联测由工单 35 验收，本模块目前只有可控响应下的模拟验证。

namespace msauth {
// 官方服务地址；tenant 默认 consumers（个人微软账号）。
QUrl deviceCodeEndpoint(const QString &tenant);
QUrl tokenEndpoint(const QString &tenant);
QUrl authorizeEndpoint(const QString &tenant);
QUrl xboxLiveEndpoint();
QUrl xstsEndpoint();
QUrl minecraftLoginEndpoint();
QUrl entitlementsEndpoint();
QUrl profileEndpoint();
// 允许接收身份验证信息的官方主机。登录实现会拒绝发往其他主机的请求。
QStringList officialHosts();

// 重定向规则：登录凭据只允许在同一个官方主机内跟随 GET 重定向。
// 跨主机、降到 http 或非 GET 的请求一律不跟随，避免把凭据带到其他域。
bool redirectKeepsCredentialsSafe(const QByteArray &verb, const QUrl &from, const QUrl &to);

// 设备码流程里让玩家打开的验证地址必须是微软的 HTTPS 官方入口。
// 其他地址（包括官方响应里出现的未知主机）不会被显示或打开。
bool isOfficialVerificationUri(const QUrl &url);
}

// 项目自己的微软应用接入配置。正式登录还需要在 Minecraft 应用白名单中登记
// （见规格 Further Notes），因此本机没有接入资格时只能验证到模拟响应为止。
struct MicrosoftAppConfig {
    QString clientId;
    QString tenant = QStringLiteral("consumers");
    QStringList scopes{QStringLiteral("XboxLive.signin"), QStringLiteral("offline_access")};

    bool configured() const { return !clientId.trimmed().isEmpty(); }
    // 本机未跟踪文件 src/auth_local.h 提供项目自己的 Client ID（见
    // scripts/setup-local-client-id.sh），LAUNCHER_MS_CLIENT_ID 与 LAUNCHER_MS_TENANT
    // 可覆盖；两者都缺失时 clientId 为空，启动器说明缺少接入配置而不发请求。
    static MicrosoftAppConfig fromEnvironment();
};

// 微软登录的失败分类。每种分类都对应玩家可执行的恢复方式：重试或手动改选身份。
enum class MicrosoftAuthFailure {
    None,
    MissingRegistration,    // 缺少项目自己的接入配置
    Cancelled,             // 玩家取消或拒绝授权
    RequestFailed,         // 登录请求失败（网络、HTTP、超时）
    InvalidResponse,       // 官方响应无法识别或状态码不匹配
    EntitlementUnconfirmed // 无法确认 Minecraft 游戏资格
};

// 通过 Minecraft 官方服务确认过的在线身份。accessToken 是凭据：
// 只留在内存和启动参数中，不写入账号文件、界面提示、日志或复制内容。
struct MicrosoftIdentity {
    QString name;
    QString uuid;
    QString accessToken;
    QString xuid;
    QString refreshToken;  // 敏感凭据：只在内存与加密持久化载荷中出现，绝不写入日志或界面

    bool isValid() const
    {
        return !name.isEmpty() && !uuid.isEmpty() && !accessToken.isEmpty();
    }
};

struct MicrosoftAuthResult {
    MicrosoftAuthFailure failure = MicrosoftAuthFailure::None;
    MicrosoftIdentity identity;
    // 已脱敏、可直接显示的说明与恢复建议。
    QString reason;
    QString suggestion;

    bool ok() const { return failure == MicrosoftAuthFailure::None && identity.isValid(); }
};

// 登录方式：Auto 优先授权码（本机回调），无法监听时改用设备码。
enum class MicrosoftAuthMode { Auto, AuthorizationCode, DeviceCode };

// 一个发往官方服务的请求。测试记录它们以核对实际目的地与内容。
struct AuthRequest {
    QUrl url;
    QByteArray verb = "GET";
    QList<QPair<QByteArray, QByteArray>> headers;
    QByteArray body;
};

struct AuthResponse {
    int status = 0;  // HTTP 状态码；0 表示没有收到响应
    QByteArray body;
    QString error;   // 网络层错误说明

    bool success() const { return error.isEmpty() && status >= 200 && status < 300; }
};

// 取数接缝：返回 false 表示请求没有完成（网络错误、超时、地址无效）。
// 真实实现使用 Qt Network，自动化测试注入录制好的官方响应。
using AuthHttp = std::function<bool(const AuthRequest &request, AuthResponse *response)>;

// 系统浏览器接缝：返回 false 表示无法打开浏览器。
using AuthBrowser = std::function<bool(const QUrl &url)>;

struct AuthCallbackResult {
    QUrl redirect;      // 浏览器送回的完整回调地址
    QString error;      // 等待回调本身的失败说明
    bool cancelled = false;
    bool ok() const { return redirect.isValid() && error.isEmpty() && !cancelled; }
};

// 本地回调接缝：监听环回地址，等待系统浏览器把授权结果送回来。
class AuthCallback {
public:
    virtual ~AuthCallback() = default;
    virtual QUrl redirectUri() const = 0;
    // 阻塞等待授权结果；取消由 cancel() 触发，应尽快返回 cancelled。
    virtual AuthCallbackResult wait() = 0;
    virtual void cancel() = 0;
};

// 创建本地回调监听；无法监听时返回空并写入 error。
using AuthCallbackFactory = std::function<std::shared_ptr<AuthCallback>(QString *error)>;

// 真实实现（Qt Network / 系统浏览器），只在主程序链接。
AuthHttp authHttpFetch();
AuthBrowser authSystemBrowser();
AuthCallbackFactory authLoopbackCallback();

// 真实网络取数在等待响应期间可读取当前线程正在进行的微软登录的取消标志：置位时中止
// 在途请求，使取消/退出不必等网络超时。测试注入的取数实现可忽略；无线程内登录时为空。
const std::atomic_bool *currentAuthCancelFlag();

// 微软登录的应用接口：界面在后台线程调用 signIn()，界面测试和自动化测试直接调用它。
class MicrosoftAuth {
public:
    MicrosoftAuth();
    ~MicrosoftAuth();

    MicrosoftAuth(const MicrosoftAuth &) = delete;
    MicrosoftAuth &operator=(const MicrosoftAuth &) = delete;

    void setConfig(const MicrosoftAppConfig &config) { appConfig = config; }
    MicrosoftAppConfig config() const { return appConfig; }
    void setHttp(AuthHttp http) { transport = std::move(http); }
    void setBrowser(AuthBrowser browser) { openBrowser = std::move(browser); }
    void setCallbackFactory(AuthCallbackFactory factory) { callbacks = std::move(factory); }

    // 需要向玩家展示设备码时调用；可能在后台线程触发，调用方负责切回界面线程。
    void setDeviceCodeHandler(
        std::function<void(const QString &userCode, const QUrl &verificationUri,
                           int expiresInSeconds)> handler);
    // 阶段提示（正在等待浏览器授权、正在确认资格等）。
    void setStatusHandler(std::function<void(const QString &status)> handler);

    // 同步执行一次完整登录。失败时 identity 为空，reason 与 suggestion 可直接展示。
    MicrosoftAuthResult signIn(MicrosoftAuthMode mode = MicrosoftAuthMode::Auto);

    // 用保存的刷新令牌静默换取新的在线身份（刷新令牌可能轮换）。
    // 失败时保留原账号并要求重新登录，绝不自动改用离线身份。
    MicrosoftAuthResult refresh(const QString &refreshToken);

    // 清除上一次的取消状态。界面在启动新的后台登录前调用，
    // 这样在后台线程真正开始之前点击「取消登录」也不会被忽略。
    void resetCancellation();

    // 请求取消：等待中的浏览器回调与设备码轮询会尽快结束，结果为 Cancelled。
    void cancel();
    bool cancelled() const { return cancelRequested.load(); }

private:
    bool acquireByAuthorizationCode(QString *microsoftToken);
    bool acquireByDeviceCode(QString *microsoftToken);
    bool exchangeForMinecraft(const QString &microsoftToken, MicrosoftIdentity *identity);

    bool send(const AuthRequest &request, AuthResponse *response);
    bool postForm(const QUrl &url, const QList<QPair<QString, QString>> &fields,
                  AuthResponse *response, QJsonObject *json);
    bool postJson(const QUrl &url, const QJsonObject &body, AuthResponse *response,
                  QJsonObject *json);
    bool getJson(const QUrl &url, const QString &bearer, AuthResponse *response,
                 QJsonObject *json);

    bool waitWithCancel(qint64 milliseconds);
    // 已请求取消时写入取消结果并返回 true；各阶段开始前调用。
    bool cancelIfRequested();
    void reportStatus(const QString &status);
    bool fail(MicrosoftAuthFailure kind, const QString &reason, const QString &suggestion);
    void clearFailure();
    MicrosoftAuthResult failedResult() const;

    MicrosoftAppConfig appConfig;
    AuthHttp transport;
    AuthBrowser openBrowser;
    AuthCallbackFactory callbacks;
    std::function<void(const QString &, const QUrl &, int)> deviceCodeHandler;
    std::function<void(const QString &)> statusHandler;

    std::atomic_bool cancelRequested{false};
    std::mutex callbackMutex;
    std::shared_ptr<AuthCallback> activeCallback;

    MicrosoftAuthFailure failureKind = MicrosoftAuthFailure::None;
    QString failureReason;
    QString failureSuggestion;
    bool callbackUnavailable = false;
    QString pendingRefreshToken;
};

// 微软登录接缝：界面测试注入可控官方响应、虚构浏览器与本地回调，不联网；
// 真实启动器在 main.cpp 注入 authfetch.cpp 的实现。未配置 clientId 时不会发出请求。
// 原先随 Widgets Home 界面定义；Widgets 界面删除后迁到这里，供 AccountsController 与自动化测试共用。
struct MicrosoftAuthSetup {
    MicrosoftAppConfig config;
    AuthHttp http;
    AuthBrowser browser;
    AuthCallbackFactory callback;
    // 真实启动器启用；自动化测试默认关闭，避免读取或写入开发者的真实凭据库。
    bool enableCredentialPersistence = false;
};
