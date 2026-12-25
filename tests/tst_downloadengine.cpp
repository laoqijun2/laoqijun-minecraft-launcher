#include "download.h"
#include "downloadsupport.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QEventLoop>
#include <QFutureWatcher>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QScopeGuard>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QtConcurrentRun>
#include <QtTest>

// 工单 02 下载引擎新增行为的专项回归：连接复用、按慢换源与健康度、并发/分块/预算、
// 分块局部重试、取消保留断点并续传、在途进度、元数据取消、档位与限速、探测缓存 TTL。
namespace {

QByteArray contentFor(const QString &name, int extra = 64)
{
    return "content of " + name.toUtf8() + QByteArray(extra, 'x');
}

QByteArray bigContent(qint64 size)
{
    QByteArray data;
    data.reserve(static_cast<int>(size));
    for (qint64 i = 0; i < size; ++i) data.append(char('a' + (i % 26)));
    return data;
}

void writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("测试文件写入失败");
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

QString sha1Of(const QByteArray &data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex());
}

DownloadItem itemFor(const QString &name, const QByteArray &content,
                     const QString &category = "依赖库")
{
    DownloadItem item;
    item.relativePath = name;
    item.url = QUrl("https://piston-data.mojang.com/v1/objects/" + name);
    item.sha1 = sha1Of(content);
    item.size = content.size();
    item.category = category;
    item.label = name;
    return item;
}

// 可配置的假下载来源：支持慢源（用 onProgress 模拟）、首次失败、分块局部首次失败、
// 分块取消、单连接取消、并发/请求统计。每个测试用独立实例。
class FakeServer {
public:
    QHash<QString, QByteArray> files;       // 完整 URL -> 内容
    QHash<QString, QByteArray> etags;       // 完整 URL -> ETag
    QSet<QString> slowUrls;                 // 慢源：反复回调 onProgress(0) 直到被中止/超时
    QSet<QString> failOnceUrls;             // 首次请求失败一次
    QSet<QString> failedOnce;
    QHash<QString, QSet<qint64>> rangeFailOnceStarts;  // URL -> 首次失败一次的区间起点
    QHash<QString, QSet<qint64>> rangeFailedStarts;
    QSet<QString> cancelOnRangeStarts;      // "url@start"：该分块先取消令牌再失败
    QString cancelOnSingleUrl;              // 单连接首次请求返回前缀并取消
    QByteArray cancelSinglePrefix;
    bool cancelSingleFired = false;
    QVector<QString> requests;
    QVector<DownloadResume> resumes;
    int inFlight = 0;
    int maxInFlight = 0;
    int delayMs = 0;
    int slowStepMs = 8;
    int slowSteps = 40;

    QMutex mutex;

    int requestCount(const QString &url) const
    {
        QMutexLocker lock(const_cast<QMutex *>(&mutex));
        int n = 0;
        for (const auto &r : requests)
            if (r == url) ++n;
        return n;
    }
    int requestsContaining(const QString &needle) const
    {
        QMutexLocker lock(const_cast<QMutex *>(&mutex));
        int n = 0;
        for (const auto &r : requests)
            if (r.contains(needle)) ++n;
        return n;
    }

    DownloadFetch fetch()
    {
        return [this](const QUrl &url, const DownloadResume &resume, DownloadResponse *response,
                      QString *error) {
            const QString key = url.toString();
            QByteArray content;
            QByteArray etag;
            bool slow = false;
            bool failOnce = false;
            {
                QMutexLocker lock(&mutex);
                ++inFlight;
                maxInFlight = qMax(maxInFlight, inFlight);
                requests.append(key);
                resumes.append(resume);
                content = files.value(key);
                etag = etags.value(key);
                slow = slowUrls.contains(key);
                if (failOnceUrls.contains(key) && !failedOnce.contains(key)) {
                    failedOnce.insert(key);
                    failOnce = true;
                }
            }
            const auto leave = qScopeGuard([this] {
                QMutexLocker lock(&mutex);
                --inFlight;
            });
            const bool chunk = resume.rangeStart >= 0 && resume.rangeEnd > resume.rangeStart;
            if (slow) {
                // 模拟慢源：每步只回调 0 字节；onProgress 返回 true 表示请求方要求中止。
                for (int step = 0; step < slowSteps; ++step) {
                    QThread::msleep(static_cast<unsigned long>(slowStepMs));
                    if (resume.cancel && resume.cancel->isCancelled()) {
                        *error = "已取消";
                        response->cancelled = true;
                        return false;
                    }
                    if (resume.onProgress && resume.onProgress(0)) {
                        *error = "来源过慢";
                        return false;
                    }
                }
            }
            if (delayMs > 0) {
                for (int waited = 0; waited < delayMs; waited += 5) {
                    if (resume.cancel && resume.cancel->isCancelled()) {
                        *error = "已取消";
                        response->cancelled = true;
                        return false;
                    }
                    QThread::msleep(static_cast<unsigned long>(qMin(5, delayMs - waited)));
                }
            }
            if (failOnce) {
                *error = "模拟网络错误";
                return false;
            }
            if (!files.contains(key)) {
                *error = "HTTP 404：没有这个文件";
                return false;
            }
            if (chunk) {
                const qint64 start = resume.rangeStart;
                const qint64 end = resume.rangeEnd;
                bool failRange = false;
                {
                    QMutexLocker lock(&mutex);
                    auto &failed = rangeFailedStarts[key];
                    if (rangeFailOnceStarts.value(key).contains(start) && !failed.contains(start)) {
                        failed.insert(start);
                        failRange = true;
                    }
                }
                if (failRange) {
                    *error = "模拟分块中断";
                    return false;
                }
                if (cancelOnRangeStarts.contains(key + "@" + QString::number(start))) {
                    // 给其他分块一点时间完成，再置位取消令牌。
                    QThread::msleep(30);
                    if (resume.cancel) resume.cancel->cancel();
                    response->cancelled = true;
                    *error = "已取消";
                    return false;
                }
                const QByteArray slice = content.mid(static_cast<int>(start),
                                                     static_cast<int>(end - start));
                QFile file(resume.partPath);
                if (!file.open(QIODevice::ReadWrite) || !file.seek(start)
                    || file.write(slice) != slice.size()) {
                    *error = file.errorString();
                    return false;
                }
                response->streamed = true;
                response->streamedBytes = slice.size();
                response->partial = true;
                response->validator = etag;
                response->totalSize = content.size();
                return true;
            }
            // 单连接：offset 续传 / 200 全量 / If-Range 不符回退全量。
            qint64 offset = qMax<qint64>(0, resume.offset);
            if (!cancelOnSingleUrl.isEmpty() && key == cancelOnSingleUrl && !cancelSingleFired
                && offset == 0) {
                cancelSingleFired = true;
                const QByteArray prefix = content.left(cancelSinglePrefix.size());
                response->body = prefix;
                response->partial = false;
                response->validator = etag;
                response->totalSize = content.size();
                if (resume.cancel) resume.cancel->cancel();
                response->cancelled = true;
                *error = "已取消";
                return false;
            }
            if (offset > 0 && !etag.isEmpty() && resume.validator != etag) {
                response->body = content;
                response->partial = false;
            } else if (offset > 0) {
                if (offset >= content.size()) {
                    *error = "HTTP 416";
                    return false;
                }
                response->body = content.mid(static_cast<int>(offset));
                response->partial = true;
            } else {
                response->body = content;
                response->partial = false;
            }
            response->validator = etag;
            response->totalSize = content.size();
            return true;
        };
    }
};

