#include "download.h"

#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFuture>
#include <QFutureWatcher>
#include <QHash>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QScopeGuard>
#include <QtConcurrentRun>
#include <QtTest>

namespace {

QByteArray digest(const QByteArray &data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex();
}

QByteArray contentFor(const QString &name)
{
    return "content of " + name.toUtf8() + QByteArray(64, 'x');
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

// 模拟上次中断时随 .part 一起落盘的续传状态（工单 10 的 sidecar 格式）。
void writeResumeMeta(const QString &target, const QByteArray &validator, qint64 totalSize)
{
    const QJsonObject object{{QStringLiteral("schema"), 1},
                             {QStringLiteral("validator"), QString::fromUtf8(validator)},
                             {QStringLiteral("totalSize"), totalSize}};
    writeFile(target + QStringLiteral(".part.meta"),
              QJsonDocument(object).toJson(QJsonDocument::Compact));
}

DownloadItem itemFor(const QString &name, const QByteArray &content,
                     const QString &category = QStringLiteral("依赖库"))
{
    DownloadItem item;
    item.relativePath = name;
    item.url = QUrl(QStringLiteral("https://piston-data.mojang.com/v1/objects/") + name);
    item.sha1 = QString::fromLatin1(digest(content));
    item.size = content.size();
    item.category = category;
    item.label = name;
    return item;
}

// 可注入的假下载来源：记录请求、支持 Range、可模拟网络失败与损坏内容。
class FakeServer {
public:
    QHash<QString, QByteArray> files;  // url.path() -> 内容
    QHash<QString, int> failTimes;      // url.path() -> 前几次失败的次数
    QHash<QString, int> corruptTimes;   // url.path() -> 前几次返回损坏内容的次数
    QHash<QString, int> interruptTimes; // url.path() -> 前几次在正文中途断开
    QHash<QString, int> interruptBytes; // url.path() -> 断开前已经收到的字节数
    QHash<QString, QByteArray> etags;   // url.path() -> 内容标识；空表示来源不提供
    QHash<QString, int> attempts;
    QVector<qint64> offsets;
    QVector<DownloadResume> resumes;    // 每次请求带的断点条件
    bool supportsRanges = true;         // 来源是否执行 Range（false 时总是返回完整内容）
    bool returnChangedSuffix = false;   // 内容已变化仍返回 206 后缀（不守约的来源）
    int requests = 0;
    int inFlight = 0;
    int maxInFlight = 0;
    int delayMs = 0;

    DownloadFetch fetch()
    {
        return [this](const QUrl &url, const DownloadResume &resume, DownloadResponse *response,
                      QString *error) {
            const auto key = url.path();
            int remainingFailure = 0;
            int remainingCorrupt = 0;
            int remainingInterrupt = 0;
            int interruptedBytes = 0;
            QByteArray content;
            QByteArray etag;
            {
                QMutexLocker lock(&mutex);
                ++requests;
                ++inFlight;
                maxInFlight = qMax(maxInFlight, inFlight);
                ++attempts[key];
                offsets.append(resume.offset);
                resumes.append(resume);
                remainingFailure = failTimes.value(key);
                remainingCorrupt = corruptTimes.value(key);
                remainingInterrupt = interruptTimes.value(key);
                interruptedBytes = interruptBytes.value(key);
                if (remainingFailure > 0) failTimes[key] = remainingFailure - 1;
                if (remainingCorrupt > 0) corruptTimes[key] = remainingCorrupt - 1;
                if (remainingInterrupt > 0) interruptTimes[key] = remainingInterrupt - 1;
                content = files.value(key);
                etag = etags.value(key);
            }
            if (delayMs > 0) QThread::msleep(static_cast<unsigned long>(delayMs));
            {
                QMutexLocker lock(&mutex);
                --inFlight;
            }
            if (remainingFailure > 0) {
                *error = QStringLiteral("模拟网络错误");
                return false;
            }
            if (content.isEmpty() && !files.contains(key)) {
                *error = QStringLiteral("HTTP 404：没有这个文件");
                return false;
            }
            const qint64 offset = resume.offset;
            if (remainingInterrupt > 0 && offset == 0) {
                // 连接在正文中途断开：只交出已经收到的前缀，后续靠断点继续。
                response->body = content.left(qMin<qint64>(interruptedBytes, content.size()));
                response->partial = false;
                response->validator = etag;
                response->totalSize = content.size();
                *error = QStringLiteral("网络连接中断");
                return false;
            }
            if (offset > 0) {
                const bool validatorMatches =
                    resume.validator.isEmpty() || etag.isEmpty() || resume.validator == etag;
                if (!validatorMatches && !returnChangedSuffix) {
                    // 内容已变化：服务端对 If-Range 返回完整内容（200），不能拼接。
                    response->body = content;
                    response->partial = false;
                    response->validator = etag;
                    response->totalSize = content.size();
                    return true;
                }
                if (!supportsRanges) {
                    response->body = content;
                    response->partial = false;
                    response->validator = etag;
                    response->totalSize = content.size();
                    return true;
                }
                if (offset >= content.size()) {
                    *error = QStringLiteral("HTTP 416：Requested Range Not Satisfiable");
                    return false;
                }
                response->body = content.mid(offset);
                response->partial = true;
            } else {
                response->body = content;
                response->partial = false;
            }
            response->validator = etag;
            response->totalSize = content.size();
            if (remainingCorrupt > 0) {
                response->body = QByteArray(content.size(), 'z');
                response->partial = false;
            }
            return true;
        };
    }

private:
    QMutex mutex;
};

// 可区分官方源与镜像的两个假来源：按完整 URL 记录请求，并可注入超时、429、
// 缺包与损坏内容，用来验证逐文件换源。
class SwitchServer {
public:
    QHash<QString, QByteArray> bodies;   // 完整 URL -> 内容
    QHash<QString, int> failTimes;       // 完整 URL -> 前几次失败的次数
    QHash<QString, QString> failError;   // 完整 URL -> 失败时的错误文本
    QHash<QString, int> corruptTimes;    // 完整 URL -> 前几次返回损坏内容的次数
    QHash<QString, int> attempts;
    QStringList requested;

    DownloadFetch fetch()
    {
        return [this](const QUrl &url, const DownloadResume &resume, DownloadResponse *response,
                      QString *error) {
            const auto key = url.toString();
            int remainingFailure = 0;
            int remainingCorrupt = 0;
            QByteArray content;
            {
                QMutexLocker lock(&mutex);
                requested << key;
                ++attempts[key];
                remainingFailure = failTimes.value(key);
                remainingCorrupt = corruptTimes.value(key);
                if (remainingFailure > 0) failTimes[key] = remainingFailure - 1;
                if (remainingCorrupt > 0) corruptTimes[key] = remainingCorrupt - 1;
                content = bodies.value(key);
            }
            if (remainingFailure > 0) {
                *error = failError.value(key, QStringLiteral("模拟网络超时"));
                return false;
            }
            if (!bodies.contains(key)) {
                *error = QStringLiteral("HTTP 404：没有这个文件");
                return false;
            }
            const qint64 offset = resume.offset;
            if (offset > 0) {
                if (offset >= content.size()) {
                    *error = QStringLiteral("HTTP 416：Requested Range Not Satisfiable");
                    return false;
                }
                response->body = content.mid(offset);
                response->partial = true;
            } else {
                response->body = content;
                response->partial = false;
            }
            response->totalSize = content.size();
            if (remainingCorrupt > 0) {
                response->body = QByteArray(content.size(), 'z');
                response->partial = false;
            }
            return true;
        };
    }

private:
    QMutex mutex;
};

DownloadOptions quickOptions(int retries = 1)
{
    DownloadOptions options;
    options.retries = retries;
    options.retryDelayMs = 0;
    options.rateLimitDelayMs = 0;
    options.sourceSwitchDelayMs = 0;
    return options;
}

// 本机回环 HTTP 服务：按脚本顺序返回响应，用于在真实 httpDownloadFetch() 下
// 复现 429 错误正文与 206 续传，验证流式写入不会把错误页拼进 .part。
class ScriptedHttpServer : public QObject {
    Q_OBJECT
public:
    struct Reply {
        QByteArray statusLine;
        QByteArray headers;
        QByteArray body;
    };

    ScriptedHttpServer()
    {
        connect(&server, &QTcpServer::newConnection, this, [this] {
            while (auto *socket = server.nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
                    buffers[socket] += socket->readAll();
                    const int end = buffers[socket].indexOf("\r\n\r\n");
                    if (end < 0) return;
                    const QByteArray head = buffers[socket].left(end);
                    buffers.remove(socket);
                    Reply reply;
                    {
                        QMutexLocker lock(&mutex);
                        requests.append(head);
                        const int index = requests.size() - 1;
                        reply = index < script.size()
                            ? script.at(index)
                            : Reply{"HTTP/1.1 500 Internal Server Error\r\n",
                                    "Content-Length: 0\r\nConnection: close\r\n", {}};
                    }
                    socket->write(reply.statusLine + reply.headers + "\r\n" + reply.body);
                    socket->disconnectFromHost();
                });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
    }

    ~ScriptedHttpServer() override
    {
        for (auto *socket : buffers.keys()) socket->deleteLater();
    }

    bool listen() { return server.listen(QHostAddress::LocalHost, 0); }

    QUrl url(const QString &path) const
    {
        return QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(server.serverPort()).arg(path));
    }

    int count() const
    {
        QMutexLocker lock(&mutex);
        return requests.size();
    }

    QByteArray requestAt(int index) const
    {
        QMutexLocker lock(&mutex);
        return index >= 0 && index < requests.size() ? requests.at(index) : QByteArray();
    }

    QByteArray lastRequest() const
    {
        QMutexLocker lock(&mutex);
        return requests.isEmpty() ? QByteArray() : requests.last();
    }

    QVector<Reply> script;

private:
    mutable QMutex mutex;
    QTcpServer server;
    QHash<QTcpSocket *, QByteArray> buffers;
    QVector<QByteArray> requests;
};

} // namespace

class TestDownload : public QObject {
    Q_OBJECT

private slots:
    void downloadsAndVerifiesFiles()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        QVector<DownloadItem> items;
        for (const auto &name : {QStringLiteral("a.jar"), QStringLiteral("dir/b.jar")}) {
            const auto content = contentFor(name);
            server.files.insert(QUrl(itemFor(name, content).url).path(), content);
            items.append(itemFor(name, content));
        }
        const auto result = downloadFiles(items, temp.path(), server.fetch(),
                                          DownloadSource::Official);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(result.total, 2);
        QCOMPARE(result.downloaded, 2);
        QCOMPARE(result.reused, 0);
        QCOMPARE(result.failed, 0);
        QCOMPARE(result.downloadedBytes, items.at(0).size + items.at(1).size);
        QCOMPARE(readFile(temp.filePath("a.jar")), contentFor(QStringLiteral("a.jar")));
        QCOMPARE(readFile(temp.filePath("dir/b.jar")), contentFor(QStringLiteral("dir/b.jar")));
        QCOMPARE(server.requests, 2);
    }

