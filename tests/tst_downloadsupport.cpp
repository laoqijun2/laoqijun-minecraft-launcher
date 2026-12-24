#include "downloadsupport.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryDir>
#include <QtTest>

namespace {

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

QString describeRanges(const QVector<ByteRange> &ranges)
{
    QStringList parts;
    for (const auto &range : ranges) {
        parts << QStringLiteral("[%1,%2)").arg(range.start).arg(range.end);
    }
    return parts.join(QLatin1Char(','));
}

void verifyRanges(const QVector<ByteRange> &actual, const QVector<ByteRange> &expected)
{
    if (actual.size() != expected.size() || describeRanges(actual) != describeRanges(expected)) {
        qDebug() << "实际区间:" << describeRanges(actual) << "期望区间:" << describeRanges(expected);
    }
    QCOMPARE(actual.size(), expected.size());
    for (int i = 0; i < expected.size(); ++i) {
        QCOMPARE(actual.at(i).start, expected.at(i).start);
        QCOMPARE(actual.at(i).end, expected.at(i).end);
    }
}

} // namespace

class DownloadSupportTests : public QObject
{
    Q_OBJECT

private slots:
    void init()
    {
        QFile::remove(launcherProxyConfigPath());
        QFile::remove(mirrorProbeCachePath());
    }

    void kioslavercDirectIgnoresSavedManualEntries()
    {
        const QString text = QStringLiteral(
            "[Proxy Settings]\n"
            "ProxyType=0\n"
            "httpProxy=http://127.0.0.1:7890\n"
            "httpsProxy=http://127.0.0.1:7890\n"
            "NoProxyFor=localhost,127.0.0.1\n");
        LauncherProxyConfig config;
        config.mode = LauncherProxyMode::Http;
        QVERIFY(!parseKdeProxySettings(text, &config));
    }

    void kioslavercManualHttpStripsPrefixAndIgnoresNoProxyFor()
    {
        const QString text = QStringLiteral(
            "[General]\n"
            "httpProxy=http://ignored.example.com:9999\n"
            "\n"
            "[Proxy Settings]\n"
            "ProxyType=1\n"
            "httpProxy=http://127.0.0.1:7890/\n"
            "httpsProxy=http://127.0.0.1:7890\n"
            "socksProxy=socks://127.0.0.1:1080\n"
            "NoProxyFor=localhost,127.0.0.1\n");
        LauncherProxyConfig config;
        QVERIFY(parseKdeProxySettings(text, &config));
        QCOMPARE(config.mode, LauncherProxyMode::Http);
        QCOMPARE(config.host, QStringLiteral("127.0.0.1"));
        QCOMPARE(config.port, 7890);
        QVERIFY(config.user.isEmpty());
        QVERIFY(config.密码.isEmpty());
        QVERIFY(config.configured());
    }

    void kioslavercManualSocksAndHttpsFallback()
    {
        const QString socks = QStringLiteral(
            "[Proxy Settings]\n"
            "ProxyType=1\n"
            "httpProxy=\n"
            "httpsProxy=\n"
            "socksProxy=socks5://proxy.example.org:1080/\n");
        LauncherProxyConfig config;
        QVERIFY(parseKdeProxySettings(socks, &config));
        QCOMPARE(config.mode, LauncherProxyMode::Socks5);
        QCOMPARE(config.host, QStringLiteral("proxy.example.org"));
        QCOMPARE(config.port, 1080);

        const QString httpsOnly = QStringLiteral(
            "[Proxy Settings]\n"
            "ProxyType=1\n"
            "httpProxy=\n"
            "httpsProxy=https://secure.example.org:8443\n"
            "NoProxyFor=localhost\n");
        QVERIFY(parseKdeProxySettings(httpsOnly, &config));
        QCOMPARE(config.mode, LauncherProxyMode::Http);
        QCOMPARE(config.host, QStringLiteral("secure.example.org"));
        QCOMPARE(config.port, 8443);
    }

