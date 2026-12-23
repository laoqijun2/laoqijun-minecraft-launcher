#include "catalog.h"

#include "download.h"

#include <QCryptographicHash>
#include <algorithm>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

namespace {

QString fixturePath(const QString &name)
{
    static const QString anchor = QFINDTESTDATA("fixtures/catalog/version_manifest_v2.json");
    return QFileInfo(anchor).absolutePath() + '/' + name;
}

QByteArray fixture(const QString &name)
{
    QFile file(fixturePath(name));
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

QString servedName(const QUrl &url)
{
    return url.fileName(QUrl::FullyDecoded);
}

template <typename T>
T waitFor(QFuture<T> future)
{
    future.waitForFinished();
    return future.result();
}

void writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("夹具临时文件写入失败");
}

void writeSparse(const QString &path, qint64 size)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || !file.resize(size))
        qFatal("夹具临时文件创建失败");
}

const PreviewCategory *category(const VersionPreview &preview, const char *name)
{
    return preview.category(QString::fromUtf8(name));
}

QMap<QString, qint64> treeSizes(const QString &root)
{
    QMap<QString, qint64> sizes;
    QDirIterator it(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const auto path = it.next();
        sizes.insert(QDir(root).relativeFilePath(path), it.fileInfo().size());
    }
    return sizes;
}

CatalogVersion manifestVersion(const QString &id)
{
    const auto manifest = QJsonDocument::fromJson(fixture("version_manifest_v2.json")).object();
    for (const auto &entry : manifest.value("versions").toArray()) {
        const auto version = entry.toObject();
        if (version.value("id").toString() != id) continue;
        CatalogVersion result;
        result.id = version.value("id").toString();
        result.type = version.value("type").toString();
        result.url = QUrl(version.value("url").toString());
        result.releaseTime = version.value("releaseTime").toString();
        result.sha1 = version.value("sha1").toString();
        return result;
    }
    qFatal("版本标识不在夹具清单中");
    return {};
}

struct FixtureService {
    QStringList failing;
    QStringList failingUrls;
    QHash<QString, int> delays;
    int calls = 0;
    QStringList urls;
    QByteArray manifest = fixture("version_manifest_v2.json");

    CatalogFetch fetch()
    {
        return [this](const QUrl &url, QByteArray *body, QString *error) {
            ++calls;
            urls << url.toString();
            const auto name = servedName(url);
            if (delays.value(name) > 0) QThread::msleep(delays.value(name));
            if (failing.contains(name)) {
                *error = QStringLiteral("模拟网络错误");
                return false;
            }
            if (failingUrls.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = name == QStringLiteral("version_manifest_v2.json") ? manifest : fixture(name);
            if (body->isEmpty()) {
                *error = QStringLiteral("夹具中缺少 %1").arg(name);
                return false;
            }
            return true;
        };
    }
};

} // namespace

class CatalogTests : public QObject {
    Q_OBJECT

private slots:
    void manifestKeepsEveryOfficialIdentifier()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FixtureService service;
        const CatalogCache cache{temp.filePath("cache")};
        const auto catalog = waitFor(loadCatalog(service.fetch(), cache));
        QVERIFY2(catalog.ok(), qPrintable(catalog.error));

        const auto reference = QJsonDocument::fromJson(fixture("version_manifest_v2.json")).object();
        const auto latest = reference.value("latest").toObject();
        QCOMPARE(catalog.latestRelease, latest.value("release").toString());
        QCOMPARE(catalog.latestSnapshot, latest.value("snapshot").toString());