// 支持 keep-alive 的最小回环 HTTP 服务：统计 TCP 连接数与请求数，验证连接复用；
// /hang 不回包用于验证取消能 abort 在途 QNetworkReply；/redirect 302 到 /file。
class KeepAliveHttpServer : public QObject {
    Q_OBJECT
public:
    KeepAliveHttpServer()
    {
        connect(&server, &QTcpServer::newConnection, this, [this] {
            while (auto *socket = server.nextPendingConnection()) {
                {
                    QMutexLocker lock(&mutex);
                    ++connections;
                }
                auto *buffer = new QByteArray;
                connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer] {
                    buffer->append(socket->readAll());
                    for (;;) {
                        const int end = buffer->indexOf("\r\n\r\n");
                        if (end < 0) break;
                        const QByteArray head = buffer->left(end);
                        buffer->remove(0, end + 4);
                        QByteArray path = "/";
                        const int first = head.indexOf(' ');
                        if (first >= 0) {
                            const int second = head.indexOf(' ', first + 1);
                            if (second > first) path = head.mid(first + 1, second - first - 1);
                        }
                        {
                            QMutexLocker lock(&mutex);
                            ++requests;
                            paths.append(QString::fromLatin1(path));
                        }
                        if (path.startsWith("/hang")) continue;  // 不回包：模拟挂起
                        if (path.startsWith("/redirect")) {
                            socket->write("HTTP/1.1 302 Found\r\nLocation: /file\r\n"
                                          "Content-Length: 0\r\nConnection: keep-alive\r\n\r\n");
                        } else {
                            const QByteArray payload = "payload";
                            socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                                          "ETag: \"ka\"\r\nContent-Length: "
                                          + QByteArray::number(payload.size())
                                          + "\r\nConnection: keep-alive\r\n\r\n" + payload);
                        }
                        socket->flush();
                    }
                });
                connect(socket, &QTcpSocket::disconnected, socket, [buffer] { delete buffer; });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
    }
    ~KeepAliveHttpServer() override { server.close(); }

    bool listen() { return server.listen(QHostAddress::LocalHost, 0); }
    QUrl url(const QString &path) const
    {
        return QUrl(QString("http://127.0.0.1:%1%2").arg(server.serverPort()).arg(path));
    }
    int connectionCount() const
    {
        QMutexLocker lock(const_cast<QMutex *>(&mutex));
        return connections;
    }
    int requestCount() const
    {
        QMutexLocker lock(const_cast<QMutex *>(&mutex));
        return requests;
    }

private:
    mutable QMutex mutex;
    QTcpServer server;
    int connections = 0;
    int requests = 0;
    QStringList paths;
};

QString mirrorUrl(const QUrl &official)
{
    return sourceUrl(official, DownloadSource::BmclApi).toString();
}

// 回环服务运行在测试主线程：把阻塞的下载放到工作线程，主线程跑事件循环响应连接。
template <typename Fn>
auto runWithLoop(Fn fn) -> decltype(fn())
{
    using T = decltype(fn());
    QFuture<T> future = QtConcurrent::run(fn);
    QFutureWatcher<T> watcher;
    QEventLoop loop;
    QObject::connect(&watcher, &QFutureWatcher<T>::finished, &loop, &QEventLoop::quit);
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(20000);
    watcher.setFuture(future);
    loop.exec();
    future.waitForFinished();
    return future.result();
}

} // namespace

class TestDownloadEngine : public QObject {
    Q_OBJECT

private slots:
    void init() { resetDownloadSourceHealth(); }

