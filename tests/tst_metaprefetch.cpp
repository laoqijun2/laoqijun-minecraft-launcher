#include "download.h"

#include <QMutex>
#include <QMutexLocker>
#include <QStringList>
#include <QTest>
#include <QThread>
#include <QUrl>
#include <QWaitCondition>
#include <atomic>

namespace {

MetadataPrefetchItem itemFor(const QString &url, const QString &category,
                             bool allowOtherSource = false)
{
    MetadataPrefetchItem item;
    item.official = QUrl(url);
    item.category = category;
    item.allowOtherSource = allowOtherSource;
    return item;
}

const QString kManifestUrl = QStringLiteral(
    "https://launchermeta.mojang.com/mc/game/version_manifest_v2.json");
const QString kVersionUrl = QStringLiteral(
    "https://piston-meta.mojang.com/v1/packages/aaaa/1.20.1.json");
const QString kIndexUrl = QStringLiteral(
    "https://piston-meta.mojang.com/v1/packages/bbbb/1.20.json");
const QString kJavaUrl = QStringLiteral(
    "https://launchermeta.mojang.com/v1/products/java-runtime/all.json");
const QString kLogConfigUrl = QStringLiteral(
    "https://piston-data.mojang.com/v1/objects/cccc/client-1.12.xml");

} // namespace

class TestMetaPrefetch : public QObject
{
    Q_OBJECT

private slots:
    // 并行预取相互独立的元数据，并保持输入顺序。
    void parallelPrefetchRunsConcurrently()
    {
        QVector<MetadataPrefetchItem> items{
            itemFor(kManifestUrl, QStringLiteral("版本清单")),
            itemFor(kVersionUrl, QStringLiteral("版本描述")),
            itemFor(kIndexUrl, QStringLiteral("资源索引")),
            itemFor(kJavaUrl, QStringLiteral("Java 运行时清单")),
        };
        QMutex mutex;
        QWaitCondition condition;
        int active = 0;
        int peak = 0;
        bool release = false;
        QStringList seen;
        const DownloadJsonFetch fetch = [&](const QUrl &url, QByteArray *body, QString *) {
            QMutexLocker lock(&mutex);
            seen << url.toString();
            ++active;
            peak = qMax(peak, active);
            if (!release) {
                // 串行实现只会有一个调用进入，短暂等待后自行放行，避免测试挂死。
                condition.wait(&mutex, 350);
                release = true;
                condition.wakeAll();
            }
            --active;
            *body = "body:" + url.toString().toUtf8();
            return true;
        };
        MetadataPrefetchOptions options;
        options.concurrency = 4;
        options.retries = 0;
        const auto result = downloadMetadataBatch(items, DownloadSourcePolicy::automatic(), fetch,
                                                  options);
        QVERIFY(result.ok());
        QCOMPARE(result.items.size(), items.size());
        QVERIFY2(peak >= 2, "independent metadata requests should overlap");
        for (int index = 0; index < items.size(); ++index) {
            QVERIFY(result.items.at(index).ok);
            QCOMPARE(result.items.at(index).category, items.at(index).category);
            QCOMPARE(result.items.at(index).body,
                     QByteArray("body:") + items.at(index).official.toString().toUtf8());
        }
        QCOMPARE(seen.size(), items.size());
    }

    // 并发上限必须生效，不因为元数据数量增长而无限制发出请求。
    void boundedConcurrencyIsRespected()
    {
        QVector<MetadataPrefetchItem> items;
        for (int index = 0; index < 6; ++index) {
            items.append(itemFor(kManifestUrl + QString::number(index),
                                 QStringLiteral("版本清单")));
        }
        std::atomic<int> active{0};
        std::atomic<int> peak{0};
        std::atomic<int> calls{0};
        const DownloadJsonFetch fetch = [&](const QUrl &url, QByteArray *body, QString *) {
            calls.fetch_add(1);
            const int current = ++active;
            int observed = peak.load();
            while (current > observed && !peak.compare_exchange_weak(observed, current))
                ;
            QThread::msleep(20);
            --active;
            *body = url.toString().toUtf8();
            return true;
        };
        MetadataPrefetchOptions options;
        options.concurrency = 2;
        options.retries = 0;
        const auto result = downloadMetadataBatch(items, DownloadSourcePolicy::automatic(), fetch,
                                                  options);
        QVERIFY(result.ok());
        QCOMPARE(calls.load(), 6);
        QVERIFY2(peak.load() <= 2, "worker count must not exceed concurrency");
        QVERIFY2(peak.load() == 2, "requests should actually run in parallel");
    }

