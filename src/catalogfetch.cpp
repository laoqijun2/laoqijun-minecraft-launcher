#include "catalog.h"
#include "downloadsupport.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QThread>
#include <QTimer>

// 真实启动器使用的取数实现。自动化测试注入自己的 CatalogFetch，不链接本文件，
// 因此测试套件不需要 Qt Network，也不会访问网络。
CatalogFetch httpFetch()
{
    const auto proxy = effectiveProxyConfig();
    return [proxy](const QUrl &url, QByteArray *body, QString *error) {
        if (!url.isValid() || (url.scheme() != QStringLiteral("https")
                               && url.scheme() != QStringLiteral("http"))) {
            *error = QStringLiteral("取数地址无效");
            return false;
        }
        QString lastError;
        // 元数据批次已按项重试；这里只做一次重试，避免 3 次 × 批次重试造成请求放大。
        for (int attempt = 0; attempt < 2; ++attempt) {
            if (attempt > 0) {
                const int delay = lastError.contains(QStringLiteral("429")) ? 600 * attempt : 200;
                QThread::msleep(static_cast<unsigned long>(delay));
            }
            // 在工作线程内建立连接对象，请求结束即释放，调用线程无需事件循环。
            QNetworkAccessManager network;
            applyLauncherProxy(proxy, &network);
            QNetworkRequest request(url);
            request.setHeader(QNetworkRequest::UserAgentHeader,
                              QStringLiteral("qt-minecraft-launcher/0.1"));
            request.setTransferTimeout(15000);
            request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                                 QNetworkRequest::NoLessSafeRedirectPolicy);
            auto *reply = network.get(request);
            QEventLoop loop;
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            QTimer guard;
            guard.setSingleShot(true);
            QObject::connect(&guard, &QTimer::timeout, reply, &QNetworkReply::abort);
            // 关闭启动器时中止还在等待的取数：后台刷新不拖慢退出。
            QObject::connect(QCoreApplication::instance(),
                             &QCoreApplication::aboutToQuit, reply, &QNetworkReply::abort);
            guard.start(30000);
            if (!reply->isFinished()) loop.exec();

            const auto bytes = reply->readAll();
            const auto failure = reply->error();
            const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto message = reply->errorString();
            reply->deleteLater();
            if (failure != QNetworkReply::NoError) {
                lastError = status > 0 ? QStringLiteral("HTTP %1：%2").arg(status).arg(message)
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
