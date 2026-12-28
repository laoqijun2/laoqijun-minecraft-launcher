#include "download.h"
#include "downloadsupport.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>
#include <QTemporaryDir>
#include <QScopeGuard>
#include <QUrl>
#include <QtTest>

namespace {

QByteArray bigContent(qint64 size)
{
    QByteArray data;
    data.reserve(static_cast<int>(size));
    for (qint64 i = 0; i < size; ++i)
        data.append(char('a' + (i % 26)));
    return data;
}

DownloadItem bigItem(const QByteArray &content)
{
    DownloadItem item;
    item.relativePath = QStringLiteral("libraries/big.bin");
    item.url = QUrl(QStringLiteral("https://piston-data.mojang.com/v1/objects/big.bin"));
    item.sha1 = QString::fromLatin1(
        QCryptographicHash::hash(content, QCryptographicHash::Sha1).toHex());
    item.size = content.size();
    item.category = QStringLiteral("依赖库");
    item.label = QStringLiteral("big.bin");
    return item;
}

struct ChunkServer {
    QByteArray content;
    QByteArray etag = "etag-big";
    bool supportsRange = true;
    bool rateLimitFirstChunk = false;
    bool failFirstChunk = false;
    int rangeRequests = 0;
    int sequentialRequests = 0;
    int chunkBytesWritten = 0;
    int inFlight = 0;
    int maxInFlight = 0;
    int delayMs = 0;

    QMutex mutex;

    DownloadFetch fetch()
    {
        return [this](const QUrl &, const DownloadResume &resume, DownloadResponse *response,
                      QString *error) {
            const bool chunk = resume.rangeStart >= 0 && resume.rangeEnd > resume.rangeStart;
            {
                QMutexLocker lock(&mutex);
                ++inFlight;
                maxInFlight = qMax(maxInFlight, inFlight);
            }
            const auto leave = qScopeGuard([this] {
                QMutexLocker lock(&mutex);
                --inFlight;
            });
            if (delayMs > 0) QThread::msleep(static_cast<unsigned long>(delayMs));
            if (chunk) {
                int currentRequest = 0;
                {
                    QMutexLocker lock(&mutex);
                    currentRequest = ++rangeRequests;
                }
                if (rateLimitFirstChunk && currentRequest == 1) {
                    *error = QStringLiteral("HTTP 429：Too Many Requests");
                    return false;
                }
                if (failFirstChunk && currentRequest == 1) {
                    *error = QStringLiteral("模拟分块中断");
                    return false;
                }
                if (!supportsRange) {
                    response->body = content;
                    response->partial = false;
                    response->validator = etag;
                    response->totalSize = content.size();
                    return true;
                }
                const qint64 start = resume.rangeStart;
                const qint64 end = qMin(resume.rangeEnd, content.size());
                const QByteArray slice = content.mid(static_cast<int>(start),
                                                     static_cast<int>(end - start));
                QFile file(resume.partPath);
                if (!file.open(QIODevice::ReadWrite) || !file.seek(start)
                    || file.write(slice) != slice.size()) {
                    *error = file.errorString();
                    return false;
                }
                {
                    QMutexLocker lock(&mutex);
                    chunkBytesWritten += slice.size();
                }
                response->streamed = true;
                response->streamedBytes = slice.size();
                response->partial = true;
                response->validator = etag;
                response->totalSize = content.size();
                return true;
            }
            {
                QMutexLocker lock(&mutex);
                ++sequentialRequests;
            }
            if (resume.offset > 0) {
                if (!supportsRange || resume.offset >= content.size()) {
                    response->body = content;
                    response->partial = false;
                } else {
                    response->body = content.mid(static_cast<int>(resume.offset));
                    response->partial = true;
                }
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

} // namespace

class TestChunked : public QObject {
    Q_OBJECT
private slots:
    void largeFileUsesRangesAndVerifiesChecksum()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto content = bigContent(9LL * 1024 * 1024 + 137);
        const auto item = bigItem(content);
        ChunkServer server;
        server.content = content;
        DownloadOptions options;
        options.chunkThresholdBytes = 8LL * 1024 * 1024;
        options.chunkCount = 3;
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, options);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(result.downloaded, 1);
        QVERIFY(server.rangeRequests >= 3);
        QCOMPARE(server.sequentialRequests, 0);
        QCOMPARE(server.chunkBytesWritten, content.size());
        QFile installed(temp.filePath(item.relativePath));
        QVERIFY(installed.open(QIODevice::ReadOnly));
        QCOMPARE(installed.readAll(), content);
        QVERIFY(!QFileInfo::exists(temp.filePath(item.relativePath + QStringLiteral(".part.meta"))));
    }

    void rangeRequestsRunConcurrentlyAndVerifyChecksum()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto content = bigContent(9LL * 1024 * 1024 + 137);
        const auto item = bigItem(content);
        ChunkServer server;
        server.content = content;
        server.delayMs = 60;
        DownloadOptions options;
        options.chunkThresholdBytes = 8LL * 1024 * 1024;
        options.chunkCount = 3;
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, options);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(result.downloaded, 1);
        QCOMPARE(server.rangeRequests, 3);
        QCOMPARE(server.sequentialRequests, 0);
        QVERIFY2(server.maxInFlight > 1,
                 qPrintable(QString("range requests never overlapped: maxInFlight=%1")
                                .arg(server.maxInFlight)));
        QVERIFY(server.maxInFlight <= options.chunkCount);
        QCOMPARE(server.chunkBytesWritten, content.size());
        QFile installed(temp.filePath(item.relativePath));
        QVERIFY(installed.open(QIODevice::ReadOnly));
        QCOMPARE(installed.readAll(), content);
        QVERIFY(!QFileInfo::exists(temp.filePath(item.relativePath + QStringLiteral(".part.meta"))));
    }