    // 429 与 5xx 等瞬时错误在同一来源上重试；404 等缺项不重试。
    void retriesTransientErrorsButNotMissing()
    {
        std::atomic<int> attempts{0};
        const DownloadJsonFetch transientFetch = [&](const QUrl &, QByteArray *body, QString *error) {
            const int attempt = ++attempts;
            if (attempt == 1) {
                *error = QStringLiteral("HTTP 429：Too Many Requests");
                return false;
            }
            if (attempt == 2) {
                *error = QStringLiteral("HTTP 503：Service Unavailable");
                return false;
            }
            *body = "recovered";
            return true;
        };
        MetadataPrefetchOptions options;
        options.concurrency = 1;
        options.retries = 2;
        options.retryDelayMs = 0;
        options.rateLimitDelayMs = 0;
        const auto ok = downloadMetadataBatch(
            {itemFor(kManifestUrl, QStringLiteral("版本清单"))},
            DownloadSourcePolicy::locked(DownloadSource::Official), transientFetch, options);
        QVERIFY(ok.ok());
        QCOMPARE(ok.items.first().body, QByteArray("recovered"));
        QCOMPARE(attempts.load(), 3);

        attempts = 0;
        const DownloadJsonFetch missingFetch = [&](const QUrl &, QByteArray *, QString *error) {
            ++attempts;
            *error = QStringLiteral("HTTP 404：Not Found");
            return false;
        };
        const auto missing = downloadMetadataBatch(
            {itemFor(kManifestUrl, QStringLiteral("版本清单"))},
            DownloadSourcePolicy::locked(DownloadSource::Official), missingFetch, options);
        QVERIFY(!missing.ok());
        QCOMPARE(attempts.load(), 1);
        QVERIFY(missing.items.first().gated);
    }

    // 锁定来源语义：不向未授权来源发请求，缺项带可执行的恢复动作；
    // 单项授权仅影响该项，不改变其他项的锁定。
    void lockedSourceGatingAndPerItemAuthorization()
    {
        std::atomic<int> calls{0};
        QStringList requested;
        QMutex mutex;
        const DownloadJsonFetch record = [&](const QUrl &url, QByteArray *body, QString *error) {
            QMutexLocker lock(&mutex);
            ++calls;
            requested << url.toString();
            if (url.toString() == sourceUrl(QUrl(kVersionUrl), DownloadSource::BmclApi).toString()) {
                *body = "mirror-version";
                return true;
            }
            *error = QStringLiteral("HTTP 404：Not Found");
            return false;
        };
        MetadataPrefetchOptions options;
        options.concurrency = 2;
        options.retries = 0;

        // 锁定 BMCLAPI 而该类别未镜像：一个请求也不发，直接 gated。
        const auto unsupported = downloadMetadataBatch(
            {itemFor(kLogConfigUrl, QStringLiteral("日志配置"))},
            DownloadSourcePolicy::locked(DownloadSource::BmclApi), record, options);
        QVERIFY(!unsupported.ok());
        QVERIFY(unsupported.items.first().gated);
        QCOMPARE(calls.load(), 0);
        QVERIFY(unsupported.items.first().recovery.join(QStringLiteral("、"))
                    .contains(QStringLiteral("临时改用")));

        // 锁定官方源失败时也不请求 BMCLAPI，且给出恢复动作。
        calls = 0;
        requested.clear();
        const auto gated = downloadMetadataBatch(
            {itemFor(kVersionUrl, QStringLiteral("版本描述"))},
            DownloadSourcePolicy::locked(DownloadSource::Official), record, options);
        QVERIFY(!gated.ok());
        QVERIFY(gated.items.first().gated);
        QCOMPARE(calls.load(), 1);
        QCOMPARE(requested, QStringList{kVersionUrl});
        QVERIFY(gated.items.first().recovery.contains(QStringLiteral("重试")));

        // 仅为第一项授权临时换源：只有它请求镜像，第二项仍保持锁定。
        calls = 0;
        requested.clear();
        const auto mixed = downloadMetadataBatch(
            {itemFor(kVersionUrl, QStringLiteral("版本描述"), true),
             itemFor(kIndexUrl, QStringLiteral("资源索引"))},
            DownloadSourcePolicy::locked(DownloadSource::Official), record, options);
        QVERIFY(!mixed.ok());
        QCOMPARE(mixed.items.size(), 2);
        QVERIFY(mixed.items.at(0).ok);
        QVERIFY(mixed.items.at(0).switched);
        QCOMPARE(mixed.items.at(0).source, DownloadSource::BmclApi);
        QCOMPARE(mixed.items.at(0).body, QByteArray("mirror-version"));
        QVERIFY(!mixed.items.at(1).ok);
        QVERIFY(mixed.items.at(1).gated);
        QCOMPARE(calls.load(), 3);
        const auto authorizedMirror =
            sourceUrl(QUrl(kVersionUrl), DownloadSource::BmclApi).toString();
        for (const auto &url : requested)
            QVERIFY(!url.contains(QStringLiteral("bmclapi")) || url == authorizedMirror);
    }