    void kioslavercSystemAutoAndEmptyManual()
    {
        const QString autoMode = QStringLiteral(
            "[Proxy Settings]\n"
            "ProxyType=2\n"
            "httpProxy=http://127.0.0.1:7890\n");
        LauncherProxyConfig config;
        QVERIFY(!parseKdeProxySettings(autoMode, &config));

        const QString noProxy = QStringLiteral(
            "[Proxy Settings]\n"
            "ProxyType=1\n"
            "httpProxy=\n"
            "NoProxyFor=localhost\n");
        QVERIFY(!parseKdeProxySettings(noProxy, &config));

        const QString badPort = QStringLiteral(
            "[Proxy Settings]\n"
            "ProxyType=1\n"
            "httpProxy=http://127.0.0.1:notaport\n");
        QVERIFY(!parseKdeProxySettings(badPort, &config));

        const QString missingType = QStringLiteral(
            "[Proxy Settings]\n"
            "httpProxy=http://127.0.0.1:7890\n");
        QVERIFY(parseKdeProxySettings(missingType, &config));
        QCOMPARE(config.port, 7890);
        QVERIFY(!parseKdeProxySettings(autoMode, nullptr));
    }

    void proxyConfiguredAndNetworkProxy()
    {
        LauncherProxyConfig config;
        QCOMPARE(config.mode, LauncherProxyMode::System);
        QVERIFY(!config.configured());
        QCOMPARE(config.toNetworkProxy().type(), QNetworkProxy::DefaultProxy);

        config.mode = LauncherProxyMode::Direct;
        QVERIFY(!config.configured());
        QCOMPARE(config.toNetworkProxy().type(), QNetworkProxy::NoProxy);

        config.mode = LauncherProxyMode::Http;
        config.host = QStringLiteral("127.0.0.1");
        config.port = 0;
        QVERIFY(!config.configured());
        config.port = 7890;
        config.user = QStringLiteral("alice");
        config.密码 = QStringLiteral("SecretProxyValue123");
        QVERIFY(config.configured());
        const auto httpProxy = config.toNetworkProxy();
        QCOMPARE(httpProxy.type(), QNetworkProxy::HttpProxy);
        QCOMPARE(httpProxy.hostName(), QStringLiteral("127.0.0.1"));
        QCOMPARE(httpProxy.port(), 7890);
        QCOMPARE(httpProxy.user(), QStringLiteral("alice"));
        QCOMPARE(httpProxy.password(), QStringLiteral("SecretProxyValue123"));

        config.mode = LauncherProxyMode::Socks5;
        QVERIFY(config.configured());
        QCOMPARE(config.toNetworkProxy().type(), QNetworkProxy::Socks5Proxy);
        config.port = 70000;
        QVERIFY(!config.configured());
    }

    void proxyRedactionNeverIncludesPassword()
    {
        const QString secret = QStringLiteral("SuperSecretProxyToken_9876");
        LauncherProxyConfig config;
        config.user = QStringLiteral("bob");
        config.密码 = secret;
        config.host = QStringLiteral("proxy.example.org");
        config.port = 1080;

        config.mode = LauncherProxyMode::Http;
        const auto httpText = config.redactedDescription();
        QVERIFY(!httpText.contains(secret));
        QVERIFY(httpText.contains(QStringLiteral("HTTP 代理")));
        QVERIFY(httpText.contains(QStringLiteral("proxy.example.org:1080")));
        QVERIFY(httpText.contains(QStringLiteral("需认证")));

        config.mode = LauncherProxyMode::Socks5;
        const auto socksText = config.redactedDescription();
        QVERIFY(!socksText.contains(secret));
        QVERIFY(socksText.contains(QStringLiteral("SOCKS5 代理")));
        QVERIFY(socksText.contains(QStringLiteral("proxy.example.org:1080")));

        config.host.clear();
        config.mode = LauncherProxyMode::Http;
        QVERIFY(!config.redactedDescription().contains(secret));
        config.mode = LauncherProxyMode::System;
        QVERIFY(!config.redactedDescription().contains(secret));
        config.mode = LauncherProxyMode::Direct;
        QVERIFY(!config.redactedDescription().contains(secret));
    }