    void profileDefaultsAndTuningStore()
    {
        DownloadOptions defaults;
        QCOMPARE(defaults.concurrency, kBalancedFileConcurrency);
        QCOMPARE(defaults.concurrency, 10);
        QCOMPARE(defaults.chunkCount, kBalancedChunkConcurrency);
        QCOMPARE(defaults.chunkCount, 4);
        QCOMPARE(defaults.chunkThresholdBytes, 4LL * 1024 * 1024);
        QCOMPARE(defaults.profile, DownloadProfile::Balanced);
        QCOMPARE(defaults.rateLimitKBps, 0);

        DownloadOptions low;
        applyDownloadProfile(DownloadProfile::LowFootprint, &low);
        QCOMPARE(low.concurrency, 4);
        QCOMPARE(low.chunkCount, 2);
        DownloadOptions fast;
        applyDownloadProfile(DownloadProfile::Fast, &fast);
        QCOMPARE(fast.concurrency, 16);
        QCOMPARE(fast.chunkCount, 8);
        // 显式设置的并发/分块值优先于档位默认值。
        DownloadOptions explicitLow;
        explicitLow.concurrency = 2;
        explicitLow.chunkCount = 3;
        applyDownloadProfile(DownloadProfile::LowFootprint, &explicitLow);
        QCOMPARE(explicitLow.concurrency, 2);
        QCOMPARE(explicitLow.chunkCount, 3);

        QCOMPARE(downloadProfileKey(DownloadProfile::Balanced), QString("balanced"));
        QCOMPARE(downloadProfileKey(DownloadProfile::LowFootprint), QString("low-footprint"));
        QCOMPARE(downloadProfileKey(DownloadProfile::Fast), QString("fast"));
        QCOMPARE(downloadProfileName(DownloadProfile::LowFootprint), QString("低占用"));
        DownloadProfile parsed = DownloadProfile::Fast;
        QVERIFY(parseDownloadProfile("low-footprint", &parsed));
        QCOMPARE(parsed, DownloadProfile::LowFootprint);
        QVERIFY(!parseDownloadProfile("unknown", &parsed));

        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString file = temp.filePath("download.json");
        DownloadTuningStore store(file);
        QCOMPARE(store.tuning().profile, DownloadProfile::Balanced);
        QCOMPARE(store.tuning().rateLimitKBps, 0);
        DownloadTuning wanted{DownloadProfile::Fast, 512};
        QVERIFY(store.save(wanted));
        DownloadTuningStore reloaded(file);
        QCOMPARE(reloaded.tuning().profile, DownloadProfile::Fast);
        QCOMPARE(reloaded.tuning().rateLimitKBps, 512);
        writeFile(file, "not json");
        DownloadTuningStore damaged(file);
        QCOMPARE(damaged.tuning().profile, DownloadProfile::Balanced);
        QCOMPARE(damaged.tuning().rateLimitKBps, 0);
    }

    void profileControlsActualConcurrency()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QVector<DownloadItem> items;
        FakeServer server;
        for (int i = 0; i < 8; ++i) {
            const QString name = QString("f%1.bin").arg(i);
            const auto content = contentFor(name);
            const auto item = itemFor(name, content);
            server.files.insert(item.url.toString(), content);
            items.append(item);
        }
        server.delayMs = 15;
        DownloadOptions options;
        options.profile = DownloadProfile::LowFootprint;
        options.chunked = false;
        const auto low = downloadFiles(items, temp.path(), server.fetch(),
                                       DownloadSource::Official, {}, options);
        QVERIFY2(low.ok(), qPrintable(low.failures.join('\n')));
        QVERIFY2(server.maxInFlight <= 4, qPrintable(QString("low maxInFlight=%1").arg(server.maxInFlight)));
        QVERIFY(server.maxInFlight >= 2);