    // 按输入类别顺序返回，逐类遵守来源可用性（例如日志配置只由官方源提供）。
    void categoryOrderingAndSourceRules()
    {
        const auto mirrorManifest =
            sourceUrl(QUrl(kManifestUrl), DownloadSource::BmclApi).toString();
        const auto mirrorVersion =
            sourceUrl(QUrl(kVersionUrl), DownloadSource::BmclApi).toString();
        const auto mirrorIndex = sourceUrl(QUrl(kIndexUrl), DownloadSource::BmclApi).toString();
        const auto mirrorJava = sourceUrl(QUrl(kJavaUrl), DownloadSource::BmclApi).toString();
        QStringList requested;
        QMutex mutex;
        const DownloadJsonFetch fetch = [&](const QUrl &url, QByteArray *body, QString *error) {
            QMutexLocker lock(&mutex);
            requested << url.toString();
            const auto key = url.toString();
            if (key == mirrorManifest || key == mirrorJava || key == kVersionUrl
                || key == kIndexUrl || key == kLogConfigUrl) {
                *body = "ok:" + key.toUtf8();
                return true;
            }
            *error = QStringLiteral("HTTP 404：Not Found");
            return false;
        };
        const QVector<MetadataPrefetchItem> items{
            itemFor(kManifestUrl, QStringLiteral("版本清单")),
            itemFor(kVersionUrl, QStringLiteral("版本描述")),
            itemFor(kIndexUrl, QStringLiteral("资源索引")),
            itemFor(kJavaUrl, QStringLiteral("Java 运行时清单")),
            itemFor(kLogConfigUrl, QStringLiteral("日志配置")),
        };
        MetadataPrefetchOptions options;
        options.concurrency = 3;
        options.retries = 0;
        const auto result = downloadMetadataBatch(
            items, DownloadSourcePolicy::automatic(DownloadSource::BmclApi), fetch, options);
        QVERIFY(result.ok());
        QCOMPARE(result.items.size(), items.size());
        QCOMPARE(result.items.at(0).category, QStringLiteral("版本清单"));
        QCOMPARE(result.items.at(1).category, QStringLiteral("版本描述"));
        QCOMPARE(result.items.at(2).category, QStringLiteral("资源索引"));
        QCOMPARE(result.items.at(3).category, QStringLiteral("Java 运行时清单"));
        QCOMPARE(result.items.at(4).category, QStringLiteral("日志配置"));
        QCOMPARE(result.items.at(0).source, DownloadSource::BmclApi);
        QCOMPARE(result.items.at(1).source, DownloadSource::Official);
        QVERIFY(result.items.at(1).switched);
        QCOMPARE(result.items.at(1).attemptedUrl, kVersionUrl);
        QCOMPARE(result.items.at(2).source, DownloadSource::Official);
        QVERIFY(result.items.at(2).switched);
        QCOMPARE(result.items.at(2).attemptedUrl, kIndexUrl);
        QCOMPARE(result.items.at(3).source, DownloadSource::BmclApi);
        QCOMPARE(result.items.at(4).source, DownloadSource::Official);
        QVERIFY(requested.contains(mirrorVersion));
        QVERIFY(requested.contains(mirrorIndex));
        QVERIFY(!requested.contains(
            sourceUrl(QUrl(kLogConfigUrl), DownloadSource::BmclApi).toString()));
    }
};

QTEST_MAIN(TestMetaPrefetch)
#include "tst_metaprefetch.moc"
