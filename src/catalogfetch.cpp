#include "catalog.h"
#include "downloadsupport.h"
#include "i18n.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QThread>
#include <QTimer>

#include <atomic>

namespace {
// 确认退出时置位：在途与后续取数尽快中止并返回失败，不再重试。
// 与下载引擎的取消令牌独立：用于取消没有令牌的版本清单取数（loadCatalog）等调用。
std::atomic_bool g_catalogFetchCancelled{false};

bool fetchCancelled(const DownloadCancelPtr &cancel)
{
    return g_catalogFetchCancelled.load() || (cancel && cancel->isCancelled());
}

// 可取消的短暂等待：每 20 ms 检查一次取消令牌；返回 false 表示已取消。
bool waitBeforeRetry(int ms, const DownloadCancelPtr &cancel)
{
    for (int waited = 0; waited < ms; waited += 20) {
        if (cancel && cancel->isCancelled()) return false;
        QThread::msleep(static_cast<unsigned long>(qMin(20, ms - waited)));
    }
    return !(cancel && cancel->isCancelled());
}
} // namespace

// 中止在途的版本清单/描述取数：确认退出时由 main 通过 AppController 的全局取消钩子调用，
// 也用于 aboutToQuit 之外的退出流程（取消后最多一个轮询周期即 abort 当前请求）。
void cancelActiveCatalogFetch()
{
    g_catalogFetchCancelled.store(true);
}

// 真实启动器使用的取数实现。自动化测试注入自己的 CatalogFetch，不链接本文件，
// 因此测试套件不需要 Qt Network，也不会访问网络。
CatalogFetch httpFetch()
{
    const auto proxy = effectiveProxyConfig();
    return [proxy](const QUrl &url, QByteArray *body, QString *error) {
        if (!url.isValid() || (url.scheme() != QStringLiteral("https")
                               && url.scheme() != QStringLiteral("http"))) {
            *error = i18n::text("install.fetch.error.invalidUrl");
            return false;
        }
        const auto cancel = currentMetadataCancel();
        if (fetchCancelled(cancel)) {
            *error = i18n::text("install.error.cancelled");
            return false;
        }
        QString lastError;
        // 元数据批次已按项重试；这里只做一次重试，避免 3 次 × 批次重试造成请求放大。
        for (int attempt = 0; attempt < 2; ++attempt) {
            if (fetchCancelled(cancel)) {
                *error = i18n::text("install.error.cancelled");
                return false;
            }
            if (attempt > 0) {
                const int delay = lastError.contains(QStringLiteral("429")) ? 600 * attempt : 200;
                if (!waitBeforeRetry(delay, cancel) || fetchCancelled(cancel)) {
                    *error = i18n::text("install.error.cancelled");
                    return false;
                }
            }
            // 同一线程内与下载、探测共用 QNAM：keep-alive 连接与 HTTP/2 直接复用，
            // 不再为每个元数据请求新建连接对象。
            QNetworkAccessManager *network = sharedNetworkManager(proxy);
            QNetworkRequest request(url);
            request.setHeader(QNetworkRequest::UserAgentHeader,
                              QStringLiteral("qt-minecraft-launcher/0.1"));
            request.setTransferTimeout(15000);
            request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                                 QNetworkRequest::NoLessSafeRedirectPolicy);
            request.setAttribute(QNetworkRequest::Http2AllowedAttribute, true);
            auto *reply = network->get(request);
            QEventLoop loop;
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            QTimer guard;
            guard.setSingleShot(true);
            QObject::connect(&guard, &QTimer::timeout, reply, &QNetworkReply::abort);
            // 取消令牌置位时中止在途请求：退出/取消不再等元数据请求超时。
            QTimer cancelWatch;
            cancelWatch.setInterval(40);
            QObject::connect(&cancelWatch, &QTimer::timeout, reply, [reply, cancel]() {
                if (fetchCancelled(cancel)) reply->abort();
            });
            // 始终轮询：即使没有令牌，确认退出/中止取数也要及时 abort 在途请求。
            cancelWatch.start();
            // 关闭启动器时中止还在等待的取数：后台刷新不拖慢退出。
            QObject::connect(QCoreApplication::instance(),
                             &QCoreApplication::aboutToQuit, reply, &QNetworkReply::abort);
            guard.start(30000);
            if (!reply->isFinished()) loop.exec();
            cancelWatch.stop();
            guard.stop();

            const auto bytes = reply->readAll();
            const auto failure = reply->error();
            const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto message = reply->errorString();
            reply->deleteLater();
            if (fetchCancelled(cancel)) {
                *error = i18n::text("install.error.cancelled");
                return false;
            }
            if (failure != QNetworkReply::NoError) {
                lastError = status > 0 ? i18n::text("install.fetch.error.httpWithMessage").arg(status).arg(message)
                                       : message;
                if (status == 404 || status == 403) break;
                continue;
            }
            if (status >= 400) {
                lastError = QStringLiteral("HTTP %1").arg(status);
                if (status == 404 || status == 403) break;
                continue;
            }
            *body = bytes;
            return true;
        }
        *error = lastError;
        return false;
    };
}
