#include "auth.h"
#include "downloadsupport.h"
#include "i18n.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QEventLoop>
#include <QHostAddress>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>
#include <QUrlQuery>

namespace {
constexpr int httpTimeoutMs = 30000;
constexpr int callbackTimeoutMs = 300000;
constexpr int cancelPollMs = 100;
constexpr int maxRedirects = 3;
constexpr qint64 maxBodyBytes = 1024LL * 1024;

// 回调页正文只把语言表条目当纯文字：先按 HTML 文本转义，再套入程序固定的外壳，
// 外部语言包里的标签或脚本不会成为可执行网页内容。
QByteArray callbackPage(const QString &message)
{
    QString escaped = message.toHtmlEscaped();
    escaped.replace(QLatin1Char('\''), QLatin1String("&#39;"));
    const QByteArray text = escaped.toUtf8();
    return QByteArrayLiteral("<!DOCTYPE html>\n<html>\n<head>\n<meta charset=\"utf-8\">\n"
                             "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
                             "<title>")
        + text + QByteArrayLiteral("</title>\n</head>\n<body>\n<p>") + text
        + QByteArrayLiteral("</p>\n</body>\n</html>\n");
}

// 本机环回回调：监听 127.0.0.1 的随机端口（并尽量同时监听 ::1），
// 使用 http://localhost:<端口>/ 与 Microsoft Entra 注册的 http://localhost 回调匹配
// （localhost 规则忽略端口，但主机名与路径必须匹配）。
// 等待期间在调用线程里跑一个局部事件循环，取消由原子标志触发。
class LoopbackCallback : public AuthCallback {
public:
    explicit LoopbackCallback(QString *error)
    {
        server.listen(QHostAddress::LocalHost, 0);
        if (!server.isListening()) {
            if (error) *error = i18n::text("accounts.authfetch.error.listen_failed");
            return;
        }
        // 浏览器可能把 localhost 解析到 ::1，尽力同时监听，避免连接失败。
        server6.listen(QHostAddress::LocalHostIPv6, server.serverPort());
        redirect = QUrl(QStringLiteral("http://localhost:%1/").arg(server.serverPort()));
    }

    QUrl redirectUri() const override { return redirect; }

    AuthCallbackResult wait() override
    {
        AuthCallbackResult result;
        if (!server.isListening()) {
            result.error = i18n::text("accounts.authfetch.error.callback_not_started");
            return result;
        }
        QEventLoop loop;
        QByteArray requestBuffer;

        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        timeout.start(callbackTimeoutMs);

        QTimer cancelPoll;
        cancelPoll.setInterval(cancelPollMs);
        QObject::connect(&cancelPoll, &QTimer::timeout, &loop, [this, &result, &loop] {
            if (cancelRequested.load()) {
                result.cancelled = true;
                loop.quit();
            }
        });
        cancelPoll.start();

        auto handleSocket = [this, &requestBuffer, &result, &loop](QTcpSocket *socket) {
            QObject::connect(socket, &QTcpSocket::readyRead, &loop,
                             [this, socket, &requestBuffer, &result, &loop] {
                requestBuffer += socket->readAll();
                const auto headerEnd = requestBuffer.indexOf("\r\n");
                if (headerEnd < 0) return;
                const auto requestLine = requestBuffer.left(headerEnd);
                const auto parts = requestLine.split(' ');
                const auto target = parts.size() > 1 ? QString::fromLatin1(parts.at(1))
                                                     : QString();
                const auto question = target.indexOf('?');
                const auto path = question >= 0 ? target.left(question) : target;
                const auto accepted = path == QStringLiteral("/")
                    || path.startsWith(QStringLiteral("/callback"));
                const auto message = accepted
                    ? i18n::text("accounts.authfetch.browser.success")
                    : i18n::text("accounts.authfetch.browser.invalid_callback");
                const QByteArray body = callbackPage(message);
                const auto head = QByteArray("HTTP/1.1 ")
                    + (accepted ? "200 OK" : "404 Not Found")
                    + "\r\nContent-Type: text/html; charset=utf-8\r\n"
                      "X-Content-Type-Options: nosniff\r\n"
                      "Content-Security-Policy: default-src 'none'\r\n"
                      "Connection: close\r\n"
                      "Content-Length: "
                    + QByteArray::number(body.size()) + "\r\n\r\n";
                socket->write(head + body);
                socket->disconnectFromHost();
                if (!accepted) return;
                result.redirect = redirect;
                if (question >= 0)
                    result.redirect.setQuery(QUrlQuery(target.mid(question + 1)));
                loop.quit();
            });
        };
        auto acceptConnections = [&handleSocket](QTcpServer *listener) {
            while (auto *socket = listener->nextPendingConnection())
                handleSocket(socket);
        };
        QObject::connect(&server, &QTcpServer::newConnection, &loop,
                         [&acceptConnections, this] { acceptConnections(&server); });
        if (server6.isListening()) {
            QObject::connect(&server6, &QTcpServer::newConnection, &loop,
                             [&acceptConnections, this] { acceptConnections(&server6); });
        }

        if (!result.redirect.isValid()) loop.exec();
        if (!result.redirect.isValid() && !result.cancelled)
            result.error = i18n::text("accounts.authfetch.error.browser_timeout");
        return result;
    }