        // 同一份可重复读取的清单：逐条比对全部版本标识与声明的取数信息。
        const auto entries = reference.value("versions").toArray();
        QCOMPARE(catalog.versions.size(), entries.size());
        QCOMPARE(catalog.versions.size(), 936);
        QHash<QString, int> typeCounts;
        QSet<QString> identifiers;
        for (int index = 0; index < entries.size(); ++index) {
            const auto entry = entries.at(index).toObject();
            const auto &version = catalog.versions.at(index);
            QCOMPARE(version.id, entry.value("id").toString());
            QCOMPARE(version.type, entry.value("type").toString());
            QCOMPARE(version.url, QUrl(entry.value("url").toString()));
            QCOMPARE(version.releaseTime, entry.value("releaseTime").toString());
            QCOMPARE(version.sha1, entry.value("sha1").toString());
            QVERIFY2(!identifiers.contains(version.id), qPrintable(version.id));
            identifiers.insert(version.id);
            ++typeCounts[version.type];
        }
        QCOMPARE(typeCounts.value(QStringLiteral("release")), 105);
        QCOMPARE(typeCounts.value(QStringLiteral("snapshot")), 770);
        QCOMPARE(typeCounts.value(QStringLiteral("old_alpha")), 35);
        QCOMPARE(typeCounts.value(QStringLiteral("old_beta")), 26);

        // 正式版、快照、预发布/候选、趣味版本与远古 Alpha/Beta 都保留原始标识。
        const QStringList required = {
            QStringLiteral("1.20.1"),       QStringLiteral("26.4.1"),
            QStringLiteral("26.4.1-rc-4"),  QStringLiteral("1.20-pre1"),
            QStringLiteral("24w14potato"),  QStringLiteral("1.RV-Pre1"),
            QStringLiteral("3D Shareware v1.34"), QStringLiteral("20w14infinite"),
            QStringLiteral("23w13a_or_b"),  QStringLiteral("a1.2.6"),
            QStringLiteral("b1.7.3"),
        };
        for (const auto &id : required) {
            QVERIFY2(identifiers.contains(id), qPrintable(id));
        }

