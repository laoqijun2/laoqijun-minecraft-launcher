#include "download.h"
#include "downloadsupport.h"
#include "i18n.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QThread>
#include <QTimer>
#include <QUrlQuery>

namespace {
constexpr qint64 kMaxBodyBytes = 1024LL * 1024 * 1024;
constexpr int kMaxRedirects = 6;
constexpr int kTransferTimeoutMs = 15000;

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
// resume.partPath 非空时响应直接流式写入 .part（普通续传从断点追加，分块模式写到
// rangeStart 偏移），避免把几百 MB 的文件整个累积在内存中。
// 重定向手动跟随，保证 Range/If-Range 在跳转后仍然生效（BMCLAPI 会先返回签名地址）。
// 连接对象是线程局部的共享 QNAM：keep-alive 与 HTTP/2 在文件、分块、重定向与后续
// 请求间复用，不再每个请求新建；BMCLAPI 签名跳转后复用到 CDN 主机的连接。
// 取消：resume.cancel 置位时中止在途 QNetworkReply 并返回「已取消」，已写入的
// .part 字节保留为断点。慢源：resume.onProgress 返回 true 时中止并返回「来源过慢」，
// 引擎据此切换到另一来源；本次已写入的字节同样保留供续传。
// 自动化测试注入自己的 DownloadFetch，不链接本文件，因此测试套件不联网。
DownloadFetch httpDownloadFetch()
{
    const auto proxy = effectiveProxyConfig();
    return [proxy](const QUrl &url, const DownloadResume &resume, DownloadResponse *response,
                   QString *error) {
        if (!response) {
            *error = i18n::text("fetch.fetch.no_response");
            return false;
        }
        if (!url.isValid() || !httpScheme(url)) {
            *error = i18n::text("fetch.fetch.invalid_url");
            return false;
        }
        if (urlCarriesCredentials(url)) {
            *error = i18n::text("fetch.fetch.credentials_rejected");
            return false;
        }
        const auto userCancelled = [&resume]() {
            return resume.cancel && resume.cancel->isCancelled();
        };
        if (userCancelled()) {
            response->cancelled = true;
            *error = i18n::text("fetch.cancelled");
            return false;
        }
        const qint64 offset = qMax<qint64>(0, resume.offset);
        const bool chunkMode = resume.rangeStart >= 0 && resume.rangeEnd > resume.rangeStart;
        const auto plan = downloadRequestFor(url, offset);
        const auto range = chunkMode
            ? QByteArray("bytes=" + QByteArray::number(resume.rangeStart) + '-'
                         + QByteArray::number(resume.rangeEnd - 1))
            : plan.range;
        // 同一线程内共享 QNAM：重定向、后续文件、分块与元数据取数复用连接池。
        QNetworkAccessManager *network = sharedNetworkManager(proxy);
        QUrl target = url;
        for (int hop = 0; hop <= kMaxRedirects; ++hop) {
            if (!httpScheme(target) || urlCarriesCredentials(target)) {
                *error = i18n::text("fetch.fetch.redirect_rejected");
                return false;
            }
            if (userCancelled()) {
                response->cancelled = true;
                *error = i18n::text("fetch.cancelled");
                return false;
            }
            QNetworkRequest request(target);
            request.setHeader(QNetworkRequest::UserAgentHeader, plan.userAgent);
            request.setTransferTimeout(kTransferTimeoutMs);
            // 手动跟随重定向：自动跟随不保证把 Range/If-Range 带到跳转后的地址。
            request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                                 QNetworkRequest::ManualRedirectPolicy);
            request.setAttribute(QNetworkRequest::Http2AllowedAttribute, true);
            if (!range.isEmpty()) request.setRawHeader("Range", range);
            if (!resume.validator.isEmpty()) request.setRawHeader("If-Range", resume.validator);
            auto *reply = network->get(request);

            // 一边接收一边落盘：连接在正文中途断开时，已写入的 .part 仍是有效断点。
            // 只有 2xx 响应正文才属于文件内容；429/5xx 的错误页绝不写入 .part，
            // 否则下一次重试会把错误正文当成断点拼进文件。
            QByteArray received;
            QFile sink;
            bool sinkOpened = false;
            bool discardBody = false;
            bool writeFailed = false;
            bool oversize = false;
            bool slowAborted = false;
            qint64 written = 0;
            qint64 sinkStart = 0;
            QElapsedTimer transferTimer;
            transferTimer.start();
            const int rateKBps = qMax(0, resume.rateLimitKBps);
            const auto bodyReceived = [&]() -> qint64 {
                return sink.isOpen() ? written : received.size();
            };
            // 通知引擎已收字节数：返回 true 表示请求方要求中止（慢源）。
            const auto notify = [&]() -> bool {
                if (!resume.onProgress) return false;
                if (resume.onProgress(bodyReceived())) {
                    slowAborted = true;
                    return true;
                }
                return false;
            };
            // 单连接限速（KB/s，0=不限）：按已收字节数与耗时把读取节奏压到目标速率，
            // 期间检查取消令牌，避免取消被限速等待拖住。
            const auto throttle = [&]() {
                if (rateKBps <= 0) return;
                const qint64 targetMs = bodyReceived() * 1000 / (qint64(rateKBps) * 1024);
                qint64 elapsed = transferTimer.elapsed();
                while (elapsed < targetMs) {
                    if (userCancelled() || slowAborted) return;
                    const qint64 step = qMin<qint64>(20, targetMs - elapsed);
                    QThread::msleep(static_cast<unsigned long>(step));
                    elapsed = transferTimer.elapsed();
                }
            };
            const auto ensureSink = [&](QNetworkReply *r) -> bool {
                if (sinkOpened || discardBody) return !discardBody;
                const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                if (status < 200 || status >= 300) {
                    discardBody = true;
                    return false;
                }
                if (chunkMode && status != 206) {
                    // 服务端无视 Range 返回了完整内容：这一块不能写入分块偏移，
                    // 丢弃响应并让下载引擎降级为单连接从头开始。
                    discardBody = true;
                    return false;
                }
                if (resume.partPath.isEmpty()) {
                    sinkOpened = true;  // 测试接缝：继续累积到 response.body
                    return true;
                }
                QDir().mkpath(QFileInfo(resume.partPath).absolutePath());
                sink.setFileName(resume.partPath);
                const bool partialResponse = status == 206;
                const qint64 start = chunkMode ? resume.rangeStart
                                               : (partialResponse ? offset : 0);
                const auto openMode = start == 0
                    ? (QIODevice::ReadWrite | QIODevice::Truncate)
                    : QIODevice::ReadWrite;
                if (!sink.open(openMode) || !sink.seek(start)) {
                    *error = i18n::text("fetch.download.error.write_failed")
                                 .arg(resume.partPath, sink.errorString());
                    writeFailed = true;
                    discardBody = true;
                    return false;
                }
                sinkStart = start;
                sinkOpened = true;
                return true;
            };
            const auto consume = [&](const QByteArray &chunk) {
                if (chunk.isEmpty()) return;
                const qint64 bodyBytes = sink.isOpen() ? written + chunk.size()
                                                       : received.size() + chunk.size();
                if (bodyBytes > kMaxBodyBytes) {
                    oversize = true;
                    discardBody = true;
                    reply->abort();
                    return;
                }
                if (sink.isOpen()) {
                    if (sink.write(chunk) != chunk.size()) {
                        *error = i18n::text("fetch.download.error.write_interrupted")
                                     .arg(resume.partPath, sink.errorString());
                        writeFailed = true;
                        reply->abort();
                        return;
                    }
                    written += chunk.size();
                } else {
                    received += chunk;
                }
                if (notify()) reply->abort();
            };
            QObject::connect(reply, &QNetworkReply::readyRead, reply, [&]() {
                if (userCancelled()) {
                    reply->abort();
                    return;
                }
                if (!ensureSink(reply)) return;
                consume(reply->readAll());
                throttle();
            });
            QEventLoop loop;
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            QTimer guard;
            guard.setSingleShot(true);
            QObject::connect(&guard, &QTimer::timeout, reply, &QNetworkReply::abort);
            // 心跳：即使没有新数据也推进慢源观测，并让引擎能在窗口结束时中止慢源。
            QTimer heartbeat;
            heartbeat.setInterval(100);
            QObject::connect(&heartbeat, &QTimer::timeout, reply, [&]() {
                if (userCancelled()) {
                    reply->abort();
                    return;
                }
                if (notify()) reply->abort();
            });
            // 取消令牌置位时中止在途 QNetworkReply，不等待服务器或超时。
            QTimer cancelWatch;
            cancelWatch.setInterval(40);
            QObject::connect(&cancelWatch, &QTimer::timeout, reply, [&]() {
                if (userCancelled()) reply->abort();
            });
            cancelWatch.start();
            heartbeat.start();
            // 客户端与运行时文件可达上百 MB，首次下载给足时间。
            guard.start(180000);
            if (!reply->isFinished()) loop.exec();
            cancelWatch.stop();
            heartbeat.stop();
            guard.stop();

            // 没有触发 readyRead 的响应（例如空 body 或仅头部）也要确保状态判定一致。
            if (!discardBody && !sinkOpened) ensureSink(reply);
            if (sink.isOpen()) {
                if (!discardBody && !oversize && !writeFailed)
                    consume(reply->readAll());
                sink.flush();
                sink.close();
            } else if (!discardBody) {
                consume(reply->readAll());
            }
            const bool cancelledNow = userCancelled();
            const bool abortedSlow = slowAborted && !cancelledNow;
            const auto failure = reply->error();
            const auto status =
                reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto message = reply->errorString();
            const auto redirect = reply->attribute(QNetworkRequest::RedirectionTargetAttribute);
            const auto replyUrl = reply->url();
            const bool badStatus = status < 200 || status >= 300 || (chunkMode && status != 206);
            if (badStatus || oversize || writeFailed) {
                // 回滚本响应已写入的字节：普通续传保留之前的有效断点，
                // 从 0 开始（或分块模式）则直接删除损坏的 .part。
                // 取消/慢源中止不在此列：已写入的字节是有效前缀，保留为断点。
                if (sinkOpened && !resume.partPath.isEmpty()) {
                    QFile rollback(resume.partPath);
                    if (rollback.open(QIODevice::ReadWrite)) {
                        if (sinkStart == 0) {
                            rollback.resize(0);
                            QFile::remove(resume.partPath);
                        } else {
                            rollback.resize(sinkStart);
                        }
                    }
                }
            }
            const bool keepBytes = sinkOpened && !resume.partPath.isEmpty()
                && !badStatus && !oversize && !writeFailed;
            const qint64 bodySize = keepBytes ? written : received.size();
            response->body = keepBytes ? QByteArray() : received;
            response->streamed = keepBytes;
            response->streamedBytes = keepBytes ? written : 0;
            response->validator = badStatus || oversize ? QByteArray()
                                                        : validatorOf(reply, target.host());
            // 206 表示服务端执行了 Range 请求；200 表示返回了完整内容，断点续传不适用。
            // 分块模式第一块从 0 开始（offset == 0），但请求同样带 Range 头，
            // 因此以「是否发送了 Range」而不是「offset > 0」判定 partial。
            response->partial = !badStatus && !range.isEmpty() && status == 206;
            response->totalSize = badStatus || oversize ? -1 : totalSizeOf(reply, status, bodySize);
            response->cancelled = cancelledNow;
            reply->deleteLater();
            if (cancelledNow) {
                *error = i18n::text("fetch.cancelled");
                return false;
            }
            if (abortedSlow) {
                *error = i18n::text("fetch.fetch.slow_aborted");
                return false;
            }
            if (status >= 300 && status < 400) {
                const auto location = redirect.toUrl();
                if (!location.isValid()) {
                    *error = i18n::text("fetch.fetch.redirect_missing_location").arg(status);
                    return false;
                }
                target = replyUrl.resolved(location);
                response->body.clear();
                response->streamed = false;
                response->streamedBytes = 0;
                continue;
            }
            if (writeFailed) return false;
            if (failure != QNetworkReply::NoError) {
                *error = status > 0 ? i18n::text("fetch.fetch.http_error_detail").arg(status).arg(message)
                                    : message;
                return false;
            }
            if (status >= 400) {
                *error = QStringLiteral("HTTP %1").arg(status);
                return false;
            }
            if (oversize || bodySize > kMaxBodyBytes) {
                *error = i18n::text("fetch.fetch.response_too_large");
                response->body.clear();
                response->streamed = false;
                response->streamedBytes = 0;
                return false;
            }
            return true;
        }
        *error = i18n::text("fetch.fetch.too_many_redirects");
        return false;
    };
}