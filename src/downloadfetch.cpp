#include "download.h"

#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrlQuery>

namespace {
constexpr qint64 kMaxBodyBytes = 1024LL * 1024 * 1024;
constexpr int kMaxRedirects = 6;

// 官方发布方返回稳定可用的 Last-Modified；镜像经过签名跳转后日期会随响应变化，
// 不能用来证明内容未变，因此只在那里用标准 ETag。
bool officialDownloadHost(const QString &host)
{
    const auto lower = host.toLower();
    return lower == QStringLiteral("piston-data.mojang.com")
        || lower == QStringLiteral("piston-meta.mojang.com")
        || lower == QStringLiteral("launchermeta.mojang.com")
        || lower == QStringLiteral("launcher.mojang.com")
        || lower == QStringLiteral("resources.download.minecraft.net")
        || lower == QStringLiteral("libraries.minecraft.net");
}

// 选一个服务端真正认的 If-Range 条件。标准（强）ETag 最精确；Mojang 的 piston-data
// 返回的是不带引号的 ETag（例如 0x8DA1CDE5F406623），服务端会忽略用这种值发出的
// If-Range 请求，此时改用稳定的 Last-Modified 日期（实测能返回 206 只请求区间）。
// 两者都不可靠时返回空：引擎仍可用普通 Range 续传，最终由清单 SHA1 判定内容一致。
QByteArray validatorOf(QNetworkReply *reply, const QString &host)
{
    const auto etag = reply->rawHeader("ETag");
    if (etag.startsWith('"')) return etag;
    const auto lastModified = reply->rawHeader("Last-Modified");
    if (officialDownloadHost(host) && !lastModified.isEmpty()) return lastModified;
    return {};
}

// 完整内容的字节数：206 从 Content-Range 的 total 取得；200 用本次正文长度。
// 长度无法确定时返回 -1，下载引擎会按清单声明的大小判断完整性。
qint64 totalSizeOf(QNetworkReply *reply, int status, qint64 received)
{
    if (status == 206) {
        const auto range = reply->rawHeader("Content-Range");
        const auto slash = range.lastIndexOf('/');
        if (slash >= 0) {
            bool ok = false;
            const auto total = range.mid(slash + 1).trimmed().toLongLong(&ok);
            if (ok && total > 0) return total;
        }
        return -1;
    }
    return received;
}

bool httpScheme(const QUrl &url)
{
    return url.scheme() == QStringLiteral("https") || url.scheme() == QStringLiteral("http");
}

// 下载地址只允许指向公开文件：带用户名、密码或凭据参数时拒绝请求，
// 保证身份验证信息不会随下载请求发到下载源。
bool urlCarriesCredentials(const QUrl &url)
{
    if (!url.userInfo().isEmpty()) return true;
    const auto query = QUrlQuery(url);
    for (const auto &pair : query.queryItems()) {
        const auto key = pair.first.toLower();
        if (key == QStringLiteral("accesstoken") || key == QStringLiteral("token")
            || key == QStringLiteral("authorization") || key == QStringLiteral("session")
            || key == QStringLiteral("identitytoken"))
            return true;
    }
    return false;
}
} // namespace

DownloadRequestPlan downloadRequestFor(const QUrl &url, qint64 offset)
{
    DownloadRequestPlan plan;
    plan.url = url;
    plan.userAgent = QByteArrayLiteral("qt-minecraft-launcher/0.1");
    if (offset > 0) plan.range = "bytes=" + QByteArray::number(offset) + "-";
    return plan;
}

// 真实启动器使用的下载实现：一次 HTTP(S) GET，offset > 0 时带 Range 请求头。
// 有可用的 ETag/Last-Modified 时同时带 If-Range：内容被替换的服务端会改为返回
// 完整内容（200），引擎据此只重新取得受影响文件，不把新旧内容拼接起来。
// 重定向手动跟随，保证 Range/If-Range 在跳转后仍然生效（BMCLAPI 会先返回签名地址）。
// 连接对象在工作线程内创建，请求结束即释放，调用线程不需要事件循环。
// 自动化测试注入自己的 DownloadFetch，不链接本文件，因此测试套件不联网。
DownloadFetch httpDownloadFetch()
{
    return [](const QUrl &url, const DownloadResume &resume, DownloadResponse *response,
              QString *error) {
        if (!response) {
            *error = QStringLiteral("下载实现没有提供响应对象");
            return false;
        }
        if (!url.isValid() || !httpScheme(url)) {
            *error = QStringLiteral("下载地址无效");
            return false;
        }
        if (urlCarriesCredentials(url)) {
            *error = QStringLiteral("下载地址包含登录凭据，已拒绝发送");
            return false;
        }
        const qint64 offset = qMax<qint64>(0, resume.offset);
        const auto plan = downloadRequestFor(url, offset);
        QNetworkAccessManager network;
        QUrl target = url;
        for (int hop = 0; hop <= kMaxRedirects; ++hop) {
            if (!httpScheme(target) || urlCarriesCredentials(target)) {
                *error = QStringLiteral("下载地址跳转到不允许的地址，已拒绝发送");
                return false;
            }
            QNetworkRequest request(target);
            request.setHeader(QNetworkRequest::UserAgentHeader, plan.userAgent);
            // 手动跟随重定向：自动跟随不保证把 Range/If-Range 带到跳转后的地址。
            request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                                 QNetworkRequest::ManualRedirectPolicy);
            if (!plan.range.isEmpty()) request.setRawHeader("Range", plan.range);
            if (!resume.validator.isEmpty()) request.setRawHeader("If-Range", resume.validator);
            auto *reply = network.get(request);
            // 一边接收一边累积：连接在正文中途断开时，已收到的内容仍能作为断点保留。
            QByteArray received;
            QObject::connect(reply, &QNetworkReply::readyRead, reply, [&received, reply]() {
                received += reply->readAll();
            });
            QEventLoop loop;
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            QTimer guard;
            guard.setSingleShot(true);
            QObject::connect(&guard, &QTimer::timeout, reply, &QNetworkReply::abort);
            // 客户端与运行时文件可达上百 MB，首次下载给足时间。
            guard.start(180000);
            if (!reply->isFinished()) loop.exec();

            received += reply->readAll();
            const auto failure = reply->error();
            const auto status =
                reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto message = reply->errorString();
            const auto redirect = reply->attribute(QNetworkRequest::RedirectionTargetAttribute);
            const auto replyUrl = reply->url();
            response->body = received;
            response->validator = validatorOf(reply, target.host());
            response->partial = offset > 0 && status == 206;
            response->totalSize = totalSizeOf(reply, status, received.size());
            reply->deleteLater();
            if (status >= 300 && status < 400) {
                const auto location = redirect.toUrl();
                if (!location.isValid()) {
                    *error = QStringLiteral("HTTP %1 重定向缺少目标地址").arg(status);
                    return false;
                }
                target = replyUrl.resolved(location);
                response->body.clear();
                continue;
            }
            if (failure != QNetworkReply::NoError) {
                *error = status > 0 ? QStringLiteral("HTTP %1：%2").arg(status).arg(message)
                                    : message;
                return false;
            }
            if (status >= 400) {
                *error = QStringLiteral("HTTP %1").arg(status);
                return false;
            }
            if (received.size() > kMaxBodyBytes) {
                *error = QStringLiteral("响应过大，无法安全落盘");
                response->body.clear();
                return false;
            }
            // 206 表示服务端执行了 Range 请求；200 表示返回了完整内容，断点续传不适用。
            return true;
        }
        *error = QStringLiteral("下载地址重定向次数过多");
        return false;
    };
}