        // 清单落盘后，取数失败时仍能用同一份缓存重放全部标识。
        QVERIFY(QFileInfo(cache.manifestFile()).isFile());
        FixtureService offline;
        offline.failing << QStringLiteral("version_manifest_v2.json");
        const auto cached = waitFor(loadCatalog(offline.fetch(), cache));
        QVERIFY2(cached.ok(), qPrintable(cached.error));
        QVERIFY(cached.fromCache);
        QCOMPARE(cached.versions.size(), catalog.versions.size());
        for (int index = 0; index < catalog.versions.size(); ++index)
            QCOMPARE(cached.versions.at(index).id, catalog.versions.at(index).id);
    }

    void failedManifestRequestReportsRetryableError()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FixtureService service;
        service.failing << QStringLiteral("version_manifest_v2.json");
        const CatalogCache cache{temp.filePath("cache")};
        const auto failed = waitFor(loadCatalog(service.fetch(), cache));
        QVERIFY(!failed.ok());
        QVERIFY(!failed.error.isEmpty());
        QVERIFY2(failed.error.contains(QStringLiteral("版本清单")), qPrintable(failed.error));
        QVERIFY(!QFileInfo(cache.manifestFile()).exists());

        service.failing.clear();
        const auto retried = waitFor(loadCatalog(service.fetch(), cache));
        QVERIFY2(retried.ok(), qPrintable(retried.error));
        QVERIFY(!retried.fromCache);
        QCOMPARE(retried.versions.size(), 936);
    }

    void previewListsDeclaredJavaFilesLibrariesAndAssets()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FixtureService service;
        const CatalogCache cache{temp.filePath("cache")};
        const auto version = manifestVersion(QStringLiteral("1.20.1"));
        QCOMPARE(version.type, QStringLiteral("release"));

        const auto preview = waitFor(previewVersion(version, service.fetch(), cache, {}));
        QVERIFY2(preview.loaded, qPrintable(preview.error));
        QCOMPARE(preview.id, version.id);
        QCOMPARE(preview.type, version.type);
        QVERIFY(!preview.fromCache);
        QVERIFY(preview.javaDeclared);
        QCOMPARE(preview.javaMajor, 17);
        QCOMPARE(preview.javaComponent, QStringLiteral("java-runtime-gamma"));
        QCOMPARE(preview.clientPath, QStringLiteral("versions/1.20.1/1.20.1.jar"));
        QCOMPARE(preview.clientBytes, Q_INT64_C(23028853));
        QCOMPARE(preview.assetIndexId, QStringLiteral("5"));
        QCOMPARE(preview.assetIndexBytes, Q_INT64_C(413267));
        QCOMPARE(preview.assetsBytes, Q_INT64_C(654743154));
        QCOMPARE(preview.loggingPath, QStringLiteral("assets/log_configs/client-1.12.xml"));
        QCOMPARE(preview.loggingBytes, Q_INT64_C(888));

        const auto *client = category(preview, "客户端");
        QVERIFY(client);
        QCOMPARE(client->count, 1);
        QCOMPARE(client->bytes, preview.clientBytes);
        QCOMPARE(client->reusable, 0);
        const auto *libraries = category(preview, "依赖库");
        QVERIFY(libraries);
        QVERIFY(libraries->count > 0);
        QVERIFY(libraries->bytes > 0);
        const auto *index = category(preview, "资源索引");
        QVERIFY(index);
        QCOMPARE(index->bytes, preview.assetIndexBytes);
        const auto *assets = category(preview, "资源对象");
        QVERIFY(assets);
        QCOMPARE(assets->bytes, preview.assetsBytes);
        const auto *logging = category(preview, "日志配置");
        QVERIFY(logging);
        QCOMPARE(logging->bytes, preview.loggingBytes);

        QCOMPARE(preview.reusableBytes, Q_INT64_C(0));
        QCOMPARE(preview.downloadBytes, preview.totalBytes);
        QVERIFY(preview.totalBytes > preview.assetsBytes + preview.clientBytes);
        QCOMPARE(preview.unknownItems, 0);
        QVERIFY(preview.unknown.isEmpty());

        // 版本描述落盘后，断网时仍可看到同一份预览。
        QVERIFY(QFileInfo(cache.versionFile(version)).isFile());
        FixtureService offline;
        offline.failing << QStringLiteral("1.20.1.json");
        const auto cached = waitFor(previewVersion(version, offline.fetch(), cache, {}));
        QVERIFY2(cached.loaded, qPrintable(cached.error));
        QVERIFY(cached.fromCache);
        QCOMPARE(cached.id, version.id);
        QCOMPARE(cached.totalBytes, preview.totalBytes);
        QCOMPARE(cached.downloadBytes, preview.downloadBytes);
    }

    void previewSeparatesReusableFilesFromDownload()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FixtureService service;
        const CatalogCache cache{temp.filePath("cache")};
        const auto version = manifestVersion(QStringLiteral("1.20.1"));

        // 从真实版本描述中选一个与本机平台无关的依赖库，按声明大小放入现有游戏目录。
        const auto data = QJsonDocument::fromJson(fixture(QStringLiteral("1.20.1.json"))).object();
        QString relative;
        qint64 size = -1;
        for (const auto &entry : data.value("libraries").toArray()) {
            const auto library = entry.toObject();
            if (library.contains("rules")) continue;
            const auto artifact = library.value("downloads").toObject().value("artifact").toObject();
            const auto path = artifact.value("path").toString();
            if (path.isEmpty() || !artifact.contains("size")) continue;
            relative = path;
            size = artifact.value("size").toInteger();
            break;
        }
        QVERIFY(!relative.isEmpty());
        QVERIFY(size > 0);
        const QString root = temp.filePath("game");
        writeSparse(root + QStringLiteral("/libraries/") + relative, size);

        const auto preview = waitFor(previewVersion(version, service.fetch(), cache, root));
        QVERIFY2(preview.loaded, qPrintable(preview.error));
        QCOMPARE(preview.reusableBytes, size);
        QCOMPARE(preview.downloadBytes, preview.totalBytes - size);
        const auto *libraries = category(preview, "依赖库");
        QVERIFY(libraries);
        QCOMPARE(libraries->reusable, 1);
        QCOMPARE(libraries->reusableBytes, size);
        QVERIFY(libraries->count > 1);

        // 没有现有游戏目录时全部按预计下载计算。
        QTemporaryDir empty;
        const CatalogCache emptyCache{empty.filePath("cache")};
        const auto bare = waitFor(previewVersion(version, service.fetch(), emptyCache, {}));
        QVERIFY2(bare.loaded, qPrintable(bare.error));
        QCOMPARE(bare.reusableBytes, Q_INT64_C(0));
        QCOMPARE(bare.downloadBytes, bare.totalBytes);
    }

    void previewUsesDocumentedJavaFallbackForUndeclaredLegacyVersion()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FixtureService service;
        const CatalogCache cache{temp.filePath("cache")};
        const auto version = manifestVersion(QStringLiteral("1.6.4"));
        QCOMPARE(version.type, QStringLiteral("release"));

        const auto preview = waitFor(previewVersion(version, service.fetch(), cache, {}));
        QVERIFY2(preview.loaded, qPrintable(preview.error));
        QCOMPARE(preview.id, version.id);
        QVERIFY(!preview.javaDeclared);
        // 1.6.4 等 2013 年版本没有 javaVersion；按官方启动器默认的 Java 8 显示，
        // 并在说明里标注这是兼容兜底而非硬性要求。
        QCOMPARE(preview.javaMajor, 8);
        QCOMPARE(preview.javaComponent, QStringLiteral("jre-legacy"));
        const auto notes = preview.notes.join('\n');
        QVERIFY2(notes.contains(QStringLiteral("未声明")), qPrintable(notes));
        QVERIFY2(notes.contains(QStringLiteral("jre-legacy")), qPrintable(notes));
        QVERIFY2(notes.contains(QStringLiteral("兼容兜底")), qPrintable(notes));
        QVERIFY2(!preview.unknown.join('\n').contains(QStringLiteral("Java")),
                 qPrintable(preview.unknown.join('\n')));
        const auto *client = category(preview, "客户端");
        QVERIFY(client);
        QVERIFY(client->bytes > 0);
        QCOMPARE(client->unknown, 0);
        QVERIFY(preview.downloadBytes > 0);
    }

    // 旧资源索引（legacy）在本地已存在时，预览要报告 virtual 布局，说明启动器
    // 会在启动时建立 assets/virtual/<索引>/，而不是把对象目录直接当资源目录。
    void previewReportsVirtualAssetLayoutForLegacyIndex()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FixtureService service;
        const CatalogCache cache{temp.filePath("cache")};
        const auto version = manifestVersion(QStringLiteral("1.6.4"));
        const auto indexBody = fixture(QStringLiteral("legacy.json"));
        QVERIFY(!indexBody.isEmpty());
        const auto objects = QJsonDocument::fromJson(indexBody).object()
                                 .value(QStringLiteral("objects")).toObject();
        QVERIFY(objects.size() > 1000);
        const QString root = temp.filePath("game");
        writeFile(root + QStringLiteral("/assets/indexes/legacy.json"), indexBody);

        const auto preview = waitFor(previewVersion(version, service.fetch(), cache, root));
        QVERIFY2(preview.loaded, qPrintable(preview.error));
        const auto *assets = category(preview, "资源对象");
        QVERIFY(assets);
        QCOMPARE(assets->count, objects.size());
        QCOMPARE(assets->reusable, 0);
        const auto notes = preview.notes.join('\n');
        QVERIFY2(notes.contains(QStringLiteral("virtual")), qPrintable(notes));
    }

    void previewKeepsSpecialIdentifierAndCachesSafely()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FixtureService service;
        const CatalogCache cache{temp.filePath("cache")};
        const auto version = manifestVersion(QStringLiteral("3D Shareware v1.34"));
        QCOMPARE(version.type, QStringLiteral("snapshot"));

        const auto preview = waitFor(previewVersion(version, service.fetch(), cache, {}));
        QVERIFY2(preview.loaded, qPrintable(preview.error));
        QCOMPARE(preview.id, QStringLiteral("3D Shareware v1.34"));
        QVERIFY(preview.javaDeclared);
        QCOMPARE(preview.javaMajor, 8);
        const auto *specialLibraries = category(preview, "依赖库");
        QVERIFY(specialLibraries);
        QVERIFY(specialLibraries->count > 0);

        // 缓存文件名只使用清单声明的 SHA1，特殊标识不会进入文件路径。
        const auto cachePath = cache.versionFile(version);
        QVERIFY(QFileInfo(cachePath).isFile());
        QVERIFY(!cachePath.contains(QLatin1Char(' ')));
        QCOMPARE(QFileInfo(cachePath).fileName(), version.sha1 + QStringLiteral(".json"));
    }

    void failedVersionRequestIsRetryable()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FixtureService service;
        service.failing << QStringLiteral("1.20.1.json");
        const CatalogCache cache{temp.filePath("cache")};
        const auto version = manifestVersion(QStringLiteral("1.20.1"));

        const auto failed = waitFor(previewVersion(version, service.fetch(), cache, {}));
        QVERIFY(!failed.loaded);
        QVERIFY(!failed.error.isEmpty());
        QVERIFY2(failed.error.contains(QStringLiteral("1.20.1")), qPrintable(failed.error));
        QVERIFY(!QFileInfo(cache.versionFile(version)).exists());

        service.failing.clear();
        const auto retried = waitFor(previewVersion(version, service.fetch(), cache, {}));
        QVERIFY2(retried.loaded, qPrintable(retried.error));
        QVERIFY(!retried.fromCache);
        QCOMPARE(retried.id, version.id);
    }

    void previewReusesLocalAssetObjects()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FixtureService service;
        const CatalogCache cache{temp.filePath("cache")};
        const auto version = manifestVersion(QStringLiteral("a1.2.6"));
        QCOMPARE(version.type, QStringLiteral("old_alpha"));

        const auto indexBytes = fixture(QStringLiteral("pre-1.6.json"));
        QVERIFY(!indexBytes.isEmpty());
        const auto objects = QJsonDocument::fromJson(indexBytes).object()
                                 .value(QStringLiteral("objects")).toObject();
        QVERIFY(objects.size() > 100);
        const QString root = temp.filePath("game");
        writeFile(root + QStringLiteral("/assets/indexes/pre-1.6.json"), indexBytes);
        int created = 0;
        qint64 objectBytes = 0;
        for (auto it = objects.constBegin(); it != objects.constEnd(); ++it) {
            const auto object = it.value().toObject();
            const auto size = object.value(QStringLiteral("size")).toInteger();
            if (size > 400) continue;
            const auto hash = object.value(QStringLiteral("hash")).toString();
            writeSparse(root + QStringLiteral("/assets/objects/") + hash.left(2) + '/' + hash, size);
            ++created;
            objectBytes += size;
        }
        QVERIFY(created > 0);

        const auto preview = waitFor(previewVersion(version, service.fetch(), cache, root));
        QVERIFY2(preview.loaded, qPrintable(preview.error));
        const auto *index = category(preview, "资源索引");
        QVERIFY(index);
        QCOMPARE(index->reusable, 1);
        const auto *assets = category(preview, "资源对象");
        QVERIFY(assets);
        QCOMPARE(assets->count, objects.size());
        QCOMPARE(assets->reusable, created);
        QCOMPARE(preview.reusableBytes, Q_INT64_C(74091) + objectBytes);
        QCOMPARE(preview.downloadBytes, preview.totalBytes - preview.reusableBytes);

        // 本地没有资源索引时如实标出条目数未知，而不是假定全部可复用。
        QTemporaryDir bare;
        const CatalogCache bareCache{bare.filePath("cache")};
        const auto estimate = waitFor(previewVersion(version, service.fetch(), bareCache, {}));
        QVERIFY2(estimate.loaded, qPrintable(estimate.error));
        const auto *estimatedAssets = category(estimate, "资源对象");
        QVERIFY(estimatedAssets);
        QCOMPARE(estimatedAssets->count, 0);
        QCOMPARE(estimatedAssets->reusable, 0);
        QVERIFY(estimatedAssets->bytes > 0);
        QVERIFY(!estimate.notes.join('\n').isEmpty());
    }

    // 远古 Alpha 与 Beta 的官方描述共用 pre-1.6 资源索引与旧式分类器原生库；
    // 预览必须保留原始标识、Java 8 要求与两类旧版内容，不能按现代版本处理。
    void previewsAlphaAndBetaWithOfficialMetadataAndMappedResources()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FixtureService service;
        const CatalogCache cache{temp.filePath("cache")};
        const auto indexBytes = fixture(QStringLiteral("pre-1.6.json"));
        QVERIFY(!indexBytes.isEmpty());
        const auto objects = QJsonDocument::fromJson(indexBytes).object()
                                 .value(QStringLiteral("objects")).toObject();
        QVERIFY(objects.size() > 100);
        const QString root = temp.filePath("game");
        writeFile(root + QStringLiteral("/assets/indexes/pre-1.6.json"), indexBytes);

        const QStringList ids = {QStringLiteral("a1.2.6"), QStringLiteral("b1.7.3")};
        const QStringList types = {QStringLiteral("old_alpha"), QStringLiteral("old_beta")};
        for (int row = 0; row < ids.size(); ++row) {
            const auto version = manifestVersion(ids.at(row));
            QCOMPARE(version.type, types.at(row));
            const auto preview = waitFor(previewVersion(version, service.fetch(), cache, root));
            QVERIFY2(preview.loaded, qPrintable(preview.error));
            QCOMPARE(preview.id, ids.at(row));
            QCOMPARE(preview.type, types.at(row));
            QVERIFY(preview.javaDeclared);
            QCOMPARE(preview.javaMajor, 8);
            QCOMPARE(preview.javaComponent, QStringLiteral("jre-legacy"));
            QCOMPARE(preview.assetIndexId, QStringLiteral("pre-1.6"));
            QCOMPARE(preview.clientPath,
                     QStringLiteral("versions/%1/%1.jar").arg(ids.at(row)));
            const auto *client = preview.category(QStringLiteral("客户端"));
            QVERIFY(client);
            QCOMPARE(client->count, 1);
            QCOMPARE(client->bytes, row == 0 ? qint64(1105909) : qint64(1465375));
            QCOMPARE(preview.category(QStringLiteral("依赖库"))->count, 9);
            QCOMPARE(preview.category(QStringLiteral("资源索引"))->count, 1);
            QCOMPARE(preview.category(QStringLiteral("资源对象"))->count, objects.size());
            QVERIFY2(preview.notes.join('\n').contains(QStringLiteral("map_to_resources")),
                     qPrintable(preview.notes.join('\n')));
            QCOMPARE(preview.category(QStringLiteral("日志配置"))->count, 0);
        }
        // 两个版本的客户端大小不同，不能互相套用。
        const auto beta = manifestVersion(QStringLiteral("b1.7.3"));
        const auto betaPreview = waitFor(previewVersion(beta, service.fetch(), cache, root));
        QVERIFY2(betaPreview.loaded, qPrintable(betaPreview.error));
        QCOMPARE(betaPreview.categories.at(0).bytes, qint64(1465375));
    }

    void previewLeavesExistingGameDirectoryUntouched()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FixtureService service;
        const CatalogCache cache{temp.filePath("cache")};
        const QString root = temp.filePath("game");
        writeFile(root + QStringLiteral("/versions/1.20.1/1.20.1.json"), "{}");
        writeFile(root + QStringLiteral("/libraries/keep.jar"), "keep");
        writeFile(root + QStringLiteral("/saves/world/level.dat"), "world");
        const auto before = treeSizes(root);

        const auto preview = waitFor(previewVersion(
            manifestVersion(QStringLiteral("1.20.1")), service.fetch(), cache, root));
        QVERIFY2(preview.loaded, qPrintable(preview.error));
        QVERIFY(treeSizes(root) == before);
        QCOMPARE(preview.reusableBytes, Q_INT64_C(0));
    }

    // 锁定 BMCLAPI 后版本清单与版本描述只向 BMCLAPI 请求，不访问官方源。
    void lockedMirrorOnlyRequestsMirrorAddresses()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FixtureService service;
        const CatalogCache cache{temp.filePath("cache")};
        const auto policy = DownloadSourcePolicy::locked(DownloadSource::BmclApi);
        const auto catalog = waitFor(loadCatalog(service.fetch(), cache, policy));
        QVERIFY2(catalog.ok(), qPrintable(catalog.error));
        for (const auto &url : service.urls)
            QVERIFY2(url.startsWith(QStringLiteral("https://bmclapi2.bangbang93.com")),
                     qPrintable(url));

        const auto version = manifestVersion(QStringLiteral("1.20.1"));
        const auto mirrorVersion = sourceUrl(version.url, DownloadSource::BmclApi).toString();
        const auto preview = waitFor(previewVersion(version, service.fetch(), cache, {}, {}, {}, {}, policy));
        QVERIFY2(preview.loaded, qPrintable(preview.error));
        QVERIFY(service.urls.contains(mirrorVersion));
    }

    // 锁定来源缺少版本清单时，取数失败说明锁定来源与恢复动作；
    // 没有缓存时不静默改用官方源。
    void lockedMirrorMissingManifestExplainsRecovery()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FixtureService service;
        const auto mirrorManifest =
            sourceUrl(QUrl(QStringLiteral(
                           "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json")),
                      DownloadSource::BmclApi)
                .toString();
        service.failingUrls << mirrorManifest;
        const CatalogCache cache{temp.filePath("cache")};
        const auto policy = DownloadSourcePolicy::locked(DownloadSource::BmclApi);
        const auto failed = waitFor(loadCatalog(service.fetch(), cache, policy));
        QVERIFY(!failed.ok());
        QVERIFY2(failed.error.contains(QStringLiteral("BMCLAPI")), qPrintable(failed.error));
        QVERIFY(failed.error.contains(QStringLiteral("重试")));
        QVERIFY(failed.error.contains(QStringLiteral("临时改用")));
        QVERIFY(!service.urls.contains(
            QStringLiteral("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json")));
        QVERIFY(!QFileInfo(cache.manifestFile()).exists());
    }

    // 锁定来源缺少版本描述时预览暂停；只有玩家显式授权才为该元数据请求另一来源，
    // 预览里说明这次换源只影响版本描述。
    void lockedPreviewMissingDescriptionIsGatedUntilAuthorized()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FixtureService service;
        const CatalogCache cache{temp.filePath("cache")};
        const auto version = manifestVersion(QStringLiteral("1.20.1"));
        const auto policy = DownloadSourcePolicy::locked(DownloadSource::BmclApi);
        const auto mirrorVersion = sourceUrl(version.url, DownloadSource::BmclApi).toString();
        service.failingUrls << mirrorVersion;
        const auto gated = waitFor(previewVersion(version, service.fetch(), cache, {}, {}, {}, {}, policy));
        QVERIFY(!gated.loaded);
        QVERIFY(gated.gated);
        QVERIFY(gated.error.contains(QStringLiteral("BMCLAPI")));
        QVERIFY(gated.error.contains(QStringLiteral("重试")));
        QVERIFY(gated.error.contains(QStringLiteral("临时改用")));
        QCOMPARE(gated.recovery.size(), 2);
        QVERIFY(!service.urls.contains(version.url.toString()));

        const auto authorized = waitFor(previewVersion(version, service.fetch(), cache, {}, {}, {}, {},
                                                        policy, true));
        QVERIFY2(authorized.loaded, qPrintable(authorized.error));
        QVERIFY(!authorized.gated);
        QVERIFY(authorized.notes.join('\n').contains(QStringLiteral("仅为该元数据临时换源")));
        QCOMPARE(std::count(service.urls.begin(), service.urls.end(), version.url.toString()), 1);
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("local-launcher-test"));
    CatalogTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_catalog.moc"