    void reusesVerifiedFilesWithoutNetwork()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto content = contentFor(QStringLiteral("client.jar"));
        server.files.insert(QUrl(itemFor(QStringLiteral("client.jar"), content).url).path(),
                            content);
        writeFile(temp.filePath("client.jar"), content);
        const auto result = downloadFiles({itemFor(QStringLiteral("client.jar"), content)},
                                          temp.path(), server.fetch(), DownloadSource::Official);
        QVERIFY(result.ok());
        QCOMPARE(result.reused, 1);
        QCOMPARE(result.downloaded, 0);
        QCOMPARE(server.requests, 0);
    }

    void replacesCorruptExistingFile()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto content = contentFor(QStringLiteral("lib.jar"));
        server.files.insert(QUrl(itemFor(QStringLiteral("lib.jar"), content).url).path(), content);
        writeFile(temp.filePath("lib.jar"), QByteArray(content.size(), 'q'));
        const auto result = downloadFiles({itemFor(QStringLiteral("lib.jar"), content)},
                                          temp.path(), server.fetch(), DownloadSource::Official);
        QVERIFY(result.ok());
        QCOMPARE(result.downloaded, 1);
        QCOMPARE(readFile(temp.filePath("lib.jar")), content);
        QVERIFY(!QFileInfo::exists(temp.filePath("lib.jar.part")));
    }

    void resumesPartialDownloadWithRange()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto content = contentFor(QStringLiteral("asset"));
        server.files.insert(QUrl(itemFor(QStringLiteral("asset"), content).url).path(), content);
        const qint64 half = content.size() / 2;
        writeFile(temp.filePath("asset.part"), content.left(half));
        const auto result = downloadFiles({itemFor(QStringLiteral("asset"), content)},
                                          temp.path(), server.fetch(), DownloadSource::Official);
        QVERIFY(result.ok());
        QCOMPARE(result.downloaded, 1);
        QCOMPARE(readFile(temp.filePath("asset")), content);
        QVERIFY(server.offsets.contains(half));
        QVERIFY(!QFileInfo::exists(temp.filePath("asset.part")));
    }

    void restartsWhenServerIgnoresRange()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        server.delayMs = 0;
        const auto content = contentFor(QStringLiteral("file"));
        server.files.insert(QUrl(itemFor(QStringLiteral("file"), content).url).path(), content);
        // 断点存在，但假来源对 Range 返回完整内容（partial=false）。
        writeFile(temp.filePath("file.part"), content.left(10));
        DownloadFetch fetch = [&server](const QUrl &url, const DownloadResume &resume,
                                        DownloadResponse *response, QString *error) {
            if (resume.offset > 0) {
                // 服务端忽略 Range：返回完整内容并置 partial=false。
                response->body = server.files.value(url.path());
                response->partial = false;
                response->totalSize = response->body.size();
                return true;
            }
            return server.fetch()(url, resume, response, error);
        };
        const auto result = downloadFiles({itemFor(QStringLiteral("file"), content)}, temp.path(),
                                          fetch, DownloadSource::Official);
        QVERIFY(result.ok());
        QCOMPARE(readFile(temp.filePath("file")), content);
    }

    void retriesTransientNetworkFailures()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto content = contentFor(QStringLiteral("flaky"));
        const auto url = itemFor(QStringLiteral("flaky"), content).url;
        server.files.insert(url.path(), content);
        server.failTimes.insert(url.path(), 2);
        DownloadOptions options;
        options.retries = 3;
        options.retryDelayMs = 0;
        const auto result = downloadFiles({itemFor(QStringLiteral("flaky"), content)},
                                          temp.path(), server.fetch(), DownloadSource::Official,
                                          {}, options);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(server.attempts.value(url.path()), 3);
        QCOMPARE(readFile(temp.filePath("flaky")), content);
    }

    void retriesAfterChecksumMismatch()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto content = contentFor(QStringLiteral("corrupt"));
        const auto url = itemFor(QStringLiteral("corrupt"), content).url;
        server.files.insert(url.path(), content);
        server.corruptTimes.insert(url.path(), 1);
        DownloadOptions options;
        options.retryDelayMs = 0;
        const auto result = downloadFiles({itemFor(QStringLiteral("corrupt"), content)},
                                          temp.path(), server.fetch(), DownloadSource::Official,
                                          {}, options);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(server.attempts.value(url.path()), 2);
        QCOMPARE(readFile(temp.filePath("corrupt")), content);
    }

    void neverPublishesCorruptContent()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto content = contentFor(QStringLiteral("bad"));
        const auto url = itemFor(QStringLiteral("bad"), content).url;
        server.files.insert(url.path(), content);
        server.corruptTimes.insert(url.path(), 100);
        DownloadOptions options;
        options.retries = 1;
        options.retryDelayMs = 0;
        const auto result = downloadFiles({itemFor(QStringLiteral("bad"), content)}, temp.path(),
                                          server.fetch(), DownloadSource::Official, {}, options);
        QVERIFY(!result.ok());
        QCOMPARE(result.failed, 1);
        QVERIFY(!QFileInfo::exists(temp.filePath("bad")));
        QVERIFY(!QFileInfo::exists(temp.filePath("bad.part")));
        QVERIFY(result.failures.first().contains(QStringLiteral("SHA1")));
    }

    void limitsConcurrentDownloads()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        server.delayMs = 25;
        QVector<DownloadItem> items;
        for (int index = 0; index < 8; ++index) {
            const auto name = QStringLiteral("c%1").arg(index);
            const auto content = contentFor(name);
            server.files.insert(QUrl(itemFor(name, content).url).path(), content);
            items.append(itemFor(name, content));
        }
        DownloadOptions options;
        options.concurrency = 2;
        const auto result = downloadFiles(items, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, options);
        QVERIFY(result.ok());
        QCOMPARE(result.downloaded, 8);
        QVERIFY2(server.maxInFlight <= 2, qPrintable(QStringLiteral("并发 %1").arg(server.maxInFlight)));
        QVERIFY(server.maxInFlight >= 2);
    }

    void reportsProgressUntilFinished()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        QVector<DownloadItem> items;
        for (int index = 0; index < 3; ++index) {
            const auto name = QStringLiteral("p%1").arg(index);
            const auto content = contentFor(name);
            server.files.insert(QUrl(itemFor(name, content).url).path(), content);
            items.append(itemFor(name, content));
        }
        QVector<DownloadProgress> snapshots;
        const auto result = downloadFiles(
            items, temp.path(), server.fetch(), DownloadSource::Official,
            [&snapshots](const DownloadProgress &progress) { snapshots.append(progress); });
        QVERIFY(result.ok());
        QVERIFY(!snapshots.isEmpty());
        QCOMPARE(snapshots.last().finished, true);
        QCOMPARE(snapshots.last().total, 3);
        QCOMPARE(snapshots.last().completed, 3);
        QCOMPARE(snapshots.last().downloaded, 3);
        int previous = 0;
        for (const auto &snapshot : snapshots) {
            QVERIFY(snapshot.completed >= previous);
            previous = snapshot.completed;
        }
    }

    void rejectsUnsafeRelativePaths()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto content = contentFor(QStringLiteral("x"));
        const auto url = itemFor(QStringLiteral("x"), content).url;
        server.files.insert(url.path(), content);
        DownloadItem escape = itemFor(QStringLiteral("x"), content);
        escape.relativePath = QStringLiteral("../escape.bin");
        const auto result = downloadFiles({escape}, temp.path(), server.fetch(),
                                          DownloadSource::Official);
        QVERIFY(!result.ok());
        QCOMPARE(result.failed, 1);
        QVERIFY(!QFileInfo::exists(temp.path() + "/../escape.bin"));
    }

    void emptyFileListIsSuccess()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        bool finished = false;
        const auto result = downloadFiles({}, temp.path(), server.fetch(),
                                          DownloadSource::Official,
                                          [&finished](const DownloadProgress &progress) {
                                              finished = progress.finished;
                                          });
        QVERIFY(result.ok());
        QVERIFY(finished);
    }

    void mapsBmclapiSources()
    {
        QCOMPARE(sourceUrl(QUrl(QStringLiteral(
                               "http://resources.download.minecraft.net/ab/abcdef")),
                           DownloadSource::BmclApi)
                     .toString(),
                 QStringLiteral("https://bmclapi2.bangbang93.com/assets/ab/abcdef"));
        QCOMPARE(sourceUrl(QUrl(QStringLiteral(
                               "https://libraries.minecraft.net/com/example/a.jar")),
                           DownloadSource::BmclApi)
                     .toString(),
                 QStringLiteral("https://bmclapi2.bangbang93.com/maven/com/example/a.jar"));
        QCOMPARE(sourceUrl(QUrl(QStringLiteral(
                               "https://piston-meta.mojang.com/v1/packages/a/1.20.1.json")),
                           DownloadSource::BmclApi)
                     .toString(),
                 QStringLiteral("https://bmclapi2.bangbang93.com/v1/packages/a/1.20.1.json"));
        QCOMPARE(sourceUrl(QUrl(QStringLiteral(
                               "https://piston-data.mojang.com/v1/objects/a/client.jar")),
                           DownloadSource::BmclApi)
                     .toString(),
                 QStringLiteral("https://bmclapi2.bangbang93.com/v1/objects/a/client.jar"));
        // 官方源不改写；未知域名也不猜测。
        QCOMPARE(sourceUrl(QUrl(QStringLiteral("https://piston-meta.mojang.com/a")),
                           DownloadSource::Official)
                     .toString(),
                 QStringLiteral("https://piston-meta.mojang.com/a"));
        QCOMPARE(sourceUrl(QUrl(QStringLiteral("https://example.com/a")),
                           DownloadSource::BmclApi)
                     .toString(),
                 QStringLiteral("https://example.com/a"));
    }

    void readsSourceFromEnvironment()
    {
        const auto previous = qgetenv("LAUNCHER_SOURCE");
        qputenv("LAUNCHER_SOURCE", "bmclapi");
        QCOMPARE(downloadSourceFromEnvironment(), DownloadSource::BmclApi);
        qputenv("LAUNCHER_SOURCE", "official");
        QCOMPARE(downloadSourceFromEnvironment(), DownloadSource::Official);
        qputenv("LAUNCHER_SOURCE", "unknown-provider");
        QCOMPARE(downloadSourceFromEnvironment(), DownloadSource::Official);
        if (previous.isEmpty())
            qunsetenv("LAUNCHER_SOURCE");
        else
            qputenv("LAUNCHER_SOURCE", previous);
    }

    void mapsEachResourceCategoryToItsSources()
    {
        const QStringList mirrored{QStringLiteral("版本描述"), QStringLiteral("客户端"),
                                   QStringLiteral("依赖库"), QStringLiteral("资源索引"),
                                   QStringLiteral("资源对象"), QStringLiteral("Java 运行时")};
        for (const auto &category : mirrored) {
            QVERIFY2(sourceProvidesCategory(DownloadSource::Official, category),
                     qPrintable(category));
            QVERIFY2(sourceProvidesCategory(DownloadSource::BmclApi, category),
                     qPrintable(category));
            QCOMPARE(downloadSourceOrder(DownloadSource::BmclApi, category),
                     (QVector<DownloadSource>{DownloadSource::BmclApi,
                                              DownloadSource::Official}));
            QCOMPARE(downloadSourceOrder(DownloadSource::Official, category),
                     (QVector<DownloadSource>{DownloadSource::Official,
                                              DownloadSource::BmclApi}));
        }
        // 日志配置只有官方源提供，不能向 BMCLAPI 发请求。
        QVERIFY(sourceProvidesCategory(DownloadSource::Official, QStringLiteral("日志配置")));
        QVERIFY(!sourceProvidesCategory(DownloadSource::BmclApi, QStringLiteral("日志配置")));
        QCOMPARE(downloadSourceOrder(DownloadSource::BmclApi, QStringLiteral("日志配置")),
                 (QVector<DownloadSource>{DownloadSource::Official}));
    }

    void switchesToMirrorWhenOfficialTimesOut()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        SwitchServer server;
        const auto content = contentFor(QStringLiteral("client.jar"));
        const auto item = itemFor(QStringLiteral("client.jar"), content,
                                  QStringLiteral("客户端"));
        const auto officialUrl = item.url.toString();
        const auto mirrorUrl = sourceUrl(item.url, DownloadSource::BmclApi).toString();
        server.bodies.insert(mirrorUrl, content);
        server.failTimes.insert(officialUrl, 100);
        server.failError.insert(officialUrl, QStringLiteral("网络超时"));
        QVector<DownloadProgress> snapshots;
        const auto result = downloadFiles(
            {item}, temp.path(), server.fetch(), DownloadSource::Official,
            [&snapshots](const DownloadProgress &progress) { snapshots.append(progress); },
            quickOptions(1));
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(result.downloaded, 1);
        QCOMPARE(result.switched, 1);
        QCOMPARE(result.files.size(), 1);
        QCOMPARE(result.files.first().source, DownloadSource::BmclApi);
        QVERIFY(result.files.first().switched);
        QVERIFY(result.files.first().identityKnown);
        QVERIFY(result.files.first().resolvedUrl.endsWith(QStringLiteral("/client.jar")));
        QCOMPARE(result.files.first().failureKind, DownloadFailureKind::None);
        QCOMPARE(server.attempts.value(officialUrl), 2);
        QCOMPARE(server.attempts.value(mirrorUrl), 1);
        QCOMPARE(readFile(temp.filePath("client.jar")), content);
        QVERIFY(result.sourceSummary().contains(QStringLiteral("BMCLAPI")));
        QVERIFY(result.sourceSummary().contains(QStringLiteral("换源")));
        QVERIFY(!snapshots.isEmpty());
        QCOMPARE(snapshots.last().currentSource, QStringLiteral("BMCLAPI"));
    }

    void switchesToOfficialWhenMirrorIsMissing()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        SwitchServer server;
        const auto content = contentFor(QStringLiteral("lib.jar"));
        const auto item = itemFor(QStringLiteral("lib.jar"), content);
        const auto officialUrl = item.url.toString();
        const auto mirrorUrl = sourceUrl(item.url, DownloadSource::BmclApi).toString();
        // 镜像缺包（404），官方源有同一文件：反向换源。
        server.bodies.insert(officialUrl, content);
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::BmclApi, {}, quickOptions(0));
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(result.files.first().source, DownloadSource::Official);
        QCOMPARE(result.switched, 1);
        QCOMPARE(server.attempts.value(mirrorUrl), 1);
        QCOMPARE(server.attempts.value(officialUrl), 1);
        QCOMPARE(readFile(temp.filePath("lib.jar")), content);
        QVERIFY(result.sourceSummary().contains(QStringLiteral("官方源")));
    }

    void requestsLoggingConfigOnlyFromOfficialSource()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        SwitchServer server;
        const auto content = contentFor(QStringLiteral("client-1.12.xml"));
        const auto item = itemFor(QStringLiteral("assets/log_configs/client-1.12.xml"), content,
                                  QStringLiteral("日志配置"));
        const auto officialUrl = item.url.toString();
        const auto mirrorUrl = sourceUrl(item.url, DownloadSource::BmclApi).toString();
        server.bodies.insert(officialUrl, content);
        // 首选 BMCLAPI，但日志配置规则只允许官方源：不应向镜像发请求。
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::BmclApi, {}, quickOptions(0));
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(result.files.first().source, DownloadSource::Official);
        QVERIFY(result.files.first().switched);
        QCOMPARE(server.attempts.value(mirrorUrl), 0);
        QCOMPARE(server.attempts.value(officialUrl), 1);
        QVERIFY(!server.requested.contains(mirrorUrl));
    }

    void backsOffAndRetriesRateLimitedSource()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        SwitchServer server;
        const auto content = contentFor(QStringLiteral("asset"));
        const auto item = itemFor(QStringLiteral("asset"), content, QStringLiteral("资源对象"));
        const auto mirrorUrl = sourceUrl(item.url, DownloadSource::BmclApi).toString();
        server.bodies.insert(mirrorUrl, content);
        server.failTimes.insert(mirrorUrl, 2);
        server.failError.insert(mirrorUrl, QStringLiteral("HTTP 429：Too Many Requests"));
        auto options = quickOptions(3);
        options.rateLimitDelayMs = 15;
        QElapsedTimer timer;
        timer.start();
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::BmclApi, {}, options);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        // 429 先在同一来源按退避等待后重试，成功时来源仍是 BMCLAPI。
        QCOMPARE(server.attempts.value(mirrorUrl), 3);
        QCOMPARE(result.files.first().source, DownloadSource::BmclApi);
        QCOMPARE(result.switched, 0);
        QVERIFY2(timer.elapsed() >= 40, qPrintable(QStringLiteral("耗时 %1 ms").arg(timer.elapsed())));
    }

    void switchesAfterRepeatedRateLimits()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        SwitchServer server;
        const auto content = contentFor(QStringLiteral("asset"));
        const auto item = itemFor(QStringLiteral("asset"), content, QStringLiteral("资源对象"));
        const auto officialUrl = item.url.toString();
        const auto mirrorUrl = sourceUrl(item.url, DownloadSource::BmclApi).toString();
        server.bodies.insert(officialUrl, content);
        server.failTimes.insert(mirrorUrl, 100);
        server.failError.insert(mirrorUrl, QStringLiteral("HTTP 429：Too Many Requests"));
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::BmclApi, {}, quickOptions(0));
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(server.attempts.value(mirrorUrl), 1);
        QCOMPARE(server.attempts.value(officialUrl), 1);
        QCOMPARE(result.files.first().source, DownloadSource::Official);
        QCOMPARE(result.switched, 1);
    }

    void quarantinesChecksumFailuresAndKeepsVerifiedFiles()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        SwitchServer server;
        const auto good = contentFor(QStringLiteral("good.jar"));
        const auto bad = contentFor(QStringLiteral("bad.jar"));
        const auto goodItem = itemFor(QStringLiteral("good.jar"), good);
        const auto badItem = itemFor(QStringLiteral("bad.jar"), bad);
        for (const auto &url : {goodItem.url, badItem.url}) {
            server.bodies.insert(url.toString(), url == goodItem.url ? good : bad);
            server.bodies.insert(sourceUrl(url, DownloadSource::BmclApi).toString(),
                                 url == goodItem.url ? good : bad);
        }
        server.corruptTimes.insert(badItem.url.toString(), 100);
        server.corruptTimes.insert(sourceUrl(badItem.url, DownloadSource::BmclApi).toString(), 100);
        const auto first = downloadFiles({goodItem, badItem}, temp.path(), server.fetch(),
                                         DownloadSource::Official, {}, quickOptions(0));
        QVERIFY(!first.ok());
        QCOMPARE(first.failed, 1);
        QCOMPARE(first.failures.size(), 1);
        QVERIFY(first.failures.first().contains(QStringLiteral("bad.jar")));
        QVERIFY(first.failures.first().contains(QStringLiteral("SHA1")));
        // 校验失败的内容既没有发布成目标文件，也没有留下可复用的 .part。
        QVERIFY(!QFileInfo::exists(temp.filePath("bad.jar")));
        QVERIFY(!QFileInfo::exists(temp.filePath("bad.jar.part")));
        QCOMPARE(readFile(temp.filePath("good.jar")), good);
        // 修复来源后重试：已验证文件不再下载，只重试失败项。
        server.corruptTimes.clear();
        const auto requestsBefore = server.requested.size();
        const auto second = downloadFiles({goodItem, badItem}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, quickOptions(1));
        QVERIFY2(second.ok(), qPrintable(second.failures.join('\n')));
        QCOMPARE(second.reused, 1);
        QCOMPARE(second.downloaded, 1);
        QCOMPARE(server.requested.size() - requestsBefore, 1);
        QCOMPARE(readFile(temp.filePath("bad.jar")), bad);
    }

    void reportsCredentialFreeDownloadRequests()
    {
        const QUrl url(QStringLiteral(
            "https://piston-data.mojang.com/v1/objects/ab/abcdef/client.jar"));
        const auto plain = downloadRequestFor(url, 0);
        QVERIFY(plain.url.userInfo().isEmpty());
        QVERIFY(!plain.url.hasQuery() || !plain.url.query().contains(QStringLiteral("token")));
        QVERIFY(plain.userAgent.contains("launcher"));
        QVERIFY(plain.range.isEmpty());
        const auto ranged = downloadRequestFor(url, 128);
        QCOMPARE(ranged.range, QByteArray("bytes=128-"));
        // URL 自带用户名或令牌时不发起请求，避免把凭据发给下载源。
        DownloadFetch fetch = httpDownloadFetch();
        DownloadResponse response;
        QString error;
        QUrl credentialUrl(QStringLiteral("https://example.com/a.jar"));
        credentialUrl.setUserName(QStringLiteral("user"));
        credentialUrl.setPassword(QStringLiteral("test") + QStringLiteral("-pass"));
        QVERIFY(!fetch(credentialUrl, DownloadResume{}, &response, &error));
        QVERIFY(error.contains(QStringLiteral("凭据")));
    }

    void unmirroredPublisherIsRequestedOnceAndNotCountedAsSwitched()
    {
        for (const auto preferred : {DownloadSource::Official, DownloadSource::BmclApi}) {
            QTemporaryDir temp;
            QVERIFY(temp.isValid());
            SwitchServer server;
            const auto content = contentFor(QStringLiteral("thirdparty"));
            DownloadItem item = itemFor(QStringLiteral("thirdparty.jar"), content);
            // 非 Mojang 发布方不在 BMCLAPI 的镜像范围内，两种模式解析出同一地址。
            item.url = QUrl(QStringLiteral("https://downloads.example.org/files/thirdparty.jar"));
            server.bodies.insert(item.url.toString(), content);
            const auto targets = downloadTargets(item.url, preferred,
                                                 QStringLiteral("依赖库"));
            QCOMPARE(targets.size(), 1);
            QCOMPARE(targets.first().source, DownloadSource::Official);
            QCOMPARE(targets.first().url, item.url);
            const auto result = downloadFiles({item}, temp.path(), server.fetch(), preferred, {},
                                              quickOptions(0));
            QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
            // 同一地址只请求一次，来源标成实际发布方，不统计成换源。
            QCOMPARE(server.requested.size(), 1);
            QCOMPARE(result.files.first().source, DownloadSource::Official);
            QCOMPARE(result.files.first().resolvedUrl, item.url.toString());
            QVERIFY(!result.files.first().switched);
            QCOMPARE(result.switched, 0);
        }
    }

    void doesNotSwitchWithoutVerifiedContentIdentity()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        SwitchServer server;
        const auto content = contentFor(QStringLiteral("unverifiable"));
        DownloadItem item = itemFor(QStringLiteral("unverifiable.bin"), content);
        // 清单没有声明 SHA1：无法确认镜像内容与官方内容一致，不得自动换源。
        item.sha1.clear();
        const auto officialUrl = item.url.toString();
        const auto mirrorUrl = sourceUrl(item.url, DownloadSource::BmclApi).toString();
        server.bodies.insert(mirrorUrl, content);
        server.failTimes.insert(officialUrl, 100);
        server.failError.insert(officialUrl, QStringLiteral("网络超时"));
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, quickOptions(0));
        QVERIFY(!result.ok());
        QVERIFY(!result.files.first().identityKnown);
        QCOMPARE(server.attempts.value(mirrorUrl), 0);
        QVERIFY(!server.requested.contains(mirrorUrl));
        QCOMPARE(result.files.first().failureKind, DownloadFailureKind::Timeout);
    }

    void md5IdentityAllowsPerFileSwitchAndRejectsMismatch()
    {
        // 发布方清单只给 MD5（LiteLoader 历史发行）：MD5 也是可核验的内容标识，
        // 官方源失败后可按文件换到 BMCLAPI；内容与 MD5 不符时不得发布。
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        SwitchServer server;
        const auto content = contentFor(QStringLiteral("liteloader"));
        const auto expectedMd5 =
            QString::fromLatin1(QCryptographicHash::hash(content, QCryptographicHash::Md5).toHex());
        DownloadItem item;
        item.relativePath =
            QStringLiteral("libraries/com/mumfrey/liteloader/1.12.2-SNAPSHOT/"
                           "liteloader-1.12.2-SNAPSHOT.jar");
        item.url = QUrl(QStringLiteral("https://dl.liteloader.com/versions/com/mumfrey/liteloader/"
                                       "1.12.2-SNAPSHOT/liteloader-1.12.2-SNAPSHOT.jar"));
        item.md5 = expectedMd5;
        item.category = QStringLiteral("LiteLoader 加载器");
        const auto officialUrl = item.url.toString();
        const auto mirrorUrl = sourceUrl(item.url, DownloadSource::BmclApi).toString();
        QCOMPARE(mirrorUrl, QStringLiteral("https://bmclapi2.bangbang93.com/maven/com/mumfrey/"
                                           "liteloader/1.12.2-SNAPSHOT/liteloader-1.12.2-SNAPSHOT.jar"));
        server.bodies.insert(mirrorUrl, content);
        server.failTimes.insert(officialUrl, 100);
        server.failError.insert(officialUrl, QStringLiteral("HTTP 500"));
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, quickOptions(0));
        QVERIFY2(result.ok(), qPrintable(result.error + '\n' + result.failures.join('\n')));
        QCOMPARE(result.downloaded, 1);
        QCOMPARE(result.files.first().source, DownloadSource::BmclApi);
        QVERIFY(result.files.first().identityKnown);
        QVERIFY(result.files.first().switched);
        QCOMPARE(result.downloadedBmclapi, 1);
        const auto target = temp.filePath(item.relativePath);
        QVERIFY(fileMatches(target, QString(), -1, expectedMd5));
        QVERIFY(!fileMatches(target, QString(), -1, QString(32, '0')));

        // 镜像返回的内容与 MD5 不符：校验失败，不发布损坏文件。
        QTemporaryDir broken;
        QVERIFY(broken.isValid());
        SwitchServer mismatch;
        mismatch.bodies.insert(mirrorUrl, QByteArrayLiteral("wrong bytes"));
        mismatch.failTimes.insert(officialUrl, 100);
        const auto rejected = downloadFiles({item}, broken.path(), mismatch.fetch(),
                                            DownloadSource::Official, {}, quickOptions(0));
        QVERIFY(!rejected.ok());
        QCOMPARE(rejected.files.first().failureKind, DownloadFailureKind::Checksum);
        QVERIFY(!QFileInfo::exists(broken.filePath(item.relativePath)));
    }

    void reusesFileMatchingMd5WithoutNetwork()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto content = contentFor(QStringLiteral("liteloader-reuse"));
        DownloadItem item;
        item.relativePath = QStringLiteral("libraries/com/mumfrey/liteloader/1.12.2-SNAPSHOT/"
                                           "liteloader-1.12.2-SNAPSHOT.jar");
        item.url = QUrl(QStringLiteral("https://dl.liteloader.com/versions/com/mumfrey/liteloader/"
                                       "1.12.2-SNAPSHOT/liteloader-1.12.2-SNAPSHOT.jar"));
        item.md5 = QString::fromLatin1(
            QCryptographicHash::hash(content, QCryptographicHash::Md5).toHex());
        const auto target = temp.filePath(item.relativePath);
        writeFile(target, content);
        SwitchServer server;
        const auto first = downloadFiles({item}, temp.path(), server.fetch(),
                                         DownloadSource::Official, {}, quickOptions(0));
        QVERIFY(first.ok());
        QCOMPARE(first.reused, 1);
        QCOMPARE(first.downloaded, 0);
        QVERIFY(server.requested.isEmpty());

        // 内容被改动后不再视为已校验：重新下载并通过 MD5 校验。
        writeFile(target, QByteArrayLiteral("tampered"));
        server.bodies.insert(item.url.toString(), content);
        const auto second = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, quickOptions(0));
        QVERIFY2(second.ok(), qPrintable(second.error + '\n' + second.failures.join('\n')));
        QCOMPARE(second.downloaded, 1);
        QCOMPARE(second.reused, 0);
    }

    void protectsExistingTargetUntilVerifiedReplacement()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        SwitchServer server;
        const auto content = contentFor(QStringLiteral("protected.jar"));
        const auto item = itemFor(QStringLiteral("protected.jar"), content);
        const auto oldContent = QByteArray(content.size(), '!');
        writeFile(temp.filePath("protected.jar"), oldContent);
        for (const auto &url : {item.url, sourceUrl(item.url, DownloadSource::BmclApi)}) {
            server.bodies.insert(url.toString(), content);
            server.corruptTimes.insert(url.toString(), 100);
        }
        const auto failed = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, quickOptions(0));
        QVERIFY(!failed.ok());
        // 网络取数失败时原有目标文件保持原样：不删除，也不用未通过校验的内容覆盖。
        QCOMPARE(readFile(temp.filePath("protected.jar")), oldContent);
        QVERIFY(!QFileInfo::exists(temp.filePath("protected.jar.part")));
        QVERIFY(!QFileInfo::exists(temp.filePath("protected.jar.old")));
        QCOMPARE(failed.files.first().failureKind, DownloadFailureKind::Checksum);
        // 来源恢复后，只有通过校验的新内容才替换原文件。
        server.corruptTimes.clear();
        const auto replaced = downloadFiles({item}, temp.path(), server.fetch(),
                                            DownloadSource::Official, {}, quickOptions(0));
        QVERIFY2(replaced.ok(), qPrintable(replaced.failures.join('\n')));
        QCOMPARE(readFile(temp.filePath("protected.jar")), content);
        QVERIFY(!QFileInfo::exists(temp.filePath("protected.jar.old")));
    }

    void recordsFailureKindsForLockedSourceRecovery()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        SwitchServer server;
        const auto content = contentFor(QStringLiteral("missing"));
        const auto item = itemFor(QStringLiteral("missing.jar"), content);
        // 两个来源都缺包：结果记录失败性质与尝试过的地址，供锁定来源时暂停与重试。
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, quickOptions(0));
        QVERIFY(!result.ok());
        const auto &file = result.files.first();
        QCOMPARE(file.failureKind, DownloadFailureKind::Missing);
        QCOMPARE(file.attempts, 2);
        QCOMPARE(file.resolvedUrl, sourceUrl(item.url, DownloadSource::BmclApi).toString());
        QCOMPARE(downloadFailureKindKey(file.failureKind), QStringLiteral("missing"));
        QVERIFY(file.failure.contains(QStringLiteral("官方源")));
        QVERIFY(file.failure.contains(QStringLiteral("BMCLAPI")));
    }

    void lockedSourceNeverUsesAnotherProvider()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        SwitchServer server;
        const auto content = contentFor(QStringLiteral("locked.jar"));
        const auto item = itemFor(QStringLiteral("locked.jar"), content);
        const auto officialUrl = item.url.toString();
        const auto mirrorUrl = sourceUrl(item.url, DownloadSource::BmclApi).toString();
        server.bodies.insert(mirrorUrl, content);
        server.failTimes.insert(officialUrl, 100);
        auto options = quickOptions(0);
        options.allowSourceSwitch = false;
        const auto locked = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, options);
        QVERIFY(!locked.ok());
        // 锁定官方源时即使镜像可用也不换源。
        QCOMPARE(server.attempts.value(mirrorUrl), 0);
        QCOMPARE(locked.switched, 0);
        QCOMPARE(locked.files.first().failureKind, DownloadFailureKind::Timeout);
        // 锁定 BMCLAPI 而该来源不提供日志配置：不发任何请求，直接说明缺项。
        const auto logContent = contentFor(QStringLiteral("client-1.12.xml"));
        const auto log = itemFor(QStringLiteral("assets/log_configs/client-1.12.xml"),
                                 logContent, QStringLiteral("日志配置"));
        const auto requestsBefore = server.requested.size();
        const auto missing = downloadFiles({log}, temp.path(), server.fetch(),
                                           DownloadSource::BmclApi, {}, options);
        QVERIFY(!missing.ok());
        QCOMPARE(server.requested.size(), requestsBefore);
        QCOMPARE(missing.files.first().failureKind, DownloadFailureKind::Missing);
        QVERIFY(missing.files.first().failure.contains(QStringLiteral("BMCLAPI")));
    }

    // 工单 10：中断下载后重新打开启动器。取数实现交回已经收到的部分内容时，
    // 引擎必须把它落盘成断点，下一次带 Range 与标识从断点继续。
    void persistsPartialResponseAndResumesFromIt()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto content = contentFor(QStringLiteral("client.jar"));
        const auto item = itemFor(QStringLiteral("client.jar"), content,
                                  QStringLiteral("客户端"));
        const auto key = item.url.path();
        server.files.insert(key, content);
        server.etags.insert(key, QByteArrayLiteral("\"client-v1\""));
        const qint64 half = content.size() / 2;
        server.interruptTimes.insert(key, 1);
        server.interruptBytes.insert(key, static_cast<int>(half));
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, quickOptions(1));
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(server.requests, 2);
        QCOMPARE(server.resumes.size(), 2);
        QCOMPARE(server.resumes.at(1).offset, half);
        QCOMPARE(server.resumes.at(1).validator, QByteArrayLiteral("\"client-v1\""));
        QCOMPARE(readFile(temp.filePath("client.jar")), content);
        QVERIFY(!QFileInfo::exists(temp.filePath("client.jar.part")));
        QVERIFY(!QFileInfo::exists(temp.filePath("client.jar.part.meta")));
    }

    // 重新打开启动器时 .part 与标识都还在、来源内容未变：从断点继续，不重下已收到部分。
    void resumesFromPersistedPartWithMatchingValidator()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto content = contentFor(QStringLiteral("library.jar"));
        const auto item = itemFor(QStringLiteral("library.jar"), content);
        const auto key = item.url.path();
        server.files.insert(key, content);
        server.etags.insert(key, QByteArrayLiteral("\"v1\""));
        const qint64 half = content.size() / 2;
        writeFile(temp.filePath("library.jar.part"), content.left(half));
        writeResumeMeta(temp.filePath("library.jar"), QByteArrayLiteral("\"v1\""),
                        content.size());
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(server.requests, 1);
        QCOMPARE(server.resumes.first().offset, half);
        QCOMPARE(server.resumes.first().validator, QByteArrayLiteral("\"v1\""));
        QCOMPARE(readFile(temp.filePath("library.jar")), content);
        QVERIFY(!QFileInfo::exists(temp.filePath("library.jar.part")));
        QVERIFY(!QFileInfo::exists(temp.filePath("library.jar.part.meta")));
        // 再次打开启动器：已通过校验的文件直接复用，不再请求来源。
        const auto again = downloadFiles({item}, temp.path(), server.fetch(),
                                         DownloadSource::Official);
        QVERIFY(again.ok());
        QCOMPARE(again.reused, 1);
        QCOMPARE(server.requests, 1);
    }

    // 来源内容已变化、对 If-Range 返回完整内容：只重新取得受影响文件，其他文件保持原样。
    void refetchesOnlyChangedFileWhenValidatorMismatches()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto newContent = contentFor(QStringLiteral("changed.jar")) + QByteArray("v2");
        const auto item = itemFor(QStringLiteral("changed.jar"), newContent);
        const auto key = item.url.path();
        server.files.insert(key, newContent);
        server.etags.insert(key, QByteArrayLiteral("\"v2\""));
        const auto untouched = contentFor(QStringLiteral("untouched.jar"));
        const auto untouchedItem = itemFor(QStringLiteral("untouched.jar"), untouched);
        server.files.insert(untouchedItem.url.path(), untouched);
        writeFile(temp.filePath("untouched.jar"), untouched);
        // 上次留下的断点是旧内容的前半段；来源已换成新内容。
        const auto oldContent = contentFor(QStringLiteral("changed.jar"));
        writeFile(temp.filePath("changed.jar.part"), oldContent.left(oldContent.size() / 2));
        writeResumeMeta(temp.filePath("changed.jar"), QByteArrayLiteral("\"v1\""),
                        oldContent.size());
        const auto result = downloadFiles({item, untouchedItem}, temp.path(), server.fetch(),
                                          DownloadSource::Official);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(result.downloaded, 1);
        QCOMPARE(result.reused, 1);
        QCOMPARE(server.requests, 1);
        QCOMPARE(server.resumes.first().offset, oldContent.size() / 2);
        QCOMPARE(readFile(temp.filePath("changed.jar")), newContent);
        QCOMPARE(readFile(temp.filePath("untouched.jar")), untouched);
        QVERIFY(!QFileInfo::exists(temp.filePath("changed.jar.part")));
    }

    // 不守约的来源即使返回 206 并带上新标识，也不能把新旧内容拼起来。
    void restartsWhenChangedSuffixStillLooksPartial()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        server.returnChangedSuffix = true;
        const auto newContent = contentFor(QStringLiteral("changed.jar")) + QByteArray("v2");
        const auto item = itemFor(QStringLiteral("changed.jar"), newContent);
        const auto key = item.url.path();
        server.files.insert(key, newContent);
        server.etags.insert(key, QByteArrayLiteral("\"v2\""));
        const auto oldContent = contentFor(QStringLiteral("changed.jar"));
        writeFile(temp.filePath("changed.jar.part"), oldContent.left(oldContent.size() / 2));
        writeResumeMeta(temp.filePath("changed.jar"), QByteArrayLiteral("\"v1\""),
                        oldContent.size());
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, quickOptions(1));
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(server.resumes.size(), 2);
        QCOMPARE(server.resumes.at(0).offset, oldContent.size() / 2);
        QCOMPARE(server.resumes.at(1).offset, 0LL);
        QCOMPARE(readFile(temp.filePath("changed.jar")), newContent);
        QVERIFY(!QFileInfo::exists(temp.filePath("changed.jar.part")));
    }

    // 来源不执行 Range（200 完整内容）：从头写入，不能把完整内容追加到断点后面。
    void restartsWholeFileWhenSourceIgnoresRange()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        server.supportsRanges = false;
        const auto content = contentFor(QStringLiteral("norange.jar"));
        const auto item = itemFor(QStringLiteral("norange.jar"), content);
        const auto key = item.url.path();
        server.files.insert(key, content);
        server.etags.insert(key, QByteArrayLiteral("\"v1\""));
        writeFile(temp.filePath("norange.jar.part"), content.left(10));
        writeResumeMeta(temp.filePath("norange.jar"), QByteArrayLiteral("\"v1\""),
                        content.size());
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(server.requests, 1);
        QCOMPARE(server.resumes.first().offset, 10LL);
        QCOMPARE(readFile(temp.filePath("norange.jar")), content);
        QVERIFY(!QFileInfo::exists(temp.filePath("norange.jar.part")));
    }

    // 没有内容标识（清单没有 SHA1、来源也没有 ETag）的断点不可信：重新取得该文件。
    void restartsStalePartWithoutContentIdentity()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto content = contentFor(QStringLiteral("anon.bin"));
        DownloadItem item = itemFor(QStringLiteral("anon.bin"), content);
        item.sha1.clear();
        const auto key = item.url.path();
        server.files.insert(key, content);
        writeFile(temp.filePath("anon.bin.part"), QByteArray(content.size() / 2, '!'));
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(server.resumes.first().offset, 0LL);
        QCOMPARE(readFile(temp.filePath("anon.bin")), content);
    }

    // 上次在「旧目标已挪开、新内容尚未生效」之间中断：未完成内容通过校验时直接生效。
    void completesActivationInterruptedBeforeReplace()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto content = contentFor(QStringLiteral("client.jar"));
        const auto item = itemFor(QStringLiteral("client.jar"), content);
        server.files.insert(item.url.path(), content);
        const auto oldContent = QByteArray("previous version of client");
        writeFile(temp.filePath("client.jar.old"), oldContent);
        writeFile(temp.filePath("client.jar.part"), content);
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(result.recovered, 1);
        QVERIFY(result.files.first().recovered);
        QCOMPARE(server.requests, 0);
        QCOMPARE(readFile(temp.filePath("client.jar")), content);
        QVERIFY(!QFileInfo::exists(temp.filePath("client.jar.part")));
        QVERIFY(!QFileInfo::exists(temp.filePath("client.jar.old")));
    }

    // 目标缺失但上次可用的文件已挪成 .old：恢复它，不把可用文件丢掉。
    void restoresLastUsableFileWhenTargetIsMissing()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto content = contentFor(QStringLiteral("library.jar"));
        const auto item = itemFor(QStringLiteral("library.jar"), content);
        server.files.insert(item.url.path(), content);
        writeFile(temp.filePath("library.jar.old"), content);
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(result.recovered, 1);
        QCOMPARE(server.requests, 0);
        QCOMPARE(readFile(temp.filePath("library.jar")), content);
        QVERIFY(!QFileInfo::exists(temp.filePath("library.jar.old")));
    }

    // 生效完成后遗留的备份被清理，其他文件保持原样。
    void cleansStaleBackupAfterCompletedActivation()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto content = contentFor(QStringLiteral("asset"));
        const auto item = itemFor(QStringLiteral("asset"), content);
        server.files.insert(item.url.path(), content);
        writeFile(temp.filePath("asset"), content);
        writeFile(temp.filePath("asset.old"), QByteArray("stale backup"));
        writeFile(temp.filePath("unrelated.dat"), QByteArray("keep me"));
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(result.reused, 1);
        QCOMPARE(server.requests, 0);
        QCOMPARE(readFile(temp.filePath("asset")), content);
        QCOMPARE(readFile(temp.filePath("unrelated.dat")), QByteArray("keep me"));
        QVERIFY(!QFileInfo::exists(temp.filePath("asset.old")));
    }

    // 生效失败时不能破坏原目标；已校验内容保留，修复后不再联网即可生效。
    void keepsTargetAndValidatedContentWhenActivationFails()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeServer server;
        const auto content = contentFor(QStringLiteral("protected.jar"));
        const auto item = itemFor(QStringLiteral("protected.jar"), content);
        server.files.insert(item.url.path(), content);
        const auto oldContent = QByteArray("previous protected content");
        writeFile(temp.filePath("protected.jar"), oldContent);
        // 用非空目录占住 .old：既无法清理，也无法把目标改名过去，生效必然失败。
        QDir().mkpath(temp.filePath("protected.jar.old/blocker"));
        writeFile(temp.filePath("protected.jar.old/blocker/x"), QByteArray("x"));
        const auto failed = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, quickOptions(1));
        QVERIFY(!failed.ok());
        QCOMPARE(failed.files.first().failureKind, DownloadFailureKind::Io);
        QCOMPARE(readFile(temp.filePath("protected.jar")), oldContent);
        QVERIFY(QFileInfo(temp.filePath("protected.jar.part")).isFile());
        QCOMPARE(server.requests, 1);
        // 清掉阻断项后重试：复用已校验的 .part，不再联网。
        QDir(temp.filePath("protected.jar.old")).removeRecursively();
        const auto retried = downloadFiles({item}, temp.path(), server.fetch(),
                                           DownloadSource::Official);
        QVERIFY2(retried.ok(), qPrintable(retried.failures.join('\n')));
        QCOMPARE(server.requests, 1);
        QCOMPARE(readFile(temp.filePath("protected.jar")), content);
        QVERIFY(!QFileInfo::exists(temp.filePath("protected.jar.part")));
        QVERIFY(!QFileInfo::exists(temp.filePath("protected.jar.old")));
    }
    // 锁定官方源时缺一个文件：该项暂停并列出可执行的恢复选择，
    // 独立文件继续下载，且未向未授权的 BMCLAPI 发出任何请求。
    void lockedMissingFilePausesWhileIndependentFilesContinue()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        SwitchServer server;
        const auto missingContent = contentFor(QStringLiteral("only-mirror"));
        const auto missing = itemFor(QStringLiteral("only-mirror.jar"), missingContent);
        const auto independentContent = contentFor(QStringLiteral("independent"));
        const auto independent = itemFor(QStringLiteral("independent.jar"), independentContent);
        const auto mirrorUrl = sourceUrl(missing.url, DownloadSource::BmclApi).toString();
        server.bodies.insert(mirrorUrl, missingContent);
        server.bodies.insert(independent.url.toString(), independentContent);
        auto options = quickOptions(0);
        options.allowSourceSwitch = false;

        const auto result = downloadFiles({missing, independent}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, options);
        QVERIFY(!result.ok());
        QCOMPARE(result.paused, 1);
        QCOMPARE(result.downloaded, 1);
        QCOMPARE(result.failed, 1);
        QVERIFY(!server.requested.contains(mirrorUrl));
        QCOMPARE(server.attempts.value(mirrorUrl), 0);
        QVERIFY(QFileInfo::exists(temp.filePath("independent.jar")));
        QCOMPARE(readFile(temp.filePath("independent.jar")), independentContent);
        QVERIFY(!QFileInfo::exists(temp.filePath("only-mirror.jar")));

        const auto &paused = result.files.first();
        QVERIFY(paused.paused);
        QCOMPARE(paused.relativePath, QStringLiteral("only-mirror.jar"));
        QCOMPARE(paused.failureKind, DownloadFailureKind::Missing);
        QVERIFY(paused.recoveryOptions.contains(DownloadRecovery::Retry));
        QVERIFY(paused.recoveryOptions.contains(DownloadRecovery::LocalFile));
        QVERIFY(paused.recoveryOptions.contains(DownloadRecovery::OtherSource));
        QVERIFY2(paused.recoveryHint.contains(QStringLiteral("重试")), qPrintable(paused.recoveryHint));
        QVERIFY(!result.pauseSummary().isEmpty());
        QVERIFY(result.pauseSummary().contains(QStringLiteral("only-mirror.jar")));
    }

    // 锁定 BMCLAPI 时，日志配置这类 BMCLAPI 未镜像的内容不向任何来源发请求；
    // 暂停项给出「仅为该文件临时改用官方源」与本地补件的选择。
    void lockedMirrorCategoryGapPausesWithoutRequests()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        SwitchServer server;
        const auto content = contentFor(QStringLiteral("client-1.12.xml"));
        const auto item = itemFor(QStringLiteral("assets/log_configs/client-1.12.xml"), content,
                                  QStringLiteral("日志配置"));
        auto options = quickOptions(0);
        options.allowSourceSwitch = false;
        const auto result = downloadFiles({item}, temp.path(), server.fetch(),
                                          DownloadSource::BmclApi, {}, options);
        QVERIFY(!result.ok());
        QCOMPARE(server.requested.size(), 0);
        const auto &paused = result.files.first();
        QVERIFY(paused.paused);
        QVERIFY(paused.failure.contains(QStringLiteral("BMCLAPI")));
        QVERIFY(paused.failure.contains(QStringLiteral("日志配置")));
        QVERIFY(paused.recoveryOptions.contains(DownloadRecovery::LocalFile));
        QVERIFY(paused.recoveryOptions.contains(DownloadRecovery::OtherSource));
        QVERIFY(paused.recoveryHint.contains(QStringLiteral("官方源")));
    }

    // 本地补件必须通过清单 SHA1/大小校验：错误的文件被拒绝且不发请求，
    // 重新选择正确文件后补齐目标。
    void verifiedLocalFileFillsPausedTargetAndWrongFileIsRejected()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        SwitchServer server;
        const auto content = contentFor(QStringLiteral("local-supply"));
        const auto item = itemFor(QStringLiteral("local-supply.jar"), content);
        const auto wrong = QByteArray(content.size(), 'q');
        const auto wrongPath = temp.filePath("wrong.bin");
        writeFile(wrongPath, wrong);
        const auto goodPath = temp.filePath("good.bin");
        writeFile(goodPath, content);
        auto options = quickOptions(0);
        options.allowSourceSwitch = false;
        options.recoveries.insert(item.relativePath,
                                  DownloadItemRecovery{false, wrongPath});

        const auto rejected = downloadFiles({item}, temp.path(), server.fetch(),
                                            DownloadSource::Official, {}, options);
        QVERIFY(!rejected.ok());
        QCOMPARE(rejected.paused, 1);
        QCOMPARE(rejected.files.first().failureKind, DownloadFailureKind::Checksum);
        QVERIFY(rejected.files.first().failure.contains(QStringLiteral("SHA1")));
        QVERIFY(rejected.files.first().recoveryOptions.contains(DownloadRecovery::LocalFile));
        QCOMPARE(server.requested.size(), 0);
        QVERIFY(!QFileInfo::exists(temp.filePath("local-supply.jar")));
        QVERIFY(!QFileInfo::exists(temp.filePath("local-supply.jar.part")));

        // 重新选择正确文件：只核对内容并发布，不向来源发起请求。
        options.recoveries.insert(item.relativePath,
                                  DownloadItemRecovery{false, goodPath});
        const auto supplied = downloadFiles({item}, temp.path(), server.fetch(),
                                            DownloadSource::Official, {}, options);
        QVERIFY2(supplied.ok(), qPrintable(supplied.failures.join('\n')));
        QCOMPARE(supplied.local, 1);
        QCOMPARE(supplied.paused, 0);
        QVERIFY(supplied.files.first().local);
        QCOMPARE(readFile(temp.filePath("local-supply.jar")), content);
        QCOMPARE(server.requested.size(), 0);
        QVERIFY(supplied.sourceSummary().contains(QStringLiteral("本地补件")));
    }

    // 仅为选中文件授权临时换源：其他文件仍只用锁定来源，
    // 之后的新任务也继续遵守锁定。
    void otherSourceOverrideAppliesOnlyToSelectedFile()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        SwitchServer server;
        const auto selectedContent = contentFor(QStringLiteral("selected"));
        const auto selected = itemFor(QStringLiteral("selected.jar"), selectedContent);
        const auto independentContent = contentFor(QStringLiteral("independent"));
        const auto independent = itemFor(QStringLiteral("independent.jar"), independentContent);
        const auto mirrorUrl = sourceUrl(selected.url, DownloadSource::BmclApi).toString();
        server.bodies.insert(mirrorUrl, selectedContent);
        server.bodies.insert(independent.url.toString(), independentContent);
        auto options = quickOptions(0);
        options.allowSourceSwitch = false;
        options.recoveries.insert(selected.relativePath, DownloadItemRecovery{true, {}});

        const auto result = downloadFiles({selected, independent}, temp.path(), server.fetch(),
                                          DownloadSource::Official, {}, options);
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(result.downloaded, 2);
        QCOMPARE(result.switched, 1);
        QCOMPARE(server.attempts.value(mirrorUrl), 1);
        QCOMPARE(result.files.at(0).source, DownloadSource::BmclApi);
        QVERIFY(result.files.at(0).switched);
        QCOMPARE(result.files.at(0).resolvedUrl, mirrorUrl);
        QCOMPARE(result.files.at(1).source, DownloadSource::Official);
        QVERIFY(!result.files.at(1).switched);

        // 之后的任务没有该授权：新缺项暂停，不向 BMCLAPI 请求。
        QTemporaryDir laterTemp;
        QVERIFY(laterTemp.isValid());
        const auto laterContent = contentFor(QStringLiteral("later"));
        const auto later = itemFor(QStringLiteral("later.jar"), laterContent);
        const auto laterMirror = sourceUrl(later.url, DownloadSource::BmclApi).toString();
        server.bodies.insert(laterMirror, laterContent);
        auto lockedOptions = quickOptions(0);
        lockedOptions.allowSourceSwitch = false;
        const auto laterResult = downloadFiles({later}, laterTemp.path(), server.fetch(),
                                               DownloadSource::Official, {}, lockedOptions);
        QVERIFY(!laterResult.ok());
        QCOMPARE(laterResult.paused, 1);
        QVERIFY(!server.requested.contains(laterMirror));
    }

    void sourcePolicyNamesKeysAndParsing()
    {
        DownloadSourceMode mode = DownloadSourceMode::Auto;
        QVERIFY(parseDownloadSourceMode(QStringLiteral("auto"), &mode));
        QCOMPARE(mode, DownloadSourceMode::Auto);
        QVERIFY(parseDownloadSourceMode(QStringLiteral("official-only"), &mode));
        QCOMPARE(mode, DownloadSourceMode::OfficialOnly);
        QVERIFY(parseDownloadSourceMode(QStringLiteral("bmclapi"), &mode));
        QCOMPARE(mode, DownloadSourceMode::BmclApiOnly);
        QVERIFY(!parseDownloadSourceMode(QStringLiteral("both"), &mode));

        const auto automatic = DownloadSourcePolicy::automatic(DownloadSource::BmclApi);
        QVERIFY(!automatic.locked());
        QVERIFY(automatic.allowsSourceSwitch());
        QVERIFY(automatic.allows(DownloadSource::Official));
        QCOMPARE(automatic.key(), QStringLiteral("auto"));
        QVERIFY(automatic.name().contains(QStringLiteral("BMCLAPI")));

        const auto officialOnly = DownloadSourcePolicy::locked(DownloadSource::Official);
        QVERIFY(officialOnly.locked());
        QVERIFY(!officialOnly.allowsSourceSwitch());
        QVERIFY(officialOnly.allows(DownloadSource::Official));
        QVERIFY(!officialOnly.allows(DownloadSource::BmclApi));
        QCOMPARE(officialOnly.key(), QStringLiteral("official-only"));
        QCOMPARE(officialOnly.name(), QStringLiteral("仅官方源"));

        const auto mirrorOnly = DownloadSourcePolicy::locked(DownloadSource::BmclApi);
        QCOMPARE(mirrorOnly.key(), QStringLiteral("bmclapi-only"));
        QCOMPARE(mirrorOnly.preferred, DownloadSource::BmclApi);
        QCOMPARE(mirrorOnly.name(), QStringLiteral("仅 BMCLAPI"));

        // 保留旧的首选来源写法：隐含为自动模式。
        const DownloadSourcePolicy preferred(DownloadSource::BmclApi);
        QVERIFY(!preferred.locked());
        QCOMPARE(preferred.preferred, DownloadSource::BmclApi);
    }

    void sourcePreferencePersistsAndFallsBackFromDamage()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto file = temp.filePath("source.json");
        {
            SourcePreferenceStore store(file);
            QCOMPARE(store.mode(), DownloadSourceMode::Auto);
            QVERIFY(store.save(DownloadSourceMode::BmclApiOnly));
            QCOMPARE(store.mode(), DownloadSourceMode::BmclApiOnly);
        }
        {
            // 重启后沿用选择，并把模式合成为锁定 BMCLAPI 的策略。
            SourcePreferenceStore store(file);
            QCOMPARE(store.mode(), DownloadSourceMode::BmclApiOnly);
            const auto policy = store.policy(DownloadSource::Official);
            QVERIFY(policy.locked());
            QCOMPARE(policy.preferred, DownloadSource::BmclApi);
        }
        {
            SourcePreferenceStore store(file);
            QVERIFY(store.save(DownloadSourceMode::OfficialOnly));
        }
        {
            SourcePreferenceStore store(file);
            QCOMPARE(store.mode(), DownloadSourceMode::OfficialOnly);
            QCOMPARE(store.policy(DownloadSource::BmclApi).preferred,
                     DownloadSource::Official);
        }
        // 损坏或未知内容回落到自动模式，不阻止启动。
        writeFile(file, "{\"schema\":1,\"mode\":\"both\"}");
        SourcePreferenceStore damaged(file);
        QCOMPARE(damaged.mode(), DownloadSourceMode::Auto);
        writeFile(file, "not json");
        SourcePreferenceStore broken(file);
        QCOMPARE(broken.mode(), DownloadSourceMode::Auto);
    }

    void streamingErrorBodyDoesNotCorruptPartResume()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString previousXdg = qEnvironmentVariable("XDG_CONFIG_HOME");
        qputenv("XDG_CONFIG_HOME", temp.filePath("xdg").toUtf8());
        const auto restoreXdg = qScopeGuard([&] {
            if (!previousXdg.isEmpty())
                qputenv("XDG_CONFIG_HOME", previousXdg.toUtf8());
            else
                qunsetenv("XDG_CONFIG_HOME");
        });

        QByteArray content;
        for (int i = 0; i < 4096; ++i) content.append(char('a' + (i % 26)));
        const qint64 prefix = 512;
        const QByteArray errorBody =
            QByteArray("429 Too Many Requests: rate limit exceeded\n").repeated(6);
        ScriptedHttpServer server;
        QVERIFY(server.listen());
        server.script = {
            {"HTTP/1.1 429 Too Many Requests\r\n",
             "Content-Type: text/plain\r\nContent-Length: "
                 + QByteArray::number(errorBody.size()) + "\r\nConnection: close\r\n",
             errorBody},
            {"HTTP/1.1 206 Partial Content\r\n",
             "Content-Range: bytes " + QByteArray::number(prefix) + "-"
                 + QByteArray::number(content.size() - 1) + "/"
                 + QByteArray::number(content.size()) + "\r\nETag: \"v1\"\r\nContent-Length: "
                 + QByteArray::number(content.size() - prefix) + "\r\nConnection: close\r\n",
             content.mid(static_cast<int>(prefix))},
        };
        DownloadItem item = itemFor("resume.bin", content, "日志配置");
        item.url = server.url("/resume.bin");
        const QString partPath = temp.filePath(item.relativePath + ".part");
        writeFile(partPath, content.left(static_cast<int>(prefix)));
        writeResumeMeta(temp.filePath(item.relativePath), "\"v1\"", content.size());

        DownloadOptions options = quickOptions(1);
        options.chunked = false;
        QFuture<DownloadResult> future = QtConcurrent::run([&] {
            return downloadFiles({item}, temp.path(), httpDownloadFetch(),
                                 DownloadSource::Official, {}, options);
        });
        QFutureWatcher<DownloadResult> watcher;
        QEventLoop loop;
        QObject::connect(&watcher, &QFutureWatcher<DownloadResult>::finished, &loop,
                         &QEventLoop::quit);
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        timeout.start(20000);
        watcher.setFuture(future);
        loop.exec();
        QVERIFY(watcher.isFinished());
        const auto result = future.result();
        QVERIFY2(result.ok(), qPrintable(result.failures.join('\n')));
        QCOMPARE(server.count(), 2);
        // 429 的错误正文不能写入 .part，也不能推进 .part.meta 的断点。
        QVERIFY(server.lastRequest().contains(
            "Range: bytes=" + QByteArray::number(prefix) + "-"));
        QCOMPARE(readFile(temp.filePath(item.relativePath)), content);
        QVERIFY(!QFileInfo::exists(partPath));
        QVERIFY(!QFileInfo::exists(temp.filePath(item.relativePath + ".part.meta")));
    }
};

QTEST_MAIN(TestDownload)
#include "tst_download.moc"