        resetDownloadSourceHealth();
        server.maxInFlight = 0;
        server.requests.clear();
        DownloadOptions fastOptions;
        fastOptions.profile = DownloadProfile::Fast;
        fastOptions.chunked = false;
        QTemporaryDir temp2;
        QVERIFY(temp2.isValid());
        const auto fast = downloadFiles(items, temp2.path(), server.fetch(),
                                        DownloadSource::Official, {}, fastOptions);
        QVERIFY2(fast.ok(), qPrintable(fast.failures.join('\n')));
        QVERIFY2(server.maxInFlight > 4, qPrintable(QString("fast maxInFlight=%1").arg(server.maxInFlight)));
        QVERIFY(server.maxInFlight <= 16);
    }

    void globalConnectionBudgetCapsInFlight()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QVector<DownloadItem> items;
        FakeServer server;
        for (int i = 0; i < 40; ++i) {
            const QString name = QString("g%1.bin").arg(i);
            const auto content = contentFor(name);
            const auto item = itemFor(name, content);
            server.files.insert(item.url.toString(), content);
            items.append(item);
        }
        server.delayMs = 25;
        DownloadOptions options;
        options.concurrency = 48;  // 显式提高文件并发，验证全局在途连接预算生效
        options.chunked = false;
        options.retryDelayMs = 0;
        const auto result = downloadFiles(items, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, options);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QVERIFY2(server.maxInFlight <= kDownloadConnectionBudget,
                 qPrintable(QString("maxInFlight=%1").arg(server.maxInFlight)));
        QVERIFY2(server.maxInFlight >= 16,
                 qPrintable(QString("maxInFlight=%1").arg(server.maxInFlight)));
    }

    void inFlightProgressAndRateLimitReachFetch()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QByteArray content = contentFor("progress.bin", 400);
        const auto item = itemFor("progress.bin", content);
        QVector<DownloadProgress> snapshots;
        int rateSeen = -1;
        int progressCalls = 0;
        DownloadFetch fetch = [&](const QUrl &, const DownloadResume &resume,
                                  DownloadResponse *response, QString *error) {
            Q_UNUSED(error);
            rateSeen = resume.rateLimitKBps;
            const int chunks = 4;
            const int step = content.size() / chunks;
            for (int i = 0; i < chunks; ++i) {
                QThread::msleep(30);
                ++progressCalls;
                if (resume.onProgress && resume.onProgress(qMin(content.size(), (i + 1) * step))) {
                    *error = "已取消";
                    return false;
                }
            }
            response->body = content;
            response->partial = resume.offset > 0;
            response->totalSize = content.size();
            return true;
        };
        DownloadOptions options;
        options.concurrency = 1;
        options.chunked = false;
        options.rateLimitKBps = 128;
        options.slowSourceSwitch = false;
        options.retryDelayMs = 0;
        const auto result = downloadFiles({item}, temp.path(), fetch, DownloadSource::Official,
                                          [&](const DownloadProgress &snapshot) {
                                              snapshots.append(snapshot);
                                          },
                                          options);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(rateSeen, 128);
        QCOMPARE(progressCalls, 4);
        QVERIFY(snapshots.size() >= 3);
        // 约 100 ms 节流：120 ms 下载 + 收尾最多几次快照，不会每个数据块都上报。
        QVERIFY2(snapshots.size() <= 8, qPrintable(QString("snapshots=%1").arg(snapshots.size())));
        bool sawInFlight = false;
        for (const auto &snapshot : snapshots) {
            if (snapshot.finished) continue;
            if (snapshot.inFlightBytes > 0) {
                sawInFlight = true;
                QCOMPARE(snapshot.currentFile, QString("progress.bin"));
                // 未完成时完成字节不包含该文件，避免在途与完成重复计数。
                QCOMPARE(snapshot.completedBytes, 0LL);
            }
        }
        QVERIFY2(sawInFlight, "流式下载期间应推进在途字节");
        const auto final = snapshots.last();
        QVERIFY(final.finished);
        QCOMPARE(final.inFlightBytes, 0LL);
        QCOMPARE(final.completedBytes, content.size());
        QCOMPARE(final.completed, 1);
        QVERIFY(!final.cancelled);
        QCOMPARE(readFile(temp.filePath(item.relativePath)), content);
    }

    void slowSourceSwitchesAndHealthPrefersHealthySource()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        QVector<DownloadItem> items;
        for (int i = 0; i < 2; ++i) {
            const QString name = QString("slow%1.bin").arg(i);
            const auto content = contentFor(name);
            const auto item = itemFor(name, content);
            server.files.insert(item.url.toString(), content);
            server.files.insert(mirrorUrl(item.url), content);
            server.etags.insert(item.url.toString(), "etag");
            server.etags.insert(mirrorUrl(item.url), "etag");
            items.append(item);
        }
        // 官方源（piston-data）慢，BMCLAPI 镜像快。
        for (const auto &item : items) server.slowUrls.insert(item.url.toString());
        DownloadOptions options;
        options.concurrency = 1;
        options.chunked = false;
        options.retries = 1;
        options.retryDelayMs = 0;
        options.sourceSwitchDelayMs = 0;
        // 观测窗口 50 ms、阈值 64 字节/秒：小测试文件也会被判定为慢源。
        options.slowSourceWindowMs = 50;
        options.slowSourceMinBytesPerSec = 64;
        const auto result = downloadFiles(items, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, options);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(result.downloaded, 2);
        QCOMPARE(result.switched, 2);
        QCOMPARE(result.downloadedBmclapi, 2);
        QCOMPARE(result.downloadedOfficial, 0);
        for (const auto &file : result.files) QCOMPARE(file.source, DownloadSource::BmclApi);
        // 第一个文件慢源只请求一次就换源；第二个文件直接优先健康源（BMCLAPI），不再试慢源。
        QCOMPARE(server.requestsContaining("piston-data.mojang.com"), 1);
        QCOMPARE(server.requestsContaining("bmclapi2.bangbang93.com"), 2);
        for (const auto &item : items)
            QCOMPARE(readFile(temp.filePath(item.relativePath)), server.files.value(item.url.toString()));
    }

    void lockedSourceAndUnverifiedItemNeverSwitchOnSlow()
    {
        // 锁定来源：慢也不换源。
        {
            QTemporaryDir temp;
            QVERIFY(temp.isValid());
            FakeServer server;
            const auto content = contentFor("locked.bin");
            const auto item = itemFor("locked.bin", content);
            server.files.insert(item.url.toString(), content);
            server.files.insert(mirrorUrl(item.url), content);
            server.slowUrls.insert(item.url.toString());
            server.slowStepMs = 5;
            server.slowSteps = 12;  // 慢回调结束后仍会返回完整内容（锁定不中止）
            DownloadOptions options;
            options.allowSourceSwitch = false;
            options.chunked = false;
            options.sourceSwitchDelayMs = 0;
            options.slowSourceWindowMs = 40;
            options.slowSourceMinBytesPerSec = 64;
            const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                              DownloadSource::Official, {}, options);
            QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
            QCOMPARE(result.files.first().source, DownloadSource::Official);
            QCOMPARE(server.requestsContaining("bmclapi2.bangbang93.com"), 0);
            QCOMPARE(server.requestsContaining("piston-data.mojang.com"), 1);
        }
        // 无校验值：不向另一来源请求（沿用无校验值不换源规则）。
        {
            QTemporaryDir temp;
            QVERIFY(temp.isValid());
            FakeServer server;
            const auto content = contentFor("noverify.bin");
            auto item = itemFor("noverify.bin", content);
            item.sha1.clear();
            item.md5.clear();
            server.files.insert(item.url.toString(), content);
            server.files.insert(mirrorUrl(item.url), content);
            server.slowUrls.insert(item.url.toString());
            server.slowStepMs = 5;
            server.slowSteps = 12;
            DownloadOptions options;
            options.chunked = false;
            options.sourceSwitchDelayMs = 0;
            options.slowSourceWindowMs = 40;
            options.slowSourceMinBytesPerSec = 64;
            const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                              DownloadSource::Official, {}, options);
            QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
            QCOMPARE(result.files.first().source, DownloadSource::Official);
            QCOMPARE(server.requestsContaining("bmclapi2.bangbang93.com"), 0);
        }
    }

    void chunkFailureRetriesOnlyFailedRange()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto content = bigContent(9LL * 1024 * 1024 + 137);
        const auto item = itemFor("big.bin", content);
        FakeServer server;
        server.files.insert(item.url.toString(), content);
        server.etags.insert(item.url.toString(), "etag-big");
        server.etags.insert(mirrorUrl(item.url), "etag-big");
        server.files.insert(mirrorUrl(item.url), content);
        // 除首个区间外，每个区间的首次请求失败一次：只重试失败区间，已完成区间不清空。
        QSet<qint64> failStarts;
        for (qint64 start : {qint64(0)}) Q_UNUSED(start);
        for (int i = 0; i < 3; ++i) {
            // 具体切分由 pendingByteRanges 决定；这里把非 0 起点都设为首次失败。
        }
        // 第一次请求时才知道切分：按 range 起点 > 0 全部首次失败一次。
        server.rangeFailOnceStarts.insert(item.url.toString(), {});
        // 用一个特殊标记：把 0 以外的起点都填进去（遍历常见切分起点）。
        {
            const qint64 total = content.size();
            const qint64 approx = total / 3;
            for (qint64 start = 1; start < total; start += 1) {
                if (start == approx || start == approx + 1 || start == 2 * approx
                    || start == 2 * approx + 1 || start == 2 * approx + 2) {
                    failStarts.insert(start);
                }
            }
        }
        server.rangeFailOnceStarts.insert(item.url.toString(), failStarts);
        DownloadOptions options;
        options.chunked = true;
        options.chunkThresholdBytes = 4LL * 1024 * 1024;
        options.chunkCount = 3;
        options.retries = 2;
        options.retryDelayMs = 0;
        options.sourceSwitchDelayMs = 0;
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, options);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(result.downloaded, 1);
        QCOMPARE(result.downloadedOfficial, 1);
        QCOMPARE(result.downloadedBmclapi, 0);
        QCOMPARE(readFile(temp.filePath(item.relativePath)), content);
        // 只重试失败区间：请求数 = 3 个区间 + 失败重试次数，不触发整文件重下。
        QVERIFY2(server.requests.size() > 3, qPrintable(QString("requests=%1").arg(server.requests.size())));
        QVERIFY2(server.requests.size() <= 7, qPrintable(QString("requests=%1").arg(server.requests.size())));
        for (const auto &resume : server.resumes)
            QVERIFY2(resume.rangeEnd > resume.rangeStart, "不应降级为整文件单连接重下");
        QVERIFY(!QFileInfo::exists(temp.filePath(item.relativePath + ".part.meta")));
    }

    void slowChunkSourceSwitchesToHealthySource()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto content = bigContent(9LL * 1024 * 1024 + 41);
        const auto item = itemFor("bigslow.bin", content);
        FakeServer server;
        server.files.insert(item.url.toString(), content);
        server.files.insert(mirrorUrl(item.url), content);
        server.etags.insert(item.url.toString(), "etag-big");
        server.etags.insert(mirrorUrl(item.url), "etag-big");
        server.slowUrls.insert(item.url.toString());  // 官方源分块慢，镜像快
        server.slowStepMs = 6;
        server.slowSteps = 30;
        DownloadOptions options;
        options.chunked = true;
        options.chunkThresholdBytes = 4LL * 1024 * 1024;
        options.chunkCount = 3;
        options.retries = 1;
        options.retryDelayMs = 0;
        options.sourceSwitchDelayMs = 0;
        options.slowSourceWindowMs = 40;
        options.slowSourceMinBytesPerSec = 64LL * 1024;
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, options);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(result.downloaded, 1);
        QCOMPARE(result.files.first().source, DownloadSource::BmclApi);
        QVERIFY(result.files.first().switched);
        QCOMPARE(result.downloadedBmclapi, 1);
        QCOMPARE(readFile(temp.filePath(item.relativePath)), content);
        // 慢源只收到分块请求，最终全部区间由 BMCLAPI 完成，没有降级为单连接重下。
        QCOMPARE(server.requestsContaining("bmclapi2.bangbang93.com"), 3);
        for (const auto &resume : server.resumes)
            QVERIFY2(resume.rangeEnd > resume.rangeStart, "慢源换源后仍应走分块");
        QVERIFY(!QFileInfo::exists(temp.filePath(item.relativePath + ".part.meta")));
    }

    void cancellationKeepsPartAndResumes()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto contentA = contentFor("a.bin");
        const auto contentB = contentFor("b.bin", 500);
        const auto itemA = itemFor("a.bin", contentA);
        const auto itemB = itemFor("b.bin", contentB);
        server.files.insert(itemA.url.toString(), contentA);
        server.files.insert(itemB.url.toString(), contentB);
        server.etags.insert(itemA.url.toString(), "etag-a");
        server.etags.insert(itemB.url.toString(), "etag-b");
        server.cancelOnSingleUrl = itemB.url.toString();
        server.cancelSinglePrefix = contentB.left(300);
        DownloadCancelPtr token = std::make_shared<DownloadCancel>();
        QVector<DownloadProgress> snapshots;
        DownloadOptions options;
        options.concurrency = 1;
        options.chunked = false;
        options.retries = 0;
        options.retryDelayMs = 0;
        options.sourceSwitchDelayMs = 0;
        options.cancel = token;
        const auto first = downloadFiles({itemA, itemB}, temp.path(), server.fetch(),
                                         DownloadSource::Official,
                                         [&](const DownloadProgress &snapshot) {
                                             snapshots.append(snapshot);
                                         },
                                         options);
        QVERIFY(first.cancelled);
        QVERIFY(!first.ok());
        QCOMPARE(first.error, QString("已取消"));
        QCOMPARE(first.failed, 0);
        QCOMPARE(first.cancelledCount, 1);
        QVERIFY(first.failures.isEmpty());
        // 已完成文件保留；被取消文件的 .part 断点保留；无残余在途请求。
        QCOMPARE(readFile(temp.filePath("a.bin")), contentA);
        QVERIFY(QFileInfo::exists(temp.filePath("b.bin.part")));
        QCOMPARE(QFileInfo(temp.filePath("b.bin.part")).size(), 300LL);
        QCOMPARE(server.inFlight, 0);
        QVERIFY(snapshots.last().finished);
        QVERIFY(snapshots.last().cancelled);
        QCOMPARE(snapshots.last().inFlightBytes, 0LL);

        // 再次安装（新令牌）从断点续传，已完成文件直接复用。
        resetDownloadSourceHealth();
        server.resumes.clear();
        server.requests.clear();
        DownloadCancelPtr token2 = std::make_shared<DownloadCancel>();
        options.cancel = token2;
        const auto second = downloadFiles({itemA, itemB}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, options);
        QVERIFY2(second.ok(), qPrintable(second.failures.join('\n')));
        QVERIFY(!second.cancelled);
        QCOMPARE(second.reused, 1);
        QCOMPARE(second.downloaded, 1);
        QCOMPARE(readFile(temp.filePath("b.bin")), contentB);
        QCOMPARE(server.requests.size(), 1);
        QCOMPARE(server.resumes.first().offset, 300LL);
        QVERIFY(!QFileInfo::exists(temp.filePath("b.bin.part")));
        QCOMPARE(server.inFlight, 0);
    }

    void chunkCancellationKeepsCompletedRangesAndResumes()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto content = bigContent(9LL * 1024 * 1024 + 17);
        const auto item = itemFor("bigcancel.bin", content);
        FakeServer server;
        server.files.insert(item.url.toString(), content);
        server.etags.insert(item.url.toString(), "etag-big");
        server.files.insert(mirrorUrl(item.url), content);
        server.etags.insert(mirrorUrl(item.url), "etag-big");
        server.slowStepMs = 1;
        // 除起始区间外，首个进入的区间触发取消；起始区间先落盘。
        const qint64 total = content.size();
        // 让非 0 起点触发取消（无论切分点在哪，挑一个中间起点集合）。
        for (qint64 start = 1; start < total; start += 1) {
            if (start == total / 3 || start == total / 3 + 1 || start == total / 2)
                server.cancelOnRangeStarts.insert(item.url.toString() + "@"
                                                  + QString::number(start));
        }
        // 为了让取消一定发生在某个分块完成之后，把取消触发改按“非 0 区间”判断：
        // 这里直接扫描常见切分（pendingByteRanges 会把 3 个区间对齐到 256KB 边界）。
        for (qint64 start = 256 * 1024; start < total; start += 256 * 1024)
            server.cancelOnRangeStarts.insert(item.url.toString() + "@" + QString::number(start));
        DownloadCancelPtr token = std::make_shared<DownloadCancel>();
        DownloadOptions options;
        options.chunked = true;
        options.chunkThresholdBytes = 4LL * 1024 * 1024;
        options.chunkCount = 3;
        options.retries = 2;
        options.retryDelayMs = 0;
        options.sourceSwitchDelayMs = 0;
        options.slowSourceSwitch = false;
        options.cancel = token;
        const auto first = downloadFiles({item}, temp.path(), server.fetch(),
                                         DownloadSource::Official, {}, options);
        QVERIFY(first.cancelled);
        QCOMPARE(first.failed, 0);
        QVERIFY(first.failures.isEmpty());
        QVERIFY2(QFileInfo::exists(temp.filePath(item.relativePath + ".part.meta")),
                 "取消应保留 .part.meta 已完成区间");
        QVERIFY2(server.inFlight == 0, "取消返回时不应有残余在途请求");
        ChunkMeta meta;
        QVERIFY(readChunkMeta(temp.filePath(item.relativePath), &meta));
        QVERIFY2(!meta.completed.isEmpty(), "已完成区间必须保留");
        const qint64 completedBefore = [&] {
            qint64 bytes = 0;
            for (const auto &range : meta.completed) bytes += range.end - range.start;
            return bytes;
        }();
        QVERIFY(completedBefore > 0 && completedBefore < content.size());

        // 第二次运行：只请求尚未完成的区间，已完成区间不重复下载。
        resetDownloadSourceHealth();
        server.cancelOnRangeStarts.clear();
        server.resumes.clear();
        server.requests.clear();
        DownloadCancelPtr token2 = std::make_shared<DownloadCancel>();
        options.cancel = token2;
        const auto second = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, options);
        QVERIFY2(second.ok(), qPrintable(second.failures.join('\n')));
        QCOMPARE(second.downloaded, 1);
        QCOMPARE(readFile(temp.filePath(item.relativePath)), content);
        qint64 resumedBytes = 0;
        for (const auto &resume : server.resumes)
            resumedBytes += resume.rangeEnd - resume.rangeStart;
        QCOMPARE(resumedBytes, content.size() - completedBefore);
        QVERIFY(!QFileInfo::exists(temp.filePath(item.relativePath + ".part.meta")));
    }

    void precancelledDownloadDoesNothing()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto content = contentFor("never.bin");
        const auto item = itemFor("never.bin", content);
        server.files.insert(item.url.toString(), content);
        DownloadCancelPtr token = std::make_shared<DownloadCancel>();
        token->cancel();
        QVector<DownloadProgress> snapshots;
        DownloadOptions options;
        options.chunked = false;
        options.cancel = token;
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official,
                                          [&](const DownloadProgress &snapshot) {
                                              snapshots.append(snapshot);
                                          },
                                          options);
        QVERIFY(result.cancelled);
        QVERIFY(!result.ok());
        QCOMPARE(result.failed, 0);
        QCOMPARE(server.requests.size(), 0);
        QVERIFY(!QFileInfo::exists(temp.filePath("never.bin")));
        QVERIFY(snapshots.last().cancelled);
        QVERIFY(snapshots.last().finished);
    }

    void metadataBatchCancelStopsPromptlyWithoutReportingMissing()
    {
        QVector<MetadataPrefetchItem> items;
        for (int i = 0; i < 4; ++i) {
            MetadataPrefetchItem item;
            item.official = QUrl(QString("https://example.invalid/meta/%1.json").arg(i));
            item.category = "版本描述";
            items.append(item);
        }
        DownloadCancelPtr token = std::make_shared<DownloadCancel>();
        std::atomic<int> fetchCalls{0};
        std::atomic<int> inFlight{0};
        std::atomic<int> maxInFlight{0};
        const DownloadJsonFetch fetch = [&](const QUrl &, QByteArray *body, QString *error) {
            ++fetchCalls;
            const int now = ++inFlight;
            int expected = maxInFlight.load();
            while (now > expected && !maxInFlight.compare_exchange_weak(expected, now)) {}
            const auto leave = qScopeGuard([&] { --inFlight; });
            const auto cancel = currentMetadataCancel();
            for (int waited = 0; waited < 500; waited += 10) {
                if (cancel && cancel->isCancelled()) {
                    *error = "已取消";
                    return false;
                }
                QThread::msleep(10);
            }
            *body = "{}";
            return true;
        };
        MetadataPrefetchOptions options;
        options.concurrency = 2;
        options.retries = 2;
        options.retryDelayMs = 0;
        options.rateLimitDelayMs = 0;
        options.cancel = token;
        QElapsedTimer timer;
        timer.start();
        QFuture<MetadataPrefetchResult> future = QtConcurrent::run([&] {
            return downloadMetadataBatch(items, DownloadSourcePolicy::automatic(), fetch, options);
        });
        QThread::msleep(60);
        token->cancel();
        future.waitForFinished();
        const auto result = future.result();
        QVERIFY2(timer.elapsed() < 2000, qPrintable(QString("cancel took %1 ms").arg(timer.elapsed())));
        QCOMPARE(result.items.size(), 4);
        for (const auto &meta : result.items) {
            QVERIFY(!meta.ok);
            QCOMPARE(meta.error, QString("已取消"));
            QVERIFY2(!meta.gated, "取消不应被当成锁定缺项");
            QVERIFY(meta.recovery.isEmpty());
        }
        QVERIFY(fetchCalls.load() >= 1 && fetchCalls.load() <= 4);
        QVERIFY(inFlight.load() == 0);
        QVERIFY(maxInFlight.load() <= 2);
    }

    void metadataCancelBeforeStartSkipsFetch()
    {
        int calls = 0;
        const DownloadJsonFetch fetch = [&](const QUrl &, QByteArray *, QString *error) {
            ++calls;
            *error = "不应被调用";
            return false;
        };
        DownloadCancelPtr token = std::make_shared<DownloadCancel>();
        token->cancel();
        const auto single = downloadMetadata(QUrl("https://example.invalid/x.json"), "版本描述",
                                             DownloadSourcePolicy::locked(DownloadSource::Official),
                                             fetch, 1024, false, token);
        QVERIFY(!single.ok);
        QCOMPARE(single.error, QString("已取消"));
        QVERIFY(!single.gated);
        MetadataPrefetchOptions options;
        options.cancel = token;
        MetadataPrefetchItem item;
        item.official = QUrl("https://example.invalid/x.json");
        item.category = "资源索引";
        const auto batch = downloadMetadataBatch({item}, DownloadSourcePolicy::automatic(), fetch,
                                                 options);
        QCOMPARE(batch.items.size(), 1);
        QVERIFY(!batch.items.first().ok);
        QCOMPARE(batch.items.first().error, QString("已取消"));
        QVERIFY(!batch.items.first().gated);
        QCOMPARE(calls, 0);
    }

    void failedProbeCacheUsesShortTtl()
    {
        QTemporaryDir userHome;
        QVERIFY(userHome.isValid());
        const QString oldHome = qEnvironmentVariable("HOME");
        const QString oldXdg = qEnvironmentVariable("XDG_DATA_HOME");
        qputenv("HOME", userHome.path().toUtf8());
        qputenv("XDG_DATA_HOME", (userHome.path() + "/share").toUtf8());
        const auto restore = qScopeGuard([&] {
            if (!oldHome.isEmpty()) qputenv("HOME", oldHome.toUtf8()); else qunsetenv("HOME");
            if (!oldXdg.isEmpty()) qputenv("XDG_DATA_HOME", oldXdg.toUtf8()); else qunsetenv("XDG_DATA_HOME");
        });
        QFile::remove(mirrorProbeCachePath());
        QVector<MirrorProbeResult> failed;
        failed.append({DownloadSource::Official, -1, false});
        failed.append({DownloadSource::BmclApi, -1, false});
        QVERIFY(saveMirrorProbeCache(failed));
        // 刚写入的全失败缓存仍在短期 TTL 内。
        QCOMPARE(loadMirrorProbeCache().size(), 2);
        auto ageCache = [&](qint64 ageMs) {
            QJsonObject object = QJsonDocument::fromJson(readFile(mirrorProbeCachePath())).object();
            object.insert("timestamp", QDateTime::currentMSecsSinceEpoch() - ageMs);
            writeFile(mirrorProbeCachePath(), QJsonDocument(object).toJson(QJsonDocument::Compact));
        };
        ageCache(45 * 1000LL);
        QCOMPARE(loadMirrorProbeCache().size(), 2);
        // 超过 60 秒后全失败缓存失效，允许重探；成功缓存仍保留 30 分钟 TTL。
        ageCache(61 * 1000LL);
        QVERIFY(loadMirrorProbeCache().isEmpty());
        QVector<MirrorProbeResult> ok;
        ok.append({DownloadSource::Official, 100, true});
        QVERIFY(saveMirrorProbeCache(ok));
        ageCache(10 * 60 * 1000LL);
        QCOMPARE(loadMirrorProbeCache().size(), 1);
        ageCache(31 * 60 * 1000LL);
        QVERIFY(loadMirrorProbeCache().isEmpty());
    }

    void httpDownloadReusesKeepAliveConnections()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString oldXdg = qEnvironmentVariable("XDG_CONFIG_HOME");
        const QString oldData = qEnvironmentVariable("XDG_DATA_HOME");
        qputenv("XDG_CONFIG_HOME", temp.filePath("config").toUtf8());
        qputenv("XDG_DATA_HOME", temp.filePath("data").toUtf8());
        const auto restore = qScopeGuard([&] {
            if (!oldXdg.isEmpty()) qputenv("XDG_CONFIG_HOME", oldXdg.toUtf8()); else qunsetenv("XDG_CONFIG_HOME");
            if (!oldData.isEmpty()) qputenv("XDG_DATA_HOME", oldData.toUtf8()); else qunsetenv("XDG_DATA_HOME");
        });
        KeepAliveHttpServer server;
        QVERIFY(server.listen());
        const QByteArray payload("payload");
        DownloadItem item = itemFor("keepalive.bin", payload, "依赖库");
        item.url = server.url("/file");
        DownloadOptions options;
        options.concurrency = 1;
        options.chunked = false;
        options.retries = 0;
        options.sourceSwitchDelayMs = 0;
        options.slowSourceSwitch = false;
        struct Outcome {
            bool bothOk = false;
            int requestsAfterBoth = 0;
            int connectionsAfterBoth = 0;
            bool redirectOk = false;
            QByteArray redirectBody;
            int requestsAfterRedirect = 0;
            int connectionsAfterRedirect = 0;
            bool thirdOk = false;
            int requestsAfterThird = 0;
            int connectionsAfterThird = 0;
            QString error;
        };
        // 全部在同一个工作线程里完成：下载线程内复用 keep-alive，重定向两跳复用连接。
        const Outcome outcome = runWithLoop([&] {
            Outcome o;
            DownloadItem item = itemFor("keepalive.bin", payload, "依赖库");
            item.url = server.url("/file");
            DownloadItem second = itemFor("keepalive2.bin", payload, "依赖库");
            second.url = server.url("/file?2");
            DownloadOptions options;
            options.concurrency = 1;
            options.chunked = false;
            options.retries = 0;
            options.sourceSwitchDelayMs = 0;
            options.slowSourceSwitch = false;
            const auto both = downloadFiles({item, second}, temp.path(), httpDownloadFetch(),
                                            DownloadSource::Official, {}, options);
            o.bothOk = both.ok();
            o.requestsAfterBoth = server.requestCount();
            o.connectionsAfterBoth = server.connectionCount();
            if (!o.bothOk) {
                o.error = both.failures.join('\n');
                return o;
            }
            DownloadFetch fetch = httpDownloadFetch();
            DownloadResponse response;
            QString error;
            o.redirectOk = fetch(server.url("/redirect"), DownloadResume{}, &response, &error);
            o.redirectBody = response.body;
            if (!o.redirectOk) o.error = error;
            o.requestsAfterRedirect = server.requestCount();
            o.connectionsAfterRedirect = server.connectionCount();
            DownloadResponse third;
            QString thirdError;
            o.thirdOk = fetch(server.url("/file"), DownloadResume{}, &third, &thirdError);
            if (!o.thirdOk && o.error.isEmpty()) o.error = thirdError;
            o.requestsAfterThird = server.requestCount();
            o.connectionsAfterThird = server.connectionCount();
            return o;
        });
        QVERIFY2(outcome.bothOk, qPrintable(outcome.error));
        // 两个文件由同一下载线程取得：2 个请求共用 1 条 TCP 连接。
        QCOMPARE(outcome.requestsAfterBoth, 2);
        QCOMPARE(outcome.connectionsAfterBoth, 1);
        QVERIFY2(outcome.redirectOk, qPrintable(outcome.error));
        QCOMPARE(outcome.redirectBody, payload);
        // /redirect + /file 两跳复用同一条连接；只比前一步多 1 条（新工作线程的连接）。
        QCOMPARE(outcome.requestsAfterRedirect, 4);
        QCOMPARE(outcome.connectionsAfterRedirect, 2);
        QVERIFY2(outcome.thirdOk, qPrintable(outcome.error));
        QCOMPARE(outcome.requestsAfterThird, 5);
        QCOMPARE(outcome.connectionsAfterThird, 2);
    }

    void httpDownloadCancellationAbortsInFlightReply()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString oldXdg = qEnvironmentVariable("XDG_CONFIG_HOME");
        const QString oldData = qEnvironmentVariable("XDG_DATA_HOME");
        qputenv("XDG_CONFIG_HOME", temp.filePath("config").toUtf8());
        qputenv("XDG_DATA_HOME", temp.filePath("data").toUtf8());
        const auto restore = qScopeGuard([&] {
            if (!oldXdg.isEmpty()) qputenv("XDG_CONFIG_HOME", oldXdg.toUtf8()); else qunsetenv("XDG_CONFIG_HOME");
            if (!oldData.isEmpty()) qputenv("XDG_DATA_HOME", oldData.toUtf8()); else qunsetenv("XDG_DATA_HOME");
        });
        KeepAliveHttpServer server;
        QVERIFY(server.listen());
        DownloadCancelPtr token = std::make_shared<DownloadCancel>();
        const QUrl url = server.url("/hang");
        DownloadFetch fetch = httpDownloadFetch();
        QElapsedTimer timer;
        timer.start();
        QFuture<bool> future = QtConcurrent::run([fetch, url, token] {
            DownloadResume resume;
            resume.cancel = token;
            DownloadResponse response;
            QString error;
            const bool ok = fetch(url, resume, &response, &error);
            return ok;
        });
        QThread::msleep(120);
        token->cancel();
        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 3000);
        QVERIFY2(timer.elapsed() < 2500, qPrintable(QString("cancel took %1 ms").arg(timer.elapsed())));
        QVERIFY(!future.result());
    }
};

QTEST_MAIN(TestDownloadEngine)
#include "tst_downloadengine.moc"