    void supportsResumeFromCompletedRanges()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto content = bigContent(9LL * 1024 * 1024 + 41);
        const auto item = bigItem(content);
        // 模拟上次分块下载中断：前两个区间已完成并记在 schema 2 的 .part.meta 中。
        const QString finalPath = temp.filePath(item.relativePath);
        const QString partPath = finalPath + QStringLiteral(".part");
        QVERIFY(QDir().mkpath(QFileInfo(partPath).absolutePath()));
        QFile part(partPath);
        QVERIFY(part.open(QIODevice::ReadWrite));
        const qint64 chunkSize = content.size() / 3 + 1;
        QCOMPARE(part.write(content.left(static_cast<int>(2 * chunkSize))),
                 2 * chunkSize);
        part.close();
        ChunkMeta meta;
        meta.validator = "etag-big";
        meta.totalSize = content.size();
        meta.completed.append(ByteRange{0, chunkSize});
        meta.completed.append(ByteRange{chunkSize, 2 * chunkSize});
        QVERIFY(saveChunkMeta(finalPath, meta));
        ChunkServer second;
        second.content = content;
        DownloadOptions options;
        options.chunkThresholdBytes = 8LL * 1024 * 1024;
        options.chunkCount = 3;
        const auto resumed = downloadFiles({item}, temp.path(), second.fetch(),
                                           DownloadSource::Official, {}, options);
        QVERIFY2(resumed.ok(), qPrintable(resumed.failures.join('\n')));
        QCOMPARE(second.rangeRequests, 1);
        QCOMPARE(second.sequentialRequests, 0);
        QFile installed(temp.filePath(item.relativePath));
        QVERIFY(installed.open(QIODevice::ReadOnly));
        QCOMPARE(installed.readAll(), content);
    }

    void rateLimitDegradesToSequential()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto content = bigContent(9LL * 1024 * 1024 + 7);
        const auto item = bigItem(content);
        ChunkServer server;
        server.content = content;
        server.rateLimitFirstChunk = true;
        DownloadOptions options;
        options.chunkThresholdBytes = 8LL * 1024 * 1024;
        options.chunkCount = 3;
        options.retryDelayMs = 0;
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, options);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QVERIFY(server.rangeRequests >= 1);
        QVERIFY(server.sequentialRequests > 0);
    }

    void serverIgnoringRangeDegradesToSequential()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto content = bigContent(9LL * 1024 * 1024 + 13);
        const auto item = bigItem(content);
        ChunkServer server;
        server.content = content;
        server.supportsRange = false;
        DownloadOptions options;
        options.chunkThresholdBytes = 8LL * 1024 * 1024;
        options.chunkCount = 3;
        options.retryDelayMs = 0;
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, options);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QVERIFY(server.rangeRequests >= 1);
        QVERIFY(server.sequentialRequests > 0);
    }
};

QTEST_MAIN(TestChunked)
#include "tst_chunked.moc"