    void proxyJsonRoundTripAndCorruption()
    {
        LauncherProxyConfig config;
        config.mode = LauncherProxyMode::Socks5;
        config.host = QStringLiteral("127.0.0.1");
        config.port = 1080;
        config.user = QStringLiteral("alice");
        config.密码 = QStringLiteral("ProxySecret_42");
        QString error;
        QVERIFY(saveLauncherProxyConfig(config, &error));
        QVERIFY(error.isEmpty());
        QCOMPARE(QFileInfo(launcherProxyConfigPath()).absolutePath(),
                 QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
        QVERIFY(!readFile(launcherProxyConfigPath()).contains('\n'));

        const auto loaded = loadLauncherProxyConfig();
        QCOMPARE(loaded.mode, LauncherProxyMode::Socks5);
        QCOMPARE(loaded.host, QStringLiteral("127.0.0.1"));
        QCOMPARE(loaded.port, 1080);
        QCOMPARE(loaded.user, QStringLiteral("alice"));
        QCOMPARE(loaded.密码, QStringLiteral("ProxySecret_42"));

        writeFile(launcherProxyConfigPath(), "{broken json");
        QCOMPARE(loadLauncherProxyConfig().mode, LauncherProxyMode::System);

        writeFile(launcherProxyConfigPath(),
                  R"({"schema":1,"mode":"unknown","host":"x","port":1})");
        QCOMPARE(loadLauncherProxyConfig().mode, LauncherProxyMode::System);

        QFile::remove(launcherProxyConfigPath());
        QCOMPARE(loadLauncherProxyConfig().mode, LauncherProxyMode::System);
    }

    void applyLauncherProxyUpdatesManager()
    {
        QNetworkAccessManager manager;
        LauncherProxyConfig config;
        applyLauncherProxy(config, &manager);
        QCOMPARE(manager.proxy().type(), QNetworkProxy::DefaultProxy);

        config.mode = LauncherProxyMode::Direct;
        applyLauncherProxy(config, &manager);
        QCOMPARE(manager.proxy().type(), QNetworkProxy::NoProxy);

        config.mode = LauncherProxyMode::Http;
        config.host = QStringLiteral("127.0.0.1");
        config.port = 7890;
        applyLauncherProxy(config, &manager);
        QCOMPARE(manager.proxy().type(), QNetworkProxy::HttpProxy);
        QCOMPARE(manager.proxy().hostName(), QStringLiteral("127.0.0.1"));
        QCOMPARE(manager.proxy().port(), 7890);
        applyLauncherProxy(config, nullptr);
    }

    void mirrorProbeCacheOrderAndExpiry()
    {
        QVector<MirrorProbeResult> results;
        results.append({DownloadSource::Official, 120, true});
        results.append({DownloadSource::BmclApi, 40, true});
        QVERIFY(saveMirrorProbeCache(results));

        const auto loaded = loadMirrorProbeCache();
        QCOMPARE(loaded.size(), 2);
        QCOMPARE(loaded.first().source, DownloadSource::BmclApi);
        QCOMPARE(loaded.first().elapsedMs, 40);
        QVERIFY(loaded.first().ok);
        QCOMPARE(loaded.last().source, DownloadSource::Official);

        // 超过 30 分钟的缓存不应使用。
        QJsonObject stale = QJsonDocument::fromJson(readFile(mirrorProbeCachePath())).object();
        stale.insert(QStringLiteral("timestamp"),
                     QDateTime::currentMSecsSinceEpoch() - 31 * 60 * 1000LL);
        writeFile(mirrorProbeCachePath(), QJsonDocument(stale).toJson(QJsonDocument::Compact));
        QVERIFY(loadMirrorProbeCache().isEmpty());

        writeFile(mirrorProbeCachePath(), "not json");
        QVERIFY(loadMirrorProbeCache().isEmpty());
    }

    void mergeByteRangesCoalescesOverlappingAndAdjacent()
    {
        QVector<ByteRange> ranges{{300, 400}, {0, 100}, {90, 200}, {200, 250},
                                  {500, 500}, {700, 600}};
        mergeByteRanges(ranges, {600, 700});
        verifyRanges(ranges, {{0, 250}, {300, 400}, {600, 700}});
        mergeByteRanges(ranges, {250, 300});
        verifyRanges(ranges, {{0, 400}, {600, 700}});
        mergeByteRanges(ranges, {});
        verifyRanges(ranges, {{0, 400}, {600, 700}});
    }

    void pendingRangesWithGapsAreAligned()
    {
        const QVector<ByteRange> completed{{0, 100}, {300, 400}};
        const auto pending = pendingByteRanges(completed, 1000, 4);
        verifyRanges(pending, {{100, 250}, {250, 300}, {400, 500}, {500, 750}, {750, 1000}});
        QVERIFY(pendingByteRanges({{0, 1000}}, 1000, 4).isEmpty());
        QVERIFY(pendingByteRanges({}, -1, 4).isEmpty());
        verifyRanges(pendingByteRanges({}, 500, 0), {{0, 500}});
    }

    void schema1Compatibility()
    {
        const QString finalPath = QDir::temp().filePath(QStringLiteral("test-schema1.bin"));
        const QString metaPath = chunkMetaPathFor(finalPath);
        QCOMPARE(metaPath, finalPath + QStringLiteral(".part.meta"));
        const QJsonObject object{{QStringLiteral("schema"), 1},
                                 {QStringLiteral("validator"), QStringLiteral("\"etag-1\"")},
                                 {QStringLiteral("totalSize"), 4096}};
        writeFile(metaPath, QJsonDocument(object).toJson(QJsonDocument::Compact));

        ChunkMeta meta;
        QVERIFY(readChunkMeta(finalPath, &meta));
        QCOMPARE(meta.schema, 2);
        QCOMPARE(meta.validator, QByteArray("\"etag-1\""));
        QCOMPARE(meta.totalSize, qint64(4096));
        QVERIFY(meta.completed.isEmpty());  // [0,0)
        QVERIFY(!allRangesComplete(meta.completed, meta.totalSize));

        clearChunkMeta(finalPath);
        QVERIFY(!QFileInfo::exists(metaPath));
        QVERIFY(!readChunkMeta(finalPath, &meta));
    }

    void schema2RoundTrip()
    {
        const QString finalPath = QDir::temp().filePath(QStringLiteral("test-schema2.bin"));
        ChunkMeta meta;
        meta.validator = QByteArrayLiteral("W/\"v2\"");
        meta.totalSize = 1000;
        meta.completed = {{0, 100}, {90, 200}, {400, 500}};
        QVERIFY(saveChunkMeta(finalPath, meta));
        const auto body = readFile(chunkMetaPathFor(finalPath));
        QVERIFY(!body.contains('\n'));
        QCOMPARE(QJsonDocument::fromJson(body).object().value(QStringLiteral("schema")).toInt(), 2);

        ChunkMeta loaded;
        QVERIFY(readChunkMeta(finalPath, &loaded));
        QCOMPARE(loaded.schema, 2);
        QCOMPARE(loaded.validator, meta.validator);
        QCOMPARE(loaded.totalSize, meta.totalSize);
        verifyRanges(loaded.completed, {{0, 200}, {400, 500}});

        writeFile(chunkMetaPathFor(finalPath), R"({"schema":99})");
        QVERIFY(!readChunkMeta(finalPath, &loaded));
        QVERIFY(!readChunkMeta(finalPath, nullptr));
        clearChunkMeta(finalPath);
    }

    void allRangesCompleteChecksCoverage()
    {
        QVERIFY(allRangesComplete({{0, 1024}}, 1024));
        QVERIFY(allRangesComplete({{0, 600}, {500, 1024}}, 1024));
        QVERIFY(allRangesComplete({{0, 1024}, {2048, 3000}}, 1024));
        QVERIFY(!allRangesComplete({{0, 1000}}, 1024));
        QVERIFY(!allRangesComplete({{100, 1024}}, 1024));
        QVERIFY(!allRangesComplete({{0, 1024}}, -1));
        QVERIFY(allRangesComplete({}, 0));
    }

    void shiftCompletedRangesForRestartClearsRanges()
    {
        ChunkMeta meta;
        meta.validator = QByteArrayLiteral("\"etag\"");
        meta.totalSize = 2048;
        meta.completed = {{0, 512}, {1024, 2048}};
        QVERIFY(shiftCompletedRangesForRestart(&meta));
        QVERIFY(meta.completed.isEmpty());
        QCOMPARE(meta.validator, QByteArrayLiteral("\"etag\""));
        QCOMPARE(meta.totalSize, qint64(2048));
        QVERIFY(!shiftCompletedRangesForRestart(nullptr));
    }
};

int main(int argc, char **argv)
{
    // 配置文件写在应用数据目录：把 HOME、XDG_DATA_HOME 与 XDG_CONFIG_HOME 指向临时目录。
    static QTemporaryDir userHome;
    qputenv("HOME", userHome.path().toUtf8());
    qputenv("XDG_DATA_HOME", (userHome.path() + "/share").toUtf8());
    qputenv("XDG_CONFIG_HOME", (userHome.path() + "/config").toUtf8());
    QCoreApplication app(argc, argv);
    DownloadSupportTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_downloadsupport.moc"