    void cancel() override { cancelRequested.store(true); }

private:
    QTcpServer server;
    QTcpServer server6;
    QUrl redirect;
    std::atomic_bool cancelRequested{false};
};
} // namespace

// 真实启动器使用的 Qt Network 取数实现：调用线程内建连接对象。
// 重定向由这里显式处理：只跟随同一个官方主机内的 GET 重定向，
// 绝不把 Authorization 头或请求体带到其他域（见 redirectKeepsCredentialsSafe）。
// 与下载/元数据取数一致，显式应用玩家选择或系统解析的代理；
// 自动化测试注入自己的 AuthHttp，不链接本文件，因此测试套件不联网也不需要 Qt Network。
AuthHttp authHttpFetch()
{
    const auto proxy = effectiveProxyConfig();
    return [proxy](const AuthRequest &request, AuthResponse *response) {
        if (!request.url.isValid()
            || (request.url.scheme() != QStringLiteral("https")
                && request.url.scheme() != QStringLiteral("http"))) {
            response->error = i18n::text("accounts.authfetch.error.invalid_url");
            return false;
        }
        // 登录已被取消/启动器正在退出时不再发出新请求。
        const std::atomic_bool *cancelFlag = currentAuthCancelFlag();
        if (cancelFlag && cancelFlag->load()) {
            response->error = i18n::text("accounts.authfetch.error.cancelled");
            return false;
        }
        QNetworkAccessManager network;
        applyLauncherProxy(proxy, &network);
        QUrl current = request.url;
        for (int hop = 0; hop <= maxRedirects; ++hop) {
            QNetworkRequest netRequest(current);
            netRequest.setHeader(QNetworkRequest::UserAgentHeader,
                                 QStringLiteral("qt-minecraft-launcher/0.1"));
            // 关闭自动跟随：跨域重定向会把凭据带出官方服务。
            netRequest.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                                   QNetworkRequest::ManualRedirectPolicy);
            for (const auto &header : request.headers)
                netRequest.setRawHeader(header.first, header.second);
            auto *reply = request.verb == "POST"
                ? network.post(netRequest, request.body)
                : network.get(netRequest);
            QEventLoop loop;
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            QTimer guard;
            guard.setSingleShot(true);
            QObject::connect(&guard, &QTimer::timeout, reply, &QNetworkReply::abort);
            guard.start(httpTimeoutMs);
            // 取消立即生效：登录取消或退出时中止在途请求，不必等 30 秒超时。
            QTimer cancelPoll;
            cancelPoll.setInterval(cancelPollMs);
            QObject::connect(&cancelPoll, &QTimer::timeout, &loop, [cancelFlag, reply] {
                if (cancelFlag && cancelFlag->load()) reply->abort();
            });
            cancelPoll.start();
            if (!reply->isFinished()) loop.exec();

            const auto bytes = reply->readAll();
            const auto failure = reply->error();
            const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto message = reply->errorString();
            const auto location = reply->rawHeader("Location");
            reply->deleteLater();
            // 有状态码时把响应交给登录流程判断（官方错误也是可解析的响应）。
            if (failure != QNetworkReply::NoError && status <= 0) {
                response->error = message;
                return false;
            }
            if (status >= 300 && status < 400 && !location.isEmpty()) {
                const QUrl next = current.resolved(QUrl::fromEncoded(location));
                // 同一官方主机内的 GET 重定向可以跟随；其他一律不跟随，
                // 由登录流程按这个 HTTP 状态说明失败，凭据不会离开原主机。
                if (!msauth::redirectKeepsCredentialsSafe(request.verb, current, next)) {
                    response->status = status;
                    response->body = bytes;
                    return true;
                }
                current = next;
                continue;
            }
            if (bytes.size() > maxBodyBytes) {
                response->error = i18n::text("accounts.authfetch.error.response_too_large");
                return false;
            }
            response->status = status;
            response->body = bytes;
            return true;
        }
        response->error = i18n::text("accounts.authfetch.error.too_many_redirects");
        return false;
    };
}

// 系统默认浏览器打开登录页。可能从后台线程调用，界面动作交给主线程排队执行。
// 这里刻意不使用 BlockingQueuedConnection：退出时主线程可能正在等待登录线程，
// 同步等待主线程会与它互相等待；排队投递后登录流程靠取消标志安全退出。
AuthBrowser authSystemBrowser()
{
    return [](const QUrl &url) {
        if (!url.isValid()
            || (url.scheme() != QStringLiteral("https") && url.scheme() != QStringLiteral("http"))) {
            return false;
        }
        auto *app = QCoreApplication::instance();
        if (!app) return false;
        if (QThread::currentThread() == app->thread()) return QDesktopServices::openUrl(url);
        QMetaObject::invokeMethod(app, [url] { QDesktopServices::openUrl(url); },
                                  Qt::QueuedConnection);
        // 已交给界面线程打开；真正的打开结果不再阻塞登录线程。
        return true;
    };
}

AuthCallbackFactory authLoopbackCallback()
{
    return [](QString *error) -> std::shared_ptr<AuthCallback> {
        auto callback = std::make_shared<LoopbackCallback>(error);
        if (!callback->redirectUri().isValid()) return {};
        return callback;
    };
}
