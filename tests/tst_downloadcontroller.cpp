#include "downloadcontroller.h"
#include "i18n.h"
#include "installgroups.h"
#include "versionlistmodel.h"
#include "versiontypes.h"

#include "versionmeta.h"

#include <QCryptographicHash>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUrl>

#include <cstdio>
#include <functional>

namespace {

QByteArray digest(const QByteArray &data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex();
}

void writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return;
    file.write(bytes);
    file.close();
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

struct RestoreChineseLanguage {
    ~RestoreChineseLanguage()
    {
        QString ignored;
        i18n::selectLanguage(QStringLiteral("zh_CN"), &ignored);
    }
};

bool waitFor(const std::function<bool()> &condition, int timeoutMs = 10000)
{
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > timeoutMs) return false;
        QTest::qWait(20);
    }
    return true;
}

QString fixturesRoot()
{
    static const QString anchor = QFINDTESTDATA("fixtures/fabric/loader-list-1.20.1.json");
    return QFileInfo(QFileInfo(anchor).absolutePath()).absolutePath();
}

QByteArray fixtureFile(const QString &group, const QString &name)
{
    return readFile(fixturesRoot() + QLatin1Char('/') + group + QLatin1Char('/') + name);
}

QString fixturePath(const QString &relative)
{
    return fixturesRoot() + QLatin1Char('/') + relative;
}

QJsonObject downloadEntry(const QUrl &url, const QByteArray &content, const QString &path = {})
{
    QJsonObject object{{"url", url.toString()},
                       {"sha1", QString::fromLatin1(digest(content))},
                       {"size", content.size()}};
    if (!path.isEmpty()) object.insert("path", path);
    return object;
}

// 假取数：版本清单/版本描述/加载器元数据走 catalogFetch；文件下载走 downloadFetch。
// 支持按 URL 注入延迟、损坏内容、慢速下载（调用 resume.onProgress 并响应取消），
// 以及 Range 续传与内容标识，用于覆盖安装成功/失败/取消续传/在途字节。
class FakeNet {
public:
    mutable QMutex mutex;
    QHash<QString, QByteArray> bodies;
    mutable QHash<QString, int> jsonDelayMs;
    mutable QHash<QString, int> slowTimes;    // 前 N 次下载用慢速
    mutable QHash<QString, int> slowTotalMs;  // 慢速总时长
    mutable QHash<QString, int> corruptTimes; // 前 N 次返回损坏内容
    mutable QHash<QString, QVector<qint64>> resumeOffsets;
    mutable QHash<QString, int> downloadCalls;
    mutable QStringList downloadUrls;
    mutable QStringList jsonUrls;

    CatalogFetch catalogFetch() const
    {
        return [this](const QUrl &url, QByteArray *body, QString *error) {
            const auto key = url.toString();
            int delay = 0;
            {
                QMutexLocker lock(&mutex);
                jsonUrls << key;
                delay = jsonDelayMs.value(key);
            }
            if (delay > 0) QThread::msleep(static_cast<unsigned long>(delay));
            QMutexLocker lock(&mutex);
            if (!bodies.contains(key)) {
                *error = QString("HTTP 404：") + key;
                return false;
            }
            *body = bodies.value(key);
            return true;
        };
    }

    DownloadFetch downloadFetch() const
    {
        return [this](const QUrl &url, const DownloadResume &resume, DownloadResponse *response,
                      QString *error) {
            const auto key = url.toString();
            int slowLeft = 0;
            QByteArray content;
            {
                QMutexLocker lock(&mutex);
                downloadUrls << key;
                ++downloadCalls[key];
                resumeOffsets[key].append(resume.offset);
                slowLeft = slowTimes.value(key);
                if (slowLeft > 0) slowTimes[key] = slowLeft - 1;
                content = bodies.value(key);
            }
            const QByteArray etag = QByteArray("etag-") + key.toUtf8();
            if (slowLeft > 0 && !content.isEmpty()) {
                // 慢速下载：分步调用 onProgress，取消时返回已收到的部分内容，供引擎保留 .part 断点。
                const int totalMs = slowTotalMs.value(key, 1200);
                const int steps = 6;
                for (int step = 1; step <= steps; ++step) {
                    QThread::msleep(static_cast<unsigned long>(totalMs / steps));
                    const qint64 received = qint64(content.size() - resume.offset) * step / steps;
                    bool abort = false;
                    if (resume.cancel && resume.cancel->isCancelled()) abort = true;
                    if (!abort && resume.onProgress && resume.onProgress(received)) abort = true;
                    if (abort) {
                        response->body = content.mid(resume.offset, received);
                        response->partial = resume.offset > 0;
                        response->validator = etag;
                        response->totalSize = content.size();
                        response->cancelled = true;
                        *error = QString("已取消");
                        return false;
                    }
                }
                response->body = content.mid(resume.offset);
                response->partial = resume.offset > 0;
                response->validator = etag;
                response->totalSize = content.size();
                return true;
            }
            if (!bodies.contains(key)) {
                *error = QString("HTTP 404：") + key;
                return false;
            }
            {
                QMutexLocker lock(&mutex);
                const int corrupt = corruptTimes.value(key);
                if (corrupt > 0) {
                    corruptTimes[key] = corrupt - 1;
                    content = QByteArray(content.size(), 'z');
                }
            }
            const qint64 offset = resume.offset;
            if (offset > 0) {
                if (!resume.validator.isEmpty() && resume.validator != etag) {
                    response->body = content;
                    response->partial = false;
                } else if (offset >= content.size()) {
                    *error = QString("HTTP 416");
                    return false;
                } else {
                    response->body = content.mid(offset);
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

DownloadOptions quickOptions(int retries = 1)
{
    DownloadOptions options;
    options.retries = retries;
    options.retryDelayMs = 0;
    options.sourceSwitchDelayMs = 0;
    options.slowSourceSwitch = false;
    return options;
}

// 一份最小 1.20.1 安装样本：清单含正式版/快照/预发布/愚人节/远古；下载文件用可控小内容。
struct Sample {
    QTemporaryDir temp;
    QString installRoot = temp.filePath("managed");
    QString reuseRoot = temp.filePath("existing");
    QString javaRoot = temp.filePath("java");
    QString catalogDir = temp.filePath("catalog");
    QString manifestUrl = QString("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json");
    QString releaseUrl = QString("https://piston-meta.mojang.com/v1/packages/aaaa/1.20.1.json");
    QString snapshotUrl = QString("https://piston-meta.mojang.com/v1/packages/bbbb/24w14a.json");
    QString clientUrl = QString("https://piston-data.mojang.com/v1/objects/cccc/client.jar");
    QString libraryUrl = QString("https://libraries.minecraft.net/com/example/example/1.0/example-1.0.jar");
    QString loggingUrl = QString("https://piston-data.mojang.com/v1/objects/dddd/client-1.12.xml");
    QString indexUrl = QString("https://piston-meta.mojang.com/v1/packages/eeee/5.json");
    QByteArray client = QByteArray("client jar bytes");
    QByteArray library = QByteArray("library jar bytes");
    QByteArray logging = QByteArray("<configuration/>");
    QByteArray assetA = QByteArray("alpha asset");
    QByteArray assetB = QByteArray("beta asset");
    QByteArray indexBody;
    QByteArray releaseBody;
    QByteArray snapshotBody;
    FakeNet network;
    QString systemJava;

    Sample()
    {
        const auto hashA = QString::fromLatin1(digest(assetA));
        const auto hashB = QString::fromLatin1(digest(assetB));
        const auto assetUrl = [](const QString &hash) {
            return QString("https://resources.download.minecraft.net/") + hash.left(2) + QLatin1Char('/') + hash;
        };
        indexBody = QJsonDocument(QJsonObject{{"objects", QJsonObject{
            {"music/a.ogg", QJsonObject{{"hash", hashA}, {"size", assetA.size()}}},
            {"sound/a.ogg", QJsonObject{{"hash", hashA}, {"size", assetA.size()}}},
            {"text/b.txt", QJsonObject{{"hash", hashB}, {"size", assetB.size()}}}}}}).toJson();
        QJsonArray libraries;
        {
            QJsonObject lib;
            lib.insert("name", QString("com.example:example:1.0"));
            lib.insert("downloads", QJsonObject{{"artifact", downloadEntry(QUrl(libraryUrl), library, QString("com/example/example/1.0/example-1.0.jar"))}});
            libraries.append(lib);
        }
        const QJsonObject versionJson{
            {"id", "1.20.1"},
            {"type", "release"},
            {"mainClass", "net.minecraft.client.main.Main"},
            {"arguments", QJsonObject{{"game", QJsonArray{}}, {"jvm", QJsonArray{}}}},
            {"javaVersion", QJsonObject{{"majorVersion", 17}, {"component", "java-runtime-gamma"}}},
            {"downloads", QJsonObject{{"client", downloadEntry(QUrl(clientUrl), client)}}},
            {"libraries", libraries},
            {"assetIndex", QJsonObject{{"id", "5"},
                                        {"sha1", QString::fromLatin1(digest(indexBody))},
                                        {"size", indexBody.size()},
                                        {"url", indexUrl}}},
            {"logging", QJsonObject{{"client", QJsonObject{{"file", QJsonObject{
                {"id", "client-1.12.xml"},
                {"sha1", QString::fromLatin1(digest(logging))},
                {"size", logging.size()},
                {"url", loggingUrl}}}}}}},
        };
        releaseBody = QJsonDocument(versionJson).toJson();
        auto snapshotJson = versionJson;
        snapshotJson.insert("id", "24w14a");
        snapshotJson.insert("type", "snapshot");
        snapshotBody = QJsonDocument(snapshotJson).toJson();
        const auto versionEntry = [](const QString &id, const QString &type, const QString &url,
                                     const QString &time, const QByteArray &body) {
            return QJsonObject{{"id", id}, {"type", type}, {"url", url}, {"releaseTime", time},
                               {"sha1", QString::fromLatin1(digest(body))}};
        };
        const QJsonArray versions{
            versionEntry(QString("26w14a"), QString("snapshot"), QString("https://piston-meta.mojang.com/v1/packages/ffff/26w14a.json"), QString("2026-04-01T12:13:30+00:00"), QByteArray()),
            versionEntry(QString("24w14a"), QString("snapshot"), snapshotUrl, QString("2024-04-03T11:49:39+00:00"), snapshotBody),
            versionEntry(QString("1.20.1"), QString("release"), releaseUrl, QString("2023-06-12T13:25:51+00:00"), releaseBody),
            versionEntry(QString("1.20-pre1"), QString("snapshot"), QString("https://piston-meta.mojang.com/v1/packages/ffff/1.20-pre1.json"), QString("2023-05-10T12:19:34+00:00"), QByteArray()),
            versionEntry(QString("15w14a"), QString("snapshot"), QString("https://piston-meta.mojang.com/v1/packages/ffff/15w14a.json"), QString("2015-04-01T07:08:00+00:00"), QByteArray()),
            versionEntry(QString("b1.7.3"), QString("old_beta"), QString("https://piston-meta.mojang.com/v1/packages/ffff/b1.7.3.json"), QString("2011-07-08T12:00:00+00:00"), QByteArray()),
            versionEntry(QString("a1.2.6"), QString("old_alpha"), QString("https://piston-meta.mojang.com/v1/packages/ffff/a1.2.6.json"), QString("2010-12-03T12:00:00+00:00"), QByteArray()),
        };
        const auto manifest = QJsonDocument(QJsonObject{
            {"latest", QJsonObject{{"release", "1.20.1"}, {"snapshot", "24w14a"}}},
            {"versions", versions}}).toJson();
        auto &b = network.bodies;
        b.insert(manifestUrl, manifest);
        b.insert(releaseUrl, releaseBody);
        b.insert(snapshotUrl, snapshotBody);
        b.insert(indexUrl, indexBody);
        b.insert(clientUrl, client);
        b.insert(libraryUrl, library);
        b.insert(loggingUrl, logging);
        b.insert(assetUrl(hashA), assetA);
        b.insert(assetUrl(hashB), assetB);
        makeSystemJava(QString("17.0.2"));
    }

    void makeSystemJava(const QString &version)
    {
        const auto jdk = temp.filePath("system-jdk");
        writeFile(jdk + "/bin/java", "#!/bin/sh\n");
        QFile::setPermissions(jdk + "/bin/java", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        writeFile(jdk + "/release",
                  QString("JAVA_VERSION=\"%1\"\nOS_ARCH=\"%2\"\n")
                      .arg(version, mcmeta::nativeArchitecture())
                      .toUtf8());
        systemJava = jdk;
    }

    void addLoaderFixtures()
    {
        // Fabric：列表、单个构建、profile 与两个仓库校验值（Fabric 预览需要）。
        const QString fabricList = QString("https://meta.fabricmc.net/v2/versions/loader/1.20.1");
        const QString fabricSingle = fabricList + QString("/0.20.1");
        auto &b = network.bodies;
        b.insert(fabricList, fixtureFile("fabric", "loader-list-1.20.1.json"));
        b.insert(fabricSingle, fixtureFile("fabric", "loader-1.20.1-0.20.1.json"));
        b.insert(fabricSingle + "/profile/json", fixtureFile("fabric", "profile-1.20.1-0.20.1.json"));
        b.insert(QString("https://maven.fabricmc.net/net/fabricmc/intermediary/1.20.1/intermediary-1.20.1.jar.sha1"),
                 fixtureFile("fabric", "intermediary-1.20.1.jar.sha1"));
        b.insert(QString("https://maven.fabricmc.net/net/fabricmc/fabric-loader/0.20.1/fabric-loader-0.20.1.jar.sha1"),
                 fixtureFile("fabric", "fabric-loader-0.20.1.jar.sha1"));
        b.insert(QString("https://meta.quiltmc.org/v3/versions/loader/1.20.1"),
                 fixtureFile("quilt", "loader-list-1.20.1.json"));
        b.insert(QString("https://maven.minecraftforge.net/net/minecraftforge/forge/maven-metadata.xml"),
                 fixtureFile("forge", "maven-metadata.xml"));
        b.insert(QString("https://files.minecraftforge.net/net/minecraftforge/forge/promotions_slim.json"),
                 fixtureFile("forge", "promotions_slim.json"));
        b.insert(optiFineDownloadsUrl().toString(), fixtureFile("optifine", "downloads.html"));
    }

    void clearVersions()
    {
        const auto manifest = QJsonDocument(QJsonObject{
            {"latest", QJsonObject{{"release", ""}, {"snapshot", ""}}},
            {"versions", QJsonArray{}}}).toJson();
        network.bodies.insert(manifestUrl, manifest);
    }

    void mirrorAllBodies()
    {
        const auto copy = network.bodies;
        for (auto it = copy.constBegin(); it != copy.constEnd(); ++it) {
            const auto mirror = sourceUrl(QUrl(it.key()), DownloadSource::BmclApi);
            if (mirror != QUrl(it.key())) network.bodies.insert(mirror.toString(), it.value());
        }
    }

    CatalogSetup catalogSetup(const DownloadSourcePolicy &policy = DownloadSourcePolicy::automatic(DownloadSource::Official)) const
    {
        CatalogSetup setup;
        setup.fetch = network.catalogFetch();
        setup.cache = CatalogCache{catalogDir};
        setup.reuseRoot = reuseRoot;
        setup.source = policy;
        return setup;
    }

    InstallSetup installSetup(const DownloadSourcePolicy &policy = DownloadSourcePolicy::automatic(DownloadSource::Official)) const
    {
        InstallSetup setup;
        setup.fetch = network.catalogFetch();
        setup.download = network.downloadFetch();
        setup.source = policy;
        setup.gameRoot = installRoot;
        setup.javaRoot = javaRoot;
        setup.systemJava = systemJava;
        return setup;
    }

    QString managedFile(const QString &relative) const { return installRoot + QLatin1Char('/') + relative; }
};

PreviewCategory category(const QString &name, int count, qint64 bytes, int reusable = 0,
                        qint64 reusableBytes = 0, int unknown = 0)
{
    PreviewCategory value;
    value.name = name;
    value.count = count;
    value.bytes = bytes;
    value.reusable = reusable;
    value.reusableBytes = reusableBytes;
    value.unknown = unknown;
    return value;
}

VersionPreview basePreview()
{
    VersionPreview preview;
    preview.id = QString("1.20.1");
    preview.type = QString("release");
    preview.loaded = true;
    preview.clientPath = QString("client.jar");
    preview.assetIndexId = QString("5");
    preview.loggingPath = QString("client-1.12.xml");
    preview.javaDeclared = true;
    preview.javaMajor = 17;
    preview.javaComponent = QString("java-runtime-gamma");
    preview.categories = {
        category(QString("客户端"), 1, 1000),
        category(QString("依赖库"), 2, 3000, 1, 1000),
        category(QString("资源索引"), 1, 500),
        category(QString("资源对象"), 3, 6000),
        category(QString("日志配置"), 1, 100),
    };
    preview.totalBytes = 10600;
    preview.reusableBytes = 1000;
    preview.downloadBytes = 9600;
    return preview;
}

} // namespace

class TestDownloadController : public QObject {
    Q_OBJECT

private slots:
    // ---------------------------------------------------------------- 安装分组纯函数
    void buildsReadableGroupsFromPreviewCategories()
    {
        auto preview = basePreview();
        preview.categories.append(category(QString("Fabric Loader"), 1, 2000));
        preview.categories.append(category(QString("Fabric 依赖库"), 2, 4000, 1, 500));
        preview.categories.append(category(QString("加载器描述"), 1, 300));
        preview.categories.append(category(QString("Fabric API"), 0, 0));  // 仅提示，不生成条目
        preview.totalBytes = 16900;
        preview.reusableBytes = 1500;
        preview.downloadBytes = 15400;
        preview.loaderFamily = QString("Fabric Loader");
        preview.loaderBuild = QString("0.20.1");
        InstallGroupInput input;
        input.preview = preview;
        input.loaderFamily = QString("Fabric Loader");
        input.loaderBuild = QString("0.20.1");
        input.javaRequired = true;
        input.javaMajor = 17;
        input.javaComponent = QString("java-runtime-gamma");
        const auto groups = buildInstallGroups(input);
        QCOMPARE(groups.groups.size(), 5);
        const QStringList keys{QString("game"), QString("assets"), QString("runtime"),
                               QString("addons"), QString("reusable")};
        for (int i = 0; i < keys.size(); ++i) QCOMPARE(groups.groups.at(i).key, keys.at(i));
        QCOMPARE(groups.groups.at(0).title, QString("必需项·游戏本体"));
        QCOMPARE(groups.groups.at(1).title, QString("必需项·游戏资源"));
        QCOMPARE(groups.groups.at(2).title, QString("必需项·运行环境"));
        QCOMPARE(groups.groups.at(3).title, QString("附加组件（可选）"));
        QVERIFY(groups.groups.at(3).optional);
        QCOMPARE(groups.groups.at(4).title, QString("已可复用"));
        const auto *game = groups.group(QString("game"));
        QVERIFY(game);
        QCOMPARE(game->items.size(), 2);
        QCOMPARE(game->items.at(0).key, QString("client"));
        QCOMPARE(game->items.at(0).name, QString("客户端"));
        QCOMPARE(game->items.at(0).count, 1);
        QCOMPARE(game->items.at(0).bytes, qint64(1000));
        QCOMPARE(game->items.at(0).categories, QStringList{QString("客户端")});
        QVERIFY(game->items.at(0).description.contains(QString("client.jar")));
        QCOMPARE(game->items.at(1).key, QString("libraries"));
        QCOMPARE(game->items.at(1).name, QString("依赖库"));
        QCOMPARE(game->items.at(1).count, 2);
        QCOMPARE(game->items.at(1).bytes, qint64(3000));
        QCOMPARE(game->items.at(1).reusable, 1);
        QCOMPARE(game->items.at(1).reusableBytes, qint64(1000));
        QCOMPARE(game->items.at(1).downloadBytes(), qint64(2000));
        QCOMPARE(game->count, 3);
        QCOMPARE(game->bytes, qint64(4000));
        QCOMPARE(game->downloadBytes, qint64(3000));
        const auto *assets = groups.group(QString("assets"));
        QVERIFY(assets);
        QCOMPARE(assets->items.size(), 2);
        QCOMPARE(assets->items.at(0).name, QString("资源索引"));
        QVERIFY(assets->items.at(0).description.contains(QString("#5")));
        QCOMPARE(assets->items.at(1).name, QString("资源对象"));
        QCOMPARE(assets->bytes, qint64(6500));
        const auto *runtime = groups.group(QString("runtime"));
        QVERIFY(runtime);
        QCOMPARE(runtime->items.size(), 2);
        QCOMPARE(runtime->items.at(0).key, QString("java"));
        QCOMPARE(runtime->items.at(0).name, QString("Java 运行时"));
        QCOMPARE(runtime->items.at(0).bytes, qint64(-1));
        QCOMPARE(runtime->items.at(0).unknown, 1);
        QCOMPARE(runtime->items.at(0).downloadBytes(), qint64(0));
        QVERIFY(runtime->items.at(0).description.contains(QString("Java 17")));
        QVERIFY(runtime->items.at(0).description.contains(QString("java-runtime-gamma")));
        QCOMPARE(runtime->items.at(1).key, QString("logging"));
        QCOMPARE(runtime->items.at(1).bytes, qint64(100));
        QVERIFY(runtime->items.at(1).description.contains(QString("client-1.12.xml")));
        QCOMPARE(runtime->unknown, 1);
        const auto *addons = groups.group(QString("addons"));
        QVERIFY(addons);
        QCOMPARE(addons->items.size(), 3);
        QCOMPARE(addons->items.at(0).key, QString("loader"));
        QCOMPARE(addons->items.at(0).name, QString("模组加载器"));
        QCOMPARE(addons->items.at(0).bytes, qint64(2000));
        QVERIFY(addons->items.at(0).description.contains(QString("Fabric Loader")));
        QCOMPARE(addons->items.at(1).key, QString("loader-libs"));
        QCOMPARE(addons->items.at(1).reusable, 1);
        QCOMPARE(addons->items.at(1).reusableBytes, qint64(500));
        QCOMPARE(addons->items.at(1).downloadBytes(), qint64(3500));
        QCOMPARE(addons->items.at(2).key, QString("loader-meta"));
        QCOMPARE(addons->items.at(2).name, QString("加载器版本配置"));
        QVERIFY(addons->items.at(2).description.contains(QString("不需要下载")));
        const auto *reusable = groups.group(QString("reusable"));
        QVERIFY(reusable);
        QCOMPARE(reusable->items.size(), 2);
        QCOMPARE(reusable->items.at(0).key, QString("libraries"));
        QCOMPARE(reusable->items.at(0).count, 1);
        QCOMPARE(reusable->items.at(0).bytes, qint64(1000));
        QCOMPARE(reusable->items.at(1).key, QString("loader-libs"));
        QCOMPARE(reusable->items.at(1).bytes, qint64(500));
        QCOMPARE(groups.totalBytes, qint64(16900));
        QCOMPARE(groups.expectedDownloadBytes, qint64(15400));
        QCOMPARE(groups.reusableBytes, qint64(1500));
        QCOMPARE(groups.reusableFiles, 2);
        QCOMPARE(groups.unknownItems, 1);
        QVERIFY(groups.hasUnknown());
        QCOMPARE(groups.fileCount, 13);
        QVERIFY(groups.summaryText().contains(QString("预计下载")));
        QVERIFY(groups.summaryText().contains(QString("已可复用 1.5 KB")));
        QVERIFY(groups.summaryText().contains(QString("1 项大小未知")));
        QCOMPARE(groups.categoryMap.value(QString("客户端")).toMap().value(QString("group")).toString(), QString("game"));
        QCOMPARE(groups.categoryMap.value(QString("Fabric 依赖库")).toMap().value(QString("item")).toString(), QString("loader-libs"));
        QCOMPARE(groups.categoryMap.value(QString("Java 运行时")).toMap().value(QString("item")).toString(), QString("java"));
        const auto map = groups.toVariantMap();
        QCOMPARE(map.value(QString("expectedDownloadBytes")).toLongLong(), qint64(15400));
        QCOMPARE(map.value(QString("unknownItems")).toInt(), 1);
        QCOMPARE(map.value(QString("hasUnknown")).toBool(), true);
        QVERIFY(map.value(QString("summaryText")).toString().contains(QString("预计下载 15.0 KB")));
        QCOMPARE(map.value(QString("groups")).toList().size(), 5);
        const auto gameMap = map.value(QString("groups")).toList().at(0).toMap();
        QCOMPARE(gameMap.value(QString("title")).toString(), QString("必需项·游戏本体"));
        const auto libsMap = gameMap.value(QString("items")).toList().at(1).toMap();
        QCOMPARE(libsMap.value(QString("downloadBytes")).toLongLong(), qint64(2000));
        QVERIFY(libsMap.value(QString("summaryText")).toString().contains(QString("可复用 1 项")));
    }

    void mapsOptiFineItemsAndSynthPackage()
    {
        auto preview = basePreview();
        preview.categories.append(category(QString("OptiFine 安装包"), 1, 5000));
        preview.totalBytes = 15600;
        preview.downloadBytes = 14600;
        preview.javaDeclared = false;
        InstallGroupInput input;
        input.preview = preview;
        input.optiFineEnabled = true;
        input.optiFineDisplay = QString("HD U I6");
        input.optiFineFileName = QString("OptiFine_1.20.1_HD_U_I6.jar");
        input.optiFinePackageBytes = 5000;
        const auto groups = buildInstallGroups(input);
        const auto *runtime = groups.group(QString("runtime"));
        QVERIFY(runtime);
        QCOMPARE(runtime->items.size(), 1);
        QCOMPARE(runtime->items.at(0).key, QString("logging"));
        const auto *addons = groups.group(QString("addons"));
        QVERIFY(addons);
        QCOMPARE(addons->items.size(), 1);
        QCOMPARE(addons->items.at(0).key, QString("optifine"));
        QCOMPARE(addons->items.at(0).name, QString("OptiFine 安装包"));
        QCOMPARE(addons->items.at(0).bytes, qint64(5000));
        QCOMPARE(addons->items.at(0).categories, QStringList{QString("OptiFine 安装包")});
        QVERIFY(addons->items.at(0).description.contains(QString("OptiFine_1.20.1_HD_U_I6.jar")));
        QCOMPARE(groups.totalBytes, qint64(15600));
        QCOMPARE(groups.expectedDownloadBytes, qint64(14600));
        const auto *reusable = groups.group(QString("reusable"));
        QVERIFY(reusable);
        QCOMPARE(reusable->items.size(), 1);
        QCOMPARE(reusable->items.at(0).key, QString("libraries"));

        // 缓存包合成：可复用、不计下载。
        auto plain = basePreview();
        plain.javaDeclared = false;
        InstallGroupInput cached;
        cached.preview = plain;
        cached.optiFineEnabled = true;
        cached.optiFineFileName = QString("OptiFine_1.20.1_HD_U_I6.jar");
        cached.optiFinePackageBytes = 2500;
        cached.optiFinePackageCached = true;
        const auto cachedGroups = buildInstallGroups(cached);
        const auto *cachedAddons = cachedGroups.group(QString("addons"));
        QVERIFY(cachedAddons);
        QCOMPARE(cachedAddons->items.size(), 1);
        QCOMPARE(cachedAddons->items.at(0).key, QString("optifine"));
        QCOMPARE(cachedAddons->items.at(0).bytes, qint64(2500));
        QCOMPARE(cachedAddons->items.at(0).reusable, 1);
        QCOMPARE(cachedAddons->items.at(0).downloadBytes(), qint64(0));
        QCOMPARE(cachedAddons->items.at(0).unknown, 0);
        const auto *cachedReusable = cachedGroups.group(QString("reusable"));
        QVERIFY(cachedReusable);
        QCOMPARE(cachedReusable->items.size(), 2);
        QCOMPARE(cachedReusable->items.at(1).key, QString("optifine"));
        QCOMPARE(cachedReusable->items.at(1).bytes, qint64(2500));
        QCOMPARE(cachedGroups.totalBytes, qint64(10600 + 2500));
        QCOMPARE(cachedGroups.expectedDownloadBytes, qint64(9600));
        QCOMPARE(cachedGroups.reusableBytes, qint64(3500));
        QCOMPARE(cachedGroups.unknownItems, 0);

        // 本地安装包：同样不计下载、计可复用，大小已知。
        InstallGroupInput local = cached;
        local.optiFinePackageCached = false;
        local.optiFinePackageLocal = true;
        const auto localGroups = buildInstallGroups(local);
        const auto *localAddons = localGroups.group(QString("addons"));
        QVERIFY(localAddons);
        QCOMPARE(localAddons->items.at(0).downloadBytes(), qint64(0));
        QCOMPARE(localAddons->items.at(0).reusableBytes, qint64(2500));
        QVERIFY(localAddons->items.at(0).description.contains(QString("本地安装包")));

        // 尚未取得安装包：大小未知、单独提示、不计下载。
        InstallGroupInput missing = cached;
        missing.optiFinePackageCached = false;
        missing.optiFinePackageBytes = -1;
        const auto missingGroups = buildInstallGroups(missing);
        const auto *missingAddons = missingGroups.group(QString("addons"));
        QVERIFY(missingAddons);
        QCOMPARE(missingAddons->items.at(0).bytes, qint64(-1));
        QCOMPARE(missingAddons->items.at(0).unknown, 1);
        QCOMPARE(missingAddons->items.at(0).reusable, 0);
        QCOMPARE(missingGroups.expectedDownloadBytes, qint64(9600));
        QCOMPARE(missingGroups.unknownItems, 1);
    }

    void handlesUnknownSizesAndEmptyCategories()
    {
        VersionPreview preview;
        preview.id = QString("1.12.2");
        preview.type = QString("release");
        preview.loaded = true;
        preview.categories = {
            category(QString("客户端"), 1, -1, 0, 0, 1),
            category(QString("依赖库"), 1, -1, 0, 0, 1),
            category(QString("资源对象"), 1, -1, 0, 0, 1),
        };
        preview.unknownItems = 3;
        InstallGroupInput input;
        input.preview = preview;
        const auto groups = buildInstallGroups(input);
        const auto *game = groups.group(QString("game"));
        QVERIFY(game);
        QCOMPARE(game->items.size(), 2);
        QCOMPARE(game->items.at(0).bytes, qint64(-1));
        QVERIFY(game->items.at(0).summaryText().contains(QString("大小未知")));
        QCOMPARE(game->items.at(0).downloadBytes(), qint64(0));
        QCOMPARE(groups.expectedDownloadBytes, qint64(0));
        QCOMPARE(groups.unknownItems, 3);
        QVERIFY(groups.hasUnknown());
        QCOMPARE(groups.totalBytes, qint64(0));
        QVERIFY(!groups.group(QString("reusable")));
        QCOMPARE(groups.groups.size(), 2);  // 只有有内容的游戏本体与游戏资源
        QVERIFY(groups.summaryText().contains(QString("3 项大小未知")));
    }

    void formatsSizes()
    {
        QCOMPARE(formatInstallSize(-1), QString("未知"));
        QCOMPARE(formatInstallSize(0), QString("0 B"));
        QCOMPARE(formatInstallSize(1023), QString("1023 B"));
        QCOMPARE(formatInstallSize(1024), QString("1.0 KB"));
        QCOMPARE(formatInstallSize(1500), QString("1.5 KB"));
        QCOMPARE(formatInstallSize(1024 * 1024), QString("1.0 MB"));
        QCOMPARE(formatInstallSize(1024LL * 1024 * 1024), QString("1.0 GB"));
    }

    // ---------------------------------------------------------------- 清单与预览
    void loadsCatalogAndAutoSelectsLatestRelease()
    {
        Sample sample;
        DownloadController c(sample.catalogSetup(), sample.installSetup());
        QSignalSpy catalogSpy(&c, &DownloadController::catalogChanged);
        QSignalSpy selectionSpy(&c, &DownloadController::selectionChanged);
        QSignalSpy previewSpy(&c, &DownloadController::previewChanged);
        QVERIFY(c.versionModel());
        QVERIFY(c.catalogSourceText().contains(QString("尚未")));
        c.loadCatalog();
        QVERIFY(c.catalogLoading());
        QVERIFY(waitFor([&] { return c.catalogLoaded() && !c.catalogLoading(); }));
        QVERIFY(c.catalogError().isEmpty());
        QVERIFY(!c.catalogEmpty());
        QCOMPARE(c.latestRelease(), QString("1.20.1"));
        QCOMPARE(c.latestSnapshot(), QString("24w14a"));
        QVERIFY(c.catalogSourceText().contains(QString("在线")));
        QVERIFY(catalogSpy.count() >= 2);
        QCOMPARE(c.versionModel()->versionCount(), 7);
        QVERIFY(waitFor([&] { return c.selectedVersionId() == QString("1.20.1"); }));
        QCOMPARE(c.autoVersion(), QString("latestRelease"));
        QVERIFY(waitFor([&] { return c.previewReady(); }));
        QVERIFY(!c.previewLoading());
        QVERIFY(c.previewError().isEmpty());
        QVERIFY(!c.previewBlocked());
        QVERIFY(c.loaderError().isEmpty());
        QVERIFY(selectionSpy.count() >= 1);
        QVERIFY(previewSpy.count() >= 1);

        // 选中版本信息：类型标签、发布日期、最新标记。
        const auto selected = c.selectedVersion();
        QCOMPARE(selected.value(QString("id")).toString(), QString("1.20.1"));
        QCOMPARE(selected.value(QString("tag")).toString(), QString("正式版"));
        QCOMPARE(selected.value(QString("isLatestRelease")).toBool(), true);
        QCOMPARE(selected.value(QString("isLatestSnapshot")).toBool(), false);
        QVERIFY(QRegularExpression(QString("^\\d{4}-\\d{2}-\\d{2}$"))
                    .match(selected.value(QString("releaseDate")).toString())
                    .hasMatch());

        // 预览内容：加载成功、Java 要求、类别与大小。
        const auto preview = c.preview();
        QCOMPARE(preview.value(QString("loaded")).toBool(), true);
        QCOMPARE(preview.value(QString("id")).toString(), QString("1.20.1"));
        QCOMPARE(preview.value(QString("javaDeclared")).toBool(), true);
        QCOMPARE(preview.value(QString("javaMajor")).toInt(), 17);
        QCOMPARE(preview.value(QString("javaComponent")).toString(), QString("java-runtime-gamma"));
        QCOMPARE(preview.value(QString("categories")).toList().size(), 5);
        QVERIFY(preview.value(QString("totalBytes")).toLongLong() > 0);
        QCOMPARE(c.currentPreview().loaded, true);
        QVERIFY(c.installReady());
        QVERIFY(c.installBlockedReason().isEmpty());

        // 版本模型：自动选中不改变行；默认仅正式版展开，分区数量正确。
        QCOMPARE(c.versionModel()->rowCount(), 5);  // 4 个分区头 + 正式版 1 行
        QCOMPARE(c.versionModel()->data(c.versionModel()->index(0), VersionListModel::TypeRole).toString(),
                 QString("header"));
        QCOMPARE(c.versionModel()->rowOfVersion(QString("1.20.1")), 1);
        QCOMPARE(c.versionModel()->data(c.versionModel()->index(1), VersionListModel::LatestReleaseRole).toBool(), true);
    }

    void catalogFailureEmptyAndCancel()
    {
        // 1) 清单读取失败：错误可见、不自动选版本、不可安装。
        {
            Sample sample;
            sample.network.bodies.remove(sample.manifestUrl);
            DownloadController c(sample.catalogSetup(), sample.installSetup());
            c.loadCatalog();
            QVERIFY(waitFor([&] { return !c.catalogLoading() && !c.catalogError().isEmpty(); }));
            QVERIFY(!c.catalogLoaded());
            QVERIFY(!c.catalogEmpty());
            QVERIFY(c.catalogError().contains(QString("404")));
            QVERIFY(c.catalogSourceText().contains(QString("失败")));
            QVERIFY(c.selectedVersionId().isEmpty());
            QVERIFY(!c.previewReady());
            QCOMPARE(c.versionModel()->versionCount(), 0);
            QVERIFY(!c.installReady());
            QVERIFY(!c.installBlockedReason().isEmpty());
            QVERIFY(!c.install());
            QCOMPARE(c.installState(), QString("failed"));
            QVERIFY(!c.installError().isEmpty());
        }
        // 2) 空清单可区分。
        {
            Sample sample;
            sample.clearVersions();
            DownloadController c(sample.catalogSetup(), sample.installSetup());
            c.loadCatalog();
            // 官方清单为空时 loadCatalog 返回错误（"没有可用的版本条目"）：按错误状态展示，
            // 与成功的空清单（catalogEmpty）区分；列表为空且不自动选中版本。
            QVERIFY(waitFor([&] { return !c.catalogLoading() && !c.catalogError().isEmpty(); }));
            QVERIFY(!c.catalogLoaded());
            QVERIFY(!c.catalogEmpty());
            QVERIFY(c.catalogError().contains(QString("没有可用的版本条目")));
            QCOMPARE(c.versionModel()->versionCount(), 0);
            QCOMPARE(c.versionModel()->rowCount(), 0);
            QVERIFY(c.selectedVersionId().isEmpty());
            QVERIFY(!c.previewReady());
        }
        // 3) cancelLoad：作废在途结果；之后可重新加载。
        {
            Sample sample;
            sample.network.jsonDelayMs.insert(sample.manifestUrl, 400);
            DownloadController c(sample.catalogSetup(), sample.installSetup());
            c.loadCatalog();
            QVERIFY(c.catalogLoading());
            c.cancelLoad();
            QVERIFY(!c.catalogLoading());
            QVERIFY(c.catalogError().isEmpty());
            QVERIFY(!c.catalogLoaded());
            QTest::qWait(500);
            QVERIFY(!c.catalogLoaded());
            QVERIFY(c.selectedVersionId().isEmpty());
            QCOMPARE(c.versionModel()->versionCount(), 0);
            sample.network.jsonDelayMs.clear();
            c.loadCatalog();
            QVERIFY(waitFor([&] { return c.catalogLoaded() && !c.catalogLoading(); }));
            QCOMPARE(c.latestRelease(), QString("1.20.1"));
            QCOMPARE(c.versionModel()->versionCount(), 7);
        }
    }

    void selectVersionPreviewAndEpochDiscard()
    {
        Sample sample;
        sample.network.jsonDelayMs.insert(sample.releaseUrl, 500);  // 1.20.1 版本描述慢
        DownloadController c(sample.catalogSetup(), sample.installSetup());
        QSignalSpy previewSpy(&c, &DownloadController::previewChanged);
        c.loadCatalog();
        QVERIFY(waitFor([&] { return c.selectedVersionId() == QString("1.20.1") && c.previewLoading(); }));
        // 慢预览在途时改选 24w14a（快）：旧结果必须被 epoch 丢弃。
        c.selectVersion(QString("24w14a"));
        QVERIFY(waitFor([&] { return c.previewReady(); }));
        QCOMPARE(c.selectedVersionId(), QString("24w14a"));
        QCOMPARE(c.preview().value(QString("id")).toString(), QString("24w14a"));
        QCOMPARE(c.preview().value(QString("type")).toString(), QString("snapshot"));
        QCOMPARE(c.selectedVersion().value(QString("tag")).toString(), QString("快照"));
        QCOMPARE(c.autoVersion(), QString());  // 手动选择后不再跟随自动安装
        QTest::qWait(700);  // 等慢的 1.20.1 结果返回
        QVERIFY(c.previewReady());
        QCOMPARE(c.preview().value(QString("id")).toString(), QString("24w14a"));
        QCOMPARE(c.selectedVersionId(), QString("24w14a"));
        QVERIFY(previewSpy.count() >= 2);

        // 自动安装切换：最新快照 / 最新正式版。
        c.setAutoVersion(QString("latestSnapshot"));
        QCOMPARE(c.autoVersion(), QString("latestSnapshot"));
        QCOMPARE(c.selectedVersionId(), QString("24w14a"));
        c.setAutoVersion(QString("latestRelease"));
        QCOMPARE(c.autoVersion(), QString("latestRelease"));
        QVERIFY(waitFor([&] { return c.selectedVersionId() == QString("1.20.1"); }));
        QVERIFY(waitFor([&] { return c.previewReady(); }, 5000));
        QCOMPARE(c.preview().value(QString("id")).toString(), QString("1.20.1"));

        // 未知版本号被忽略。
        c.selectVersion(QString("no-such-version"));
        QCOMPARE(c.selectedVersionId(), QString("1.20.1"));
    }

    void loaderFamiliesBuildsAndSelection()
    {
        Sample sample;
        sample.addLoaderFixtures();
        DownloadController c(sample.catalogSetup(), sample.installSetup());
        c.loadCatalog();
        QVERIFY(waitFor([&] { return c.previewReady() && !c.loadersLoading() && !c.optiFineLoading(); }));

        // 族顺序：原版、Forge、NeoForge、Fabric、Quilt、OptiFine、LiteLoader、Legacy Fabric。
        const auto families = c.loaderFamilies();
        QCOMPARE(families.size(), 8);
        QStringList keys;
        QVariantMap fabric;
        QVariantMap forge;
        QVariantMap neoforge;
        QVariantMap optifine;
        for (const auto &value : families) {
            const auto map = value.toMap();
            keys << map.value(QString("key")).toString();
            if (map.value(QString("key")).toString() == QString("fabric")) fabric = map;
            if (map.value(QString("key")).toString() == QString("forge")) forge = map;
            if (map.value(QString("key")).toString() == QString("neoforge")) neoforge = map;
            if (map.value(QString("key")).toString() == QString("optifine")) optifine = map;
        }
        QCOMPARE(keys, QStringList({QString("none"), QString("forge"), QString("neoforge"),
                                    QString("fabric"), QString("quilt"), QString("optifine"),
                                    QString("liteloader"), QString("legacyfabric")}));
        QCOMPARE(families.at(0).toMap().value(QString("name")).toString(), QString("原版"));

        // Fabric：3 个构建；稳定版不带「测试版」，非稳定版带「测试版」；上限 25。
        QVERIFY(fabric.value(QString("available")).toBool());
        QCOMPARE(fabric.value(QString("name")).toString(), QString("Fabric Loader"));
        QCOMPARE(fabric.value(QString("selected")).toBool(), false);
        const auto fabricEntries = fabric.value(QString("entries")).toList();
        QCOMPARE(fabricEntries.size(), 3);
        bool foundStable = false;
        bool foundBeta = false;
        for (const auto &entryValue : fabricEntries) {
            const auto entry = entryValue.toMap();
            const auto build = entry.value(QString("build")).toString();
            const auto label = entry.value(QString("label")).toString();
            if (build == QString("0.20.1")) {
                foundStable = true;
                QVERIFY(label.startsWith(QString("Fabric Loader 0.20.1")));
                QCOMPARE(entry.value(QString("stable")).toBool(), true);
            }
            if (build == QString("0.20.0")) {
                foundBeta = true;
                QVERIFY(label.contains(QString("（测试版）")));
                QCOMPARE(entry.value(QString("stable")).toBool(), false);
            }
        }
        QVERIFY(foundStable);
        QVERIFY(foundBeta);
        QVERIFY(fabric.value(QString("status")).toString().contains(QString("3 个可用构建")));

        // Forge：官方推荐构建 47.4.32 带「推荐」；上限 200；状态含 Java 与 zlib 提示。
        QVERIFY(forge.value(QString("available")).toBool());
        const auto forgeEntries = forge.value(QString("entries")).toList();
        QVERIFY(forgeEntries.size() >= 2);
        QVERIFY(forgeEntries.size() <= 200);
        bool foundRecommended = false;
        for (const auto &entryValue : forgeEntries) {
            const auto entry = entryValue.toMap();
            if (entry.value(QString("recommended")).toBool()) {
                foundRecommended = true;
                QCOMPARE(entry.value(QString("build")).toString(), QString("47.4.32"));
                QVERIFY(entry.value(QString("label")).toString().contains(QString("（推荐）")));
            }
        }
        QVERIFY(foundRecommended);
        QCOMPARE(forge.value(QString("recommendedBuild")).toString(), QString("47.4.32"));
        QVERIFY(c.loaderStatus().contains(QString("官方推荐")));
        QVERIFY(c.loaderStatus().contains(QString("zlib")));
        QVERIFY(c.loaderStatus().contains(QString("Fabric Loader：3 个可用构建")));
        // 未提供数据的族给出说明性错误。
        QVERIFY(!neoforge.value(QString("available")).toBool());
        QVERIFY(!neoforge.value(QString("error")).toString().isEmpty());
        QVERIFY(c.loaderStatus().contains(QString("NeoForge")));
        // OptiFine 作为族列出：条目带兼容标签。
        QVERIFY(optifine.value(QString("available")).toBool());
        QVERIFY(optifine.value(QString("entries")).toList().size() >= 2);

        // 选择 Fabric：默认取最新稳定构建；预览带上加载器信息；分组出现附加组件。
        QVERIFY(c.selectLoaderFamily(QString("fabric")));
        QCOMPARE(c.loaderFamily(), QString("fabric"));
        QCOMPARE(c.loaderFamilyName(), QString("Fabric Loader"));
        QCOMPARE(c.loaderBuild(), QString("0.20.1"));
        QVERIFY(waitFor([&] { return c.previewReady() && c.currentPreview().loaderFamily == QString("Fabric Loader"); }));
        QVERIFY(c.loaderError().isEmpty());
        QCOMPARE(c.currentPreview().loaderBuild, c.loaderBuild());
        QVERIFY(!c.preview().value(QString("loaderFullId")).toString().isEmpty());
        bool hasAddons = false;
        for (const auto &groupValue : c.installGroups()) {
            const auto group = groupValue.toMap();
            if (group.value(QString("key")).toString() != QString("addons")) continue;
            hasAddons = true;
            QStringList itemKeys;
            for (const auto &itemValue : group.value(QString("items")).toList())
                itemKeys << itemValue.toMap().value(QString("key")).toString();
            QVERIFY(itemKeys.contains(QString("loader")));
            QVERIFY(itemKeys.contains(QString("loader-libs")));
            QVERIFY(itemKeys.contains(QString("loader-meta")));
        }
        QVERIFY(hasAddons);
        const auto confirmation = c.confirmation();
        QCOMPARE(confirmation.value(QString("loaderKind")).toString(), QString("fabric"));
        QCOMPARE(confirmation.value(QString("loaderFamily")).toString(), QString("Fabric Loader"));
        QCOMPARE(confirmation.value(QString("loaderBuild")).toString(), QString("0.20.1"));
        QVERIFY(confirmation.value(QString("loaderNote")).toString().contains(QString("Fabric API")));
        QVERIFY(c.confirmationText().contains(QString("模组加载器：Fabric Loader 0.20.1")));
        QVERIFY(c.confirmationText().contains(QString("Fabric API")));
        QVERIFY(c.installReady());

        // 不在构建列表里的构建被拒绝；有效的可选。
        QVERIFY(!c.selectLoaderBuild(QString("9.9.9")));
        QCOMPARE(c.loaderBuild(), QString("0.20.1"));
        // 列表内但上游没有对应构建数据（fixture 只提供 0.20.1）：预览给出加载器错误并阻止安装。
        QVERIFY(c.selectLoaderBuild(QString("0.20.0")));
        QCOMPARE(c.loaderBuild(), QString("0.20.0"));
        QVERIFY(waitFor([&] { return !c.previewLoading() && !c.loaderError().isEmpty(); }));
        QVERIFY(!c.installReady());
        QVERIFY(c.installBlockedReason().contains(QString("加载器不可用")));
        QVERIFY(c.selectLoaderBuild(QString("0.20.1")));
        QVERIFY(waitFor([&] { return c.previewReady() && c.loaderError().isEmpty() && c.installReady(); }));

        // 切回原版：加载器类别与附加组件消失。
        QVERIFY(c.selectLoaderFamily(QString("none")));
        QCOMPARE(c.loaderFamily(), QString("none"));
        QCOMPARE(c.loaderFamilyName(), QString("原版"));
        QVERIFY(waitFor([&] { return c.previewReady() && c.currentPreview().loaderFamily.isEmpty(); }));
        for (const auto &groupValue : c.installGroups()) {
            QVERIFY(groupValue.toMap().value(QString("key")).toString() != QString("addons"));
        }
        QVERIFY(c.confirmationText().contains(QString("模组加载器：无（只安装原版）")));
        QVERIFY(c.installReady());
    }

    void optiFineSelectionAndPackageValidation()
    {
        Sample sample;
        sample.addLoaderFixtures();
        DownloadController c(sample.catalogSetup(), sample.installSetup());
        c.loadCatalog();
        QVERIFY(waitFor([&] { return c.previewReady() && !c.optiFineLoading() && !c.loadersLoading(); }));

        // 官方下载页为 1.20.1 列出的发行版（HD_U_I6 / HD_U_I5），带兼容标签与推荐标记。
        const auto builds = c.optiFineBuilds();
        QVERIFY(builds.size() >= 2);
        bool foundI6 = false;
        bool foundRecommended = false;
        for (const auto &value : builds) {
            const auto map = value.toMap();
            if (map.value(QString("build")).toString() == QString("HD_U_I6")) {
                foundI6 = true;
                QVERIFY(map.value(QString("label")).toString().startsWith(QString("OptiFine HD U I6")));
                QCOMPARE(map.value(QString("installable")).toBool(), true);
                QCOMPARE(map.value(QString("compatibilityKey")).toString(), QString("compatible"));
                QCOMPARE(map.value(QString("fileName")).toString(), QString("OptiFine_1.20.1_HD_U_I6.jar"));
            }
            if (map.value(QString("recommended")).toBool()) foundRecommended = true;
        }
        QVERIFY(foundI6);
        QVERIFY(foundRecommended);

        // 选择 HD_U_I6：独立安装兼容；尚无本地包时给出官网指导并阻止安装。
        QVERIFY(c.selectOptiFine(QString("HD_U_I6")));
        QVERIFY(c.optiFineEnabled());
        QCOMPARE(c.optiFineBuild(), QString("HD_U_I6"));
        QCOMPARE(c.loaderFamily(), QString("optifine"));
        QCOMPARE(c.optiFineCompatibility().value(QString("status")).toString(), QString("compatible"));
        QVERIFY(c.optiFineCompatibility().value(QString("installable")).toBool());
        QVERIFY(c.optiFineCompatibility().value(QString("summary")).toString().contains(QString("独立安装")));
        QVERIFY(c.optiFineStatus().contains(QString("独立安装")));
        QVERIFY2(c.optiFineCompatibility().value(QString("label")).toString().contains(QString("兼容")),
                 qPrintable(c.optiFineStatus()));
        QVERIFY(c.optiFinePageUrl().contains(QString("optifine.net")));
        QVERIFY(c.optiFineGuidance().contains(QString("optifine.net")));
        QVERIFY(c.optiFineGuidance().contains(QString("OptiFine_1.20.1_HD_U_I6.jar")));
        QVERIFY(!c.optiFinePackageReady());
        QVERIFY(!c.installReady());
        QVERIFY(c.installBlockedReason().contains(QString("官方下载页")));
        // 没有本地包时 install() 被拦下，不写任何文件。
        QVERIFY(!c.install());
        QCOMPARE(c.installState(), QString("failed"));
        QVERIFY(!c.installError().isEmpty());
        QVERIFY(!QFileInfo::exists(sample.managedFile(QString("versions/1.20.1/1.20.1.jar"))));

        // 找不到的本地安装包：问题说明。
        QVERIFY(!c.selectOptiFinePackage(QString("/no/such/OptiFine_1.20.1_HD_U_I6.jar")));
        QVERIFY(!c.optiFinePackageReady());
        QVERIFY(c.optiFinePackageProblem().contains(QString("找不到所选 OptiFine 安装包")));
        QVERIFY(!c.installReady());

        // 合法本地包：核对通过；计入分组（本地包不下载，计可复用）；确认数据含 OptiFine。
        const QString packagePath = fixturePath(QString("optifine/OptiFine_1.20.1_HD_U_I6.synthetic.jar"));
        QVERIFY(QFileInfo::exists(packagePath));
        QVERIFY(c.selectOptiFinePackage(packagePath));
        QVERIFY(c.optiFinePackageReady());
        QVERIFY(c.optiFinePackageProblem().isEmpty());
        QVERIFY(c.optiFinePackageMessage().contains(QString("已核对本地安装包")));
        QVERIFY(c.installReady());
        bool foundOptiFineItem = false;
        for (const auto &groupValue : c.installGroups()) {
            const auto group = groupValue.toMap();
            if (group.value(QString("key")).toString() != QString("addons")) continue;
            for (const auto &itemValue : group.value(QString("items")).toList()) {
                const auto item = itemValue.toMap();
                if (item.value(QString("key")).toString() != QString("optifine")) continue;
                foundOptiFineItem = true;
                QCOMPARE(item.value(QString("name")).toString(), QString("OptiFine 安装包"));
                QCOMPARE(item.value(QString("bytes")).toLongLong(), QFileInfo(packagePath).size());
                QCOMPARE(item.value(QString("downloadBytes")).toLongLong(), qint64(0));
                QCOMPARE(item.value(QString("reusable")).toInt(), 1);
                QVERIFY(item.value(QString("description")).toString().contains(QString("本地安装包")));
            }
        }
        QVERIFY(foundOptiFineItem);
        QVERIFY(c.installSummary().value(QString("expectedDownloadBytes")).toLongLong() > 0);
        // Java 运行时大小未知，单独提示。
        QVERIFY(c.installSummary().value(QString("unknownItems")).toInt() >= 1);
        const auto confirmation = c.confirmation();
        QCOMPARE(confirmation.value(QString("optiFineEnabled")).toBool(), true);
        QCOMPARE(confirmation.value(QString("optiFineBuild")).toString(), QString("HD_U_I6"));
        QCOMPARE(confirmation.value(QString("optiFinePackageText")).toString(), packagePath);
        QCOMPARE(confirmation.value(QString("optiFineCompatibilityKey")).toString(), QString("compatible"));
        QVERIFY(confirmation.value(QString("text")).toString().contains(QString("OptiFine：OptiFine HD U I6（独立安装；兼容")));
        QVERIFY(c.confirmationText().contains(QString("OptiFine 安装包：") + packagePath));

        // 清除本地包：回到指导文案；清除 OptiFine 后可安装。
        QVERIFY(c.selectOptiFinePackage(QString()));
        QVERIFY(!c.optiFinePackageReady());
        QVERIFY(!c.installReady());
        QVERIFY(c.selectOptiFine(QString()));
        QVERIFY(!c.optiFineEnabled());
        QCOMPARE(c.loaderFamily(), QString("none"));
        QVERIFY(waitFor([&] { return c.installReady(); }));

        // Fabric + OptiFine：发布方没有兼容依据 -> 依据不足，阻止安装。
        QVERIFY(c.selectLoaderFamily(QString("fabric")));
        QVERIFY(waitFor([&] { return c.previewReady() && c.currentPreview().loaderFamily == QString("Fabric Loader"); }));
        QVERIFY(c.selectOptiFine(QString("HD_U_I6")));
        QCOMPARE(c.optiFineCompatibility().value(QString("status")).toString(), QString("insufficient"));
        QVERIFY(!c.optiFineCompatibility().value(QString("installable")).toBool());
        QVERIFY(!c.installReady());
        QVERIFY(c.installBlockedReason().contains(QString("依据不足")));
        QVERIFY(!c.install());
        QCOMPARE(c.installState(), QString("failed"));
        QVERIFY(c.installError().contains(QString("依据不足")));
        QVERIFY(c.selectOptiFine(QString()));
        QVERIFY(!c.optiFineEnabled());
        QVERIFY(waitFor([&] { return c.installReady(); }));
        QCOMPARE(c.loaderFamily(), QString("fabric"));
    }

    void noMatchingLoadersAndOptiFineHints()
    {
        Sample sample;
        sample.addLoaderFixtures();  // 只提供 1.20.1 的加载器与 OptiFine 数据
        DownloadController c(sample.catalogSetup(), sample.installSetup());
        c.loadCatalog();
        QVERIFY(waitFor([&] { return c.previewReady() && !c.loadersLoading() && !c.optiFineLoading(); }));
        c.selectVersion(QString("24w14a"));
        QVERIFY(waitFor([&] { return c.previewReady() && !c.loadersLoading() && !c.optiFineLoading(); }));
        QCOMPARE(c.loaderFamily(), QString("none"));
        // 无匹配提示：状态里带各族名称与错误说明。
        QVERIFY(c.loaderStatus().contains(QString("Fabric Loader")));
        QVERIFY(c.loaderStatus().contains(QString("Forge")));
        QVariantMap fabric;
        for (const auto &value : c.loaderFamilies()) {
            const auto map = value.toMap();
            if (map.value(QString("key")).toString() == QString("fabric")) fabric = map;
        }
        QVERIFY(!fabric.value(QString("available")).toBool());
        QVERIFY(fabric.value(QString("error")).toString().contains(QString("Fabric Loader")));
        // OptiFine：下载页没有为 24w14a 列出兼容发行版。
        QVERIFY(c.optiFineBuilds().isEmpty());
        QVERIFY2(c.optiFineStatus().contains(QString("24w14a")), qPrintable(c.optiFineStatus()));
        QVERIFY(c.installReady());  // 原版仍可安装
        QVERIFY(c.installBlockedReason().isEmpty());
    }

    void confirmationAndGroupsReflectSelection()
    {
        Sample sample;
        DownloadController c(sample.catalogSetup(), sample.installSetup());
        c.loadCatalog();
        QVERIFY(waitFor([&] { return c.previewReady(); }));
        const auto confirmation = c.confirmation();
        QCOMPARE(confirmation.value(QString("versionId")).toString(), QString("1.20.1"));
        QCOMPARE(confirmation.value(QString("versionType")).toString(), QString("release"));
        QCOMPARE(confirmation.value(QString("versionTag")).toString(), QString("正式版"));
        QCOMPARE(confirmation.value(QString("sourceModeKey")).toString(), QString("auto"));
        QVERIFY(confirmation.value(QString("sourceModeName")).toString().contains(QString("自动")));
        QCOMPARE(confirmation.value(QString("sourceLocked")).toBool(), false);
        QCOMPARE(confirmation.value(QString("gameRoot")).toString(), sample.installRoot);
        QCOMPARE(confirmation.value(QString("javaRoot")).toString(), sample.javaRoot);
        QCOMPARE(confirmation.value(QString("loaderFamily")).toString(), QString());
        QCOMPARE(confirmation.value(QString("loaderText")).toString(), QString("无（只安装原版）"));
        QCOMPARE(confirmation.value(QString("optiFineEnabled")).toBool(), false);
        QCOMPARE(confirmation.value(QString("javaDeclared")).toBool(), true);
        QCOMPARE(confirmation.value(QString("javaReusable")).toBool(), true);
        QVERIFY(confirmation.value(QString("javaText")).toString().contains(QString("复用本机 Java 17.0.2")));
        QVERIFY(confirmation.value(QString("expectedDownloadBytes")).toLongLong() > 0);
        QCOMPARE(confirmation.value(QString("reusableBytes")).toLongLong(), qint64(0));
        QVERIFY(confirmation.value(QString("groupSummaries")).toStringList().size() >= 3);
        const auto text = confirmation.value(QString("text")).toString();
        QVERIFY(text.contains(QString("版本：1.20.1（正式版）")));
        QVERIFY(text.contains(QString("下载源：")));
        QVERIFY(text.contains(QString("安装位置：")));
        QVERIFY(text.contains(QString("模组加载器：无（只安装原版）")));
        QVERIFY(text.contains(QString("预计下载：")));
        QVERIFY(text.contains(QString("已可复用 0 B")));
        QVERIFY(text.contains(QString("Java：复用本机 Java 17.0.2")));
        QVERIFY(text.contains(QString("确认后开始下载、校验与安装")));
        QCOMPARE(c.confirmationText(), text);

        // 安装分组：游戏本体/游戏资源/运行环境；运行环境含合成的 Java 运行时（未知大小、可复用）。
        const auto summary = c.installSummary();
        QVERIFY(summary.value(QString("expectedDownloadBytes")).toLongLong() > 0);
        QCOMPARE(summary.value(QString("reusableBytes")).toLongLong(), qint64(0));
        QCOMPARE(summary.value(QString("unknownItems")).toInt(), 1);
        QVERIFY(summary.value(QString("summaryText")).toString().contains(QString("预计下载")));
        QVERIFY(summary.value(QString("summaryText")).toString().contains(QString("1 项大小未知")));
        QVERIFY(!c.installGroupsData().group(QString("reusable")));
        const auto *runtime = c.installGroupsData().group(QString("runtime"));
        QVERIFY(runtime);
        QCOMPARE(runtime->items.size(), 2);
        const auto *java = c.installGroupsData().item(QString("java"));
        QVERIFY(java);
        QCOMPARE(java->unknown, 1);
        QCOMPARE(java->reusable, 1);
        QCOMPARE(java->bytes, qint64(-1));
        QVERIFY(java->description.contains(QString("复用本机 Java")));
    }

    void previewReuseShowsReusableGroup()
    {
        Sample sample;
        // 现有游戏目录里已有通过校验的客户端与一个资源对象：预览与分组应按可复用统计。
        writeFile(sample.reuseRoot + QString("/versions/1.20.1/1.20.1.jar"), sample.client);
        const auto hashA = QString::fromLatin1(digest(sample.assetA));
        writeFile(sample.reuseRoot + QString("/assets/objects/") + hashA.left(2) + QLatin1Char('/') + hashA,
                  sample.assetA);
        // 预览按现有游戏目录里的资源索引统计资源对象可复用情况。
        writeFile(sample.reuseRoot + QString("/assets/indexes/5.json"), sample.indexBody);
        DownloadController c(sample.catalogSetup(), sample.installSetup());
        c.loadCatalog();
        QVERIFY(waitFor([&] { return c.previewReady(); }));
        QVERIFY(c.currentPreview().reusableBytes > 0);
        const auto summary = c.installSummary();
        QVERIFY(summary.value(QString("reusableBytes")).toLongLong() > 0);
        QVERIFY(summary.value(QString("reusableFiles")).toInt() >= 2);
        QVERIFY(summary.value(QString("summaryText")).toString().contains(QString("已可复用")));
        const auto *reusable = c.installGroupsData().group(QString("reusable"));
        QVERIFY(reusable);
        QVERIFY(reusable->items.size() >= 2);
        QVERIFY(c.installGroupsData().group(QString("game"))->reusable >= 1);
        QVERIFY(c.installGroupsData().group(QString("assets"))->reusable >= 1);
        QVERIFY(c.confirmation().value(QString("reusableBytes")).toLongLong() > 0);
        QVERIFY(c.confirmation().value(QString("text")).toString().contains(QString("已可复用")));
        // 预计下载 = 已知大小合计 - 可复用（Java 大小未知不计入）。
        const qint64 expected = summary.value(QString("expectedDownloadBytes")).toLongLong();
        const qint64 total = summary.value(QString("totalBytes")).toLongLong();
        QCOMPARE(expected, total - summary.value(QString("reusableBytes")).toLongLong());
    }

    // ---------------------------------------------------------------- 安装流程
    void installsVanillaAndReportsInFlightProgress()
    {
        Sample sample;
        // 客户端下载放慢到 1.2 s 并分步上报在途字节；其余文件快速完成。
        sample.network.slowTimes.insert(sample.clientUrl, 1);
        sample.network.slowTotalMs.insert(sample.clientUrl, 1200);
        DownloadController c(sample.catalogSetup(), sample.installSetup());
        c.setDownloadOptions(quickOptions(1));
        QSignalSpy finishedSpy(&c, &DownloadController::installFinished);
        QSignalSpy successSpy(&c, &DownloadController::installSucceeded);
        QSignalSpy stateSpy(&c, &DownloadController::installStateChanged);
        bool sawInFlight = false;
        bool sawInFlightText = false;
        bool sawPercent = false;
        int progressSignals = 0;
        connect(&c, &DownloadController::progressChanged, &c, [&] {
            ++progressSignals;
            if (c.progressBytesInFlight() > 0) {
                sawInFlight = true;
                if (c.progressValue() > 0.0 && c.progressValue() <= 1.0) sawPercent = true;
            }
            if (c.progressText().contains(QString("在途"))) sawInFlightText = true;
        });
        c.loadCatalog();
        QVERIFY(waitFor([&] { return c.previewReady(); }));
        QVERIFY(c.installReady());
        QVERIFY(c.install());
        QVERIFY(c.installing());
        QCOMPARE(c.installState(), QString("running"));
        QVERIFY(c.installStatusText().contains(QString("正在准备安装")));
        QVERIFY(waitFor([&] { return c.installState() == QString("succeeded") && !c.installing(); }, 15000));

        // 结果：成功、installed 信息、来源统计与完成摘要。
        QCOMPARE(finishedSpy.count(), 1);
        QCOMPARE(finishedSpy.at(0).at(0).toBool(), true);
        QCOMPARE(successSpy.count(), 1);
        const auto result = c.installResult();
        QCOMPARE(result.value(QString("ok")).toBool(), true);
        QCOMPARE(result.value(QString("cancelled")).toBool(), false);
        QCOMPARE(result.value(QString("installed")).toBool(), true);
        QCOMPARE(result.value(QString("versionId")).toString(), QString("1.20.1"));
        QCOMPARE(result.value(QString("versionDirectory")).toString(), sample.installRoot + QString("/versions/1.20.1"));
        QCOMPARE(result.value(QString("files")).toInt(), 7);
        QCOMPARE(result.value(QString("downloaded")).toInt(), 5);
        QCOMPARE(result.value(QString("reused")).toInt(), 2);
        QVERIFY(result.value(QString("sourceSummary")).toString().contains(QString("官方源")));
        QCOMPARE(result.value(QString("javaValid")).toBool(), true);
        QCOMPARE(result.value(QString("javaReused")).toBool(), true);
        QCOMPARE(result.value(QString("javaVersion")).toString(), QString("17.0.2"));
        QCOMPARE(c.installSummaryText().contains(QString("已安装 1.20.1")), true);
        QVERIFY(c.installSummaryText().contains(QString("来源：")));
        QVERIFY(c.installError().isEmpty());
        QVERIFY(c.installRecoveryActions().isEmpty());
        QVERIFY(c.pausedFiles().isEmpty());
        QCOMPARE(c.installGated(), false);
        QVERIFY(c.installReady());  // 可再次安装/重新安装

        // 文件真实落盘且内容校验正确。
        QCOMPARE(readFile(sample.managedFile(QString("versions/1.20.1/1.20.1.jar"))), sample.client);
        QCOMPARE(readFile(sample.managedFile(QString("libraries/com/example/example/1.0/example-1.0.jar"))), sample.library);
        QCOMPARE(readFile(sample.managedFile(QString("assets/indexes/5.json"))), sample.indexBody);
        QCOMPARE(readFile(sample.managedFile(QString("assets/log_configs/client-1.12.xml"))), sample.logging);
        QCOMPARE(readFile(sample.managedFile(QString("versions/1.20.1/1.20.1.json"))), sample.releaseBody);
        QVERIFY(!QFileInfo::exists(sample.managedFile(QString("versions/1.20.1/1.20.1.jar.part"))));
        // 已安装标记写到版本列表模型上。
        const int row = c.versionModel()->rowOfVersion(QString("1.20.1"));
        QVERIFY(row >= 0);
        QCOMPARE(c.versionModel()->data(c.versionModel()->index(row), VersionListModel::InstalledRole).toBool(), true);

        // 进度：约 100 ms 节流、含在途字节、结束时归零并完成。
        QVERIFY2(sawInFlight, "安装过程中应收到 progressBytesInFlight > 0 的进度信号");
        QVERIFY2(sawInFlightText, "进度文本应含在途字节");
        QVERIFY2(sawPercent, "进度比例应把在途字节计入");
        QVERIFY(progressSignals >= 2);
        QVERIFY2(progressSignals <= 80, qPrintable(QString::number(progressSignals)));
        QCOMPARE(c.progressPhase(), QString("安装完成"));
        QCOMPARE(c.progressValue(), 1.0);
        QCOMPARE(c.progressBytesInFlight(), qint64(0));
        QCOMPARE(c.progressFilesCompleted(), 7);
        QCOMPARE(c.progressFilesTotal(), 7);
        QVERIFY(c.progressText().contains(QString("安装完成")));
        QVERIFY(c.progressSourceSummary().contains(QString("官方源")));
        QVERIFY(stateSpy.count() >= 2);

        // 第二次安装：全部复用，不再下载。
        const int downloadsBefore = sample.network.downloadUrls.size();
        QVERIFY(c.install());
        QVERIFY(waitFor([&] { return c.installState() == QString("succeeded") && !c.installing(); }, 15000));
        QCOMPARE(c.installResult().value(QString("downloaded")).toInt(), 0);
        QCOMPARE(c.installResult().value(QString("reused")).toInt(), 7);
        QCOMPARE(c.installResult().value(QString("downloadedBytes")).toLongLong(), qint64(0));
        QCOMPARE(sample.network.downloadUrls.size(), downloadsBefore);
    }

    void changedDirectoryDropsOldRetryAndInstallsIntoDisplayedRoot()
    {
        Sample sample;
        sample.network.corruptTimes.insert(sample.libraryUrl, 2);
        auto setup = sample.installSetup();
        DownloadController c(sample.catalogSetup(), setup);
        c.setDownloadOptions(quickOptions(1));
        c.loadCatalog();
        QVERIFY(waitFor([&] { return c.previewReady(); }));
        QVERIFY(c.install());
        QVERIFY(waitFor([&] { return c.installState() == "failed"; }, 15000));

        QTemporaryDir other;
        QVERIFY(other.isValid());
        setup.gameRoot = other.filePath("我的游戏");
        c.setInstallSetup(setup);
        QVERIFY(!c.retryInstall());
        QVERIFY(c.installResult().isEmpty());
        QVERIFY(waitFor([&] { return c.previewReady() && c.installReady(); }));
        QCOMPARE(c.confirmation().value("gameRoot").toString(), setup.gameRoot);
        QVERIFY(c.install());
        QVERIFY(waitFor([&] { return c.installState() == "succeeded"; }, 15000));
        const QString lib = "libraries/com/example/example/1.0/example-1.0.jar";
        QCOMPARE(readFile(setup.gameRoot + "/" + lib), sample.library);
        QVERIFY(!QFileInfo::exists(sample.managedFile(lib)));
    }

    void installFailureReportsErrorAndRetryRecovers()
    {
        Sample sample;
        // 依赖库前两次返回损坏内容（首次安装：每源重试 1 次仍失败）；之后重试可得正确内容。
        sample.network.corruptTimes.insert(sample.libraryUrl, 2);
        DownloadController c(sample.catalogSetup(), sample.installSetup());
        c.setDownloadOptions(quickOptions(1));
        QSignalSpy failedSpy(&c, &DownloadController::installFailed);
        QSignalSpy successSpy(&c, &DownloadController::installSucceeded);
        QSignalSpy finishedSpy(&c, &DownloadController::installFinished);
        c.loadCatalog();
        QVERIFY(waitFor([&] { return c.previewReady(); }));
        QVERIFY(c.installReady());
        QVERIFY(c.install());
        QVERIFY(waitFor([&] { return c.installState() == QString("failed") && !c.installing(); }, 15000));
        QCOMPARE(failedSpy.count(), 1);
        QCOMPARE(successSpy.count(), 0);
        QCOMPARE(finishedSpy.count(), 1);
        QCOMPARE(finishedSpy.at(0).at(0).toBool(), false);
        QVERIFY(!c.installError().isEmpty());
        QVERIFY(c.installError().contains(QString("校验")) || c.installError().contains(QString("未完成"))
                || c.installError().contains(QString("失败")));
        QVERIFY(!c.installResult().value(QString("ok")).toBool());
        QCOMPARE(c.installResult().value(QString("cancelled")).toBool(), false);
        QVERIFY(!c.installResult().value(QString("failures")).toStringList().isEmpty());
        QVERIFY(!c.installRecoveryActions().isEmpty());
        QVERIFY(c.installStatusText().contains(c.installError()));
        // 独立文件继续完成；失败文件不发布成目标。
        QVERIFY(QFileInfo::exists(sample.managedFile(QString("versions/1.20.1/1.20.1.jar"))));
        QVERIFY(!QFileInfo::exists(sample.managedFile(QString("libraries/com/example/example/1.0/example-1.0.jar"))));
        QVERIFY(c.installReady());

        // 重试同一份清单：已校验文件复用，只补依赖库。
        QVERIFY(c.retryInstall());
        QVERIFY(waitFor([&] { return c.installState() == QString("succeeded") && !c.installing(); }, 15000));
        QCOMPARE(successSpy.count(), 1);
        QCOMPARE(failedSpy.count(), 1);
        QCOMPARE(c.installResult().value(QString("ok")).toBool(), true);
        QVERIFY(c.installResult().value(QString("reused")).toInt() >= 4);
        QCOMPARE(readFile(sample.managedFile(QString("libraries/com/example/example/1.0/example-1.0.jar"))), sample.library);
        QVERIFY(c.installError().isEmpty());
        QVERIFY(c.installRecoveryActions().isEmpty());
    }

    void installCancelKeepsPartAndResumes()
    {
        Sample sample;
        // 客户端下载慢（1.2 s）；取消时 fetch 返回已收到的前缀内容，应保留成 .part 断点。
        sample.network.slowTimes.insert(sample.clientUrl, 1);
        sample.network.slowTotalMs.insert(sample.clientUrl, 1200);
        DownloadController c(sample.catalogSetup(), sample.installSetup());
        c.setDownloadOptions(quickOptions(0));
        QSignalSpy cancelledSpy(&c, &DownloadController::installCancelled);
        QSignalSpy successSpy(&c, &DownloadController::installSucceeded);
        c.loadCatalog();
        QVERIFY(waitFor([&] { return c.previewReady(); }));
        QVERIFY(c.install());
        QVERIFY(waitFor([&] { return c.installing() && c.progressBytesInFlight() > 0; }, 5000));
        c.cancel();
        QVERIFY(c.cancelling());
        QVERIFY(waitFor([&] { return c.installState() == QString("cancelled") && !c.installing(); }, 10000));
        QCOMPARE(cancelledSpy.count(), 1);
        QCOMPARE(successSpy.count(), 0);
        QVERIFY(!c.cancelling());
        QCOMPARE(c.installResult().value(QString("cancelled")).toBool(), true);
        QCOMPARE(c.installResult().value(QString("ok")).toBool(), false);
        QCOMPARE(c.installSummaryText(), QString("已取消，可续传"));
        QVERIFY(c.installStatusText().contains(QString("已取消，可续传")));
        QVERIFY(c.installError().isEmpty());
        QVERIFY(c.pausedFiles().isEmpty());
        QVERIFY(c.installReady());  // 可再次安装/续传

        // 断点保留：.part 与 sidecar 存在且内容不完整；目标文件尚未发布。
        const QString target = sample.managedFile(QString("versions/1.20.1/1.20.1.jar"));
        const QString part = target + QString(".part");
        QVERIFY2(QFileInfo::exists(part), qPrintable(part));
        QVERIFY(QFileInfo::exists(part + QString(".meta")));
        const qint64 partSize = QFileInfo(part).size();
        QVERIFY(partSize > 0);
        QVERIFY(partSize < sample.client.size());
        QCOMPARE(readFile(part), sample.client.left(static_cast<int>(partSize)));
        QVERIFY(!QFileInfo::exists(target));
        QCOMPARE(c.progressBytesInFlight(), qint64(0));
        QCOMPARE(c.progressPhase(), QString("已取消"));

        // 再次安装：从断点续传（fetch 收到 offset > 0），完成后由 .part 激活成目标文件。
        QVERIFY(c.retryInstall());
        QVERIFY(waitFor([&] { return c.installState() == QString("succeeded") && !c.installing(); }, 15000));
        QCOMPARE(successSpy.count(), 1);
        QCOMPARE(cancelledSpy.count(), 1);
        QCOMPARE(c.installResult().value(QString("ok")).toBool(), true);
        QCOMPARE(readFile(target), sample.client);
        QVERIFY(!QFileInfo::exists(part));
        QVERIFY(!QFileInfo::exists(part + QString(".meta")));
        // 已校验的其余文件复用；取消的客户端由再次安装补齐。
        QVERIFY(c.installResult().value(QString("reused")).toInt() >= 5);
        QVERIFY(QFileInfo::exists(sample.managedFile(QString("libraries/com/example/example/1.0/example-1.0.jar"))));
        QVERIFY(c.installError().isEmpty());
        QCOMPARE(c.progressPhase(), QString("安装完成"));
        QCOMPARE(c.progressValue(), 1.0);
        // 小文件（低于分块阈值）取消后再次安装也必须从 .part 断点续传，而不是把单连接
        // 已写入的前缀误当成分块残留后从头重下（download.cpp 曾把 offset 归零）。
        const auto clientOffsets = sample.network.resumeOffsets.value(sample.clientUrl);
        bool resumedFromPart = false;
        for (const qint64 offset : clientOffsets) {
            if (offset == partSize) resumedFromPart = true;
        }
        QVERIFY2(resumedFromPart, "取消后再次安装应从保留的 .part 断点续传（fetch 收到 resume.offset = partSize）");
    }

    void seededPartResumesFromOffset()
    {
        // 目标不存在但已有 .part（上次中断留下的断点，没有 sidecar）：
        // 再次安装应从断点续传（fetch 收到 resume.offset > 0），完成后校验并生效。
        Sample sample;
        const QString target = sample.managedFile(QString("versions/1.20.1/1.20.1.jar"));
        const QString part = target + QString(".part");
        writeFile(part, sample.client.left(6));
        DownloadController c(sample.catalogSetup(), sample.installSetup());
        c.setDownloadOptions(quickOptions(0));
        c.loadCatalog();
        QVERIFY(waitFor([&] { return c.previewReady(); }));
        QVERIFY(c.install());
        QVERIFY(waitFor([&] { return c.installState() == QString("succeeded") && !c.installing(); }, 15000));
        QCOMPARE(readFile(target), sample.client);
        QVERIFY(!QFileInfo::exists(part));
        const auto offsets = sample.network.resumeOffsets.value(sample.clientUrl);
        bool resumed = false;
        for (const qint64 offset : offsets) {
            if (offset == 6) resumed = true;
        }
        QVERIFY2(resumed, "续传时 fetch 应收到 resume.offset = 6");
        QCOMPARE(sample.network.downloadCalls.value(sample.clientUrl), 1);
        QVERIFY(c.installResult().value(QString("ok")).toBool());
    }

    void lockedSourcePausesAndRecovers()
    {
        // 1) 锁定官方源 + 官方缺少依赖库（镜像有）：先暂停，玩家仅为该文件临时换源后成功。
        {
            Sample sample;
            sample.mirrorAllBodies();
            sample.network.bodies.remove(sample.libraryUrl);
            const auto policy = DownloadSourcePolicy::locked(DownloadSource::Official);
            DownloadController c(sample.catalogSetup(policy), sample.installSetup(policy));
            c.setDownloadOptions(quickOptions(0));
            QSignalSpy successSpy(&c, &DownloadController::installSucceeded);
            c.loadCatalog();
            QVERIFY(waitFor([&] { return c.previewReady(); }));
            QVERIFY(c.install());
            QVERIFY(waitFor([&] { return c.installState() == QString("failed") && !c.installing(); }, 15000));
            const auto paused = c.pausedFiles();
            QCOMPARE(paused.size(), 1);
            const auto pausedFile = paused.at(0).toMap();
            const auto relative = pausedFile.value(QString("relativePath")).toString();
            QCOMPARE(relative, QString("libraries/com/example/example/1.0/example-1.0.jar"));
            QVERIFY(pausedFile.value(QString("label")).toString().contains(QString("example")));
            const auto recoveryOptions = pausedFile.value(QString("recoveryOptions")).toStringList();
            QVERIFY(!recoveryOptions.isEmpty());
            QVERIFY(recoveryOptions.contains(QString("other-source")));
            QVERIFY(recoveryOptions.contains(QString("local-file")));
            QVERIFY(recoveryOptions.contains(QString("retry")));
            QCOMPARE(c.installGated(), false);
            QCOMPARE(c.installResult().value(QString("paused")).toInt(), 1);
            QVERIFY(c.installError().contains(QString("暂停的文件")));
            QVERIFY(c.installError().contains(QString("锁定来源")) || c.installStatusText().contains(QString("锁定")));
            QVERIFY(c.installReady());
            // 仅为该文件临时换源：重试后从镜像补齐，其他文件仍来自官方。
            QVERIFY(c.recoverOtherSource(relative));
            QVERIFY(waitFor([&] { return c.installState() == QString("succeeded") && !c.installing(); }, 15000));
            QCOMPARE(successSpy.count(), 1);
            QCOMPARE(c.installResult().value(QString("paused")).toInt(), 0);
            QVERIFY(c.installResult().value(QString("switched")).toInt() >= 1);
            QVERIFY(c.installResult().value(QString("sourceSummary")).toString().contains(QString("换源")));
            QVERIFY(c.installSummaryText().contains(QString("换源")));
            QVERIFY(c.pausedFiles().isEmpty());
            QCOMPARE(readFile(sample.managedFile(QString("libraries/com/example/example/1.0/example-1.0.jar"))), sample.library);
        }
        // 2) 同一暂停场景，改用经校验的本地补件补齐后成功。
        {
            Sample sample;
            sample.mirrorAllBodies();
            sample.network.bodies.remove(sample.libraryUrl);
            const auto policy = DownloadSourcePolicy::locked(DownloadSource::Official);
            DownloadController c(sample.catalogSetup(policy), sample.installSetup(policy));
            c.setDownloadOptions(quickOptions(0));
            c.loadCatalog();
            QVERIFY(waitFor([&] { return c.previewReady(); }));
            QVERIFY(c.install());
            QVERIFY(waitFor([&] { return c.installState() == QString("failed") && !c.installing(); }, 15000));
            QCOMPARE(c.pausedFiles().size(), 1);
            const auto relative = c.pausedFiles().at(0).toMap().value(QString("relativePath")).toString();
            // 不存在的本地文件被拒绝。
            QVERIFY(!c.recoverLocalFile(relative, QString("/no/such/example-1.0.jar")));
            QVERIFY(c.recoveries().value(relative).localFile.isEmpty());
            const QString localFile = sample.temp.filePath(QString("local-example-1.0.jar"));
            writeFile(localFile, sample.library);
            QVERIFY(c.recoverLocalFile(relative, localFile));
            QVERIFY(waitFor([&] { return c.installState() == QString("succeeded") && !c.installing(); }, 15000));
            QCOMPARE(c.installResult().value(QString("local")).toInt(), 1);
            QCOMPARE(c.installResult().value(QString("paused")).toInt(), 0);
            QCOMPARE(c.installResult().value(QString("switched")).toInt(), 0);
            QVERIFY(c.installSummaryText().contains(QString("本地补件")));
            QCOMPARE(c.installResult().value(QString("sourceSummary")).toString().contains(QString("本地补件")), true);
            QCOMPARE(readFile(sample.managedFile(QString("libraries/com/example/example/1.0/example-1.0.jar"))), sample.library);
        }
    }

    void gatedPreviewRecoversWithMetadataSwitch()
    {
        Sample sample;
        // 官方源没有版本描述、镜像有：锁定官方源时预览被拦下（gated），授权仅为元数据换源后恢复。
        sample.mirrorAllBodies();
        sample.network.bodies.remove(sample.releaseUrl);
        const auto policy = DownloadSourcePolicy::locked(DownloadSource::Official);
        DownloadController c(sample.catalogSetup(policy), sample.installSetup(policy));
        c.setDownloadOptions(quickOptions(0));
        c.loadCatalog();
        QVERIFY(waitFor([&] { return c.catalogLoaded() && !c.catalogLoading(); }));
        QVERIFY(waitFor([&] { return !c.previewLoading() && c.previewGated(); }, 8000));
        QVERIFY(!c.previewReady());
        QVERIFY(c.previewBlocked());
        QVERIFY(!c.previewGateError().isEmpty());
        QVERIFY(!c.previewRecovery().isEmpty());
        QVERIFY(!c.allowMetadataSourceSwitch());
        QVERIFY(!c.installReady());
        QVERIFY(c.installBlockedReason().contains(QString("仅为元数据改用其他来源")));
        QVERIFY(!c.install());
        QCOMPARE(c.installState(), QString("failed"));
        // 未授权时不向被锁定来源之外发元数据请求：版本描述只尝试过官方地址。
        const auto mirrorRelease = sourceUrl(QUrl(sample.releaseUrl), DownloadSource::BmclApi).toString();
        bool mirrorRequested = false;
        for (const auto &url : sample.network.jsonUrls) {
            if (url == mirrorRelease) mirrorRequested = true;
        }
        QVERIFY2(!mirrorRequested, "未授权时不应向镜像请求版本描述");

        // 授权仅为元数据换源：预览与加载器列表重取，之后可安装。
        QVERIFY(c.retryPreviewMetadata());
        QVERIFY(c.allowMetadataSourceSwitch());
        QVERIFY(waitFor([&] { return c.previewReady() && !c.loadersLoading(); }, 10000));
        QVERIFY(!c.previewGated());
        QVERIFY(c.previewError().isEmpty());
        QVERIFY(c.installReady());
        for (const auto &url : sample.network.jsonUrls) {
            if (url == mirrorRelease) mirrorRequested = true;
        }
        QVERIFY2(mirrorRequested, "授权后应仅为元数据请求镜像版本描述");
        QVERIFY(c.install());
        QVERIFY(waitFor([&] { return c.installState() == QString("succeeded") && !c.installing(); }, 15000));
        QCOMPARE(c.installResult().value(QString("ok")).toBool(), true);
        QCOMPARE(c.installResult().value(QString("sourceModeKey")).toString(), QString("official-only"));
    }

    // ---------------------------------------------------------------- 语言热切换
    void categoryDisplayNameMapsStaticAndDynamicValues()
    {
        RestoreChineseLanguage restore;
        QString error;
        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        QCOMPARE(installCategoryDisplayName(i18n::source("install.category.client")),
                 QString(QStringLiteral("客户端")));
        const auto forgeInstaller = i18n::source("forge.category.installer").arg(QStringLiteral("Forge"));
        QCOMPARE(installCategoryDisplayName(forgeInstaller), forgeInstaller);
        const auto optiFineMod =
            i18n::source("install.category.optifinePackageMod").arg(QStringLiteral("NeoForge"));
        QCOMPARE(installCategoryDisplayName(optiFineMod), optiFineMod);
        QCOMPARE(installCategoryDisplayName(QStringLiteral("外部自定义类别")),
                 QString(QStringLiteral("外部自定义类别")));

        QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
        QCOMPARE(installCategoryDisplayName(i18n::source("install.category.client")),
                 QStringLiteral("Client"));
        QCOMPARE(installCategoryDisplayName(forgeInstaller), QStringLiteral("Forge installer"));
        QCOMPARE(installCategoryDisplayName(optiFineMod),
                 QStringLiteral("OptiFine installation package (NeoForge mod)"));
    }

    void languageSwitchRetranslatesControllerStateWithoutRefetch()
    {
        RestoreChineseLanguage restore;
        QString error;
        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        Sample sample;
        DownloadController c(sample.catalogSetup(), sample.installSetup());
        c.loadCatalog();
        QVERIFY(waitFor([&] { return c.previewReady() && !c.loadersLoading() && !c.optiFineLoading(); }));
        // 已加载模型上的搜索词与折叠只作为状态保留，不重新取数。
        c.versionModel()->setSearch(QStringLiteral("1.20"));
        c.versionModel()->toggleSection(QStringLiteral("snapshot"));  // 搜索期间临时展开
        const QString selectedBefore = c.selectedVersionId();
        const int jsonCallsBefore = sample.network.jsonUrls.size();
        QCOMPARE(c.selectedVersion().value(QStringLiteral("tag")).toString(),
                 QString(QStringLiteral("正式版")));
        QCOMPARE(c.preview().value(QStringLiteral("categories")).toList().first().toMap()
                     .value(QStringLiteral("name")).toString(),
                 QString(QStringLiteral("客户端")));
        QCOMPARE(c.confirmation().value(QStringLiteral("versionTag")).toString(),
                 QString(QStringLiteral("正式版")));
        QVERIFY(c.confirmationText().contains(QStringLiteral("版本：1.20.1（正式版）")));
        QCOMPARE(c.installGroups().first().toMap().value(QStringLiteral("title")).toString(),
                 QString(QStringLiteral("必需项·游戏本体")));
        QVERIFY(c.installBlockedReason().isEmpty());

        QSignalSpy catalogSpy(&c, &DownloadController::catalogChanged);
        QSignalSpy selectionSpy(&c, &DownloadController::selectionChanged);
        QSignalSpy previewSpy(&c, &DownloadController::previewChanged);
        QSignalSpy loadersSpy(&c, &DownloadController::loadersChanged);
        QSignalSpy optiFineSpy(&c, &DownloadController::optiFineChanged);
        QSignalSpy groupsSpy(&c, &DownloadController::installGroupsChanged);
        QSignalSpy confirmationSpy(&c, &DownloadController::confirmationChanged);
        QSignalSpy stateSpy(&c, &DownloadController::installStateChanged);
        QSignalSpy progressSpy(&c, &DownloadController::progressChanged);

        QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
        QVERIFY(catalogSpy.count() >= 1);
        QVERIFY(selectionSpy.count() >= 1);
        QVERIFY(previewSpy.count() >= 1);
        QVERIFY(loadersSpy.count() >= 1);
        QVERIFY(optiFineSpy.count() >= 1);
        QVERIFY(groupsSpy.count() >= 1);
        QVERIFY(confirmationSpy.count() >= 1);
        QVERIFY(stateSpy.count() >= 1);
        QVERIFY(progressSpy.count() >= 1);
        // 选择与过滤/折叠/搜索保持；只读重译不重新取数。
        QCOMPARE(c.selectedVersionId(), selectedBefore);
        QCOMPARE(c.versionModel()->search(), QStringLiteral("1.20"));
        QCOMPARE(c.selectedVersion().value(QStringLiteral("tag")).toString(),
                 QStringLiteral("Release"));
        QCOMPARE(c.preview().value(QStringLiteral("categories")).toList().first().toMap()
                     .value(QStringLiteral("name")).toString(),
                 QStringLiteral("Client"));
        QCOMPARE(c.confirmation().value(QStringLiteral("versionTag")).toString(),
                 QStringLiteral("Release"));
        QVERIFY(c.confirmationText().contains(QStringLiteral("Version: 1.20.1 (Release)")));
        QCOMPARE(c.installGroups().first().toMap().value(QStringLiteral("title")).toString(),
                 QStringLiteral("Required items·Game body"));
        QCOMPARE(sample.network.jsonUrls.size(), jsonCallsBefore);
        QVERIFY(c.installReady());
        QVERIFY(c.installBlockedReason().isEmpty());

        // 外置语言：稳定键映射为外置译文，原始版本号/路径不变；仍不重新取数。
        const QString langDir = i18n::languageDirectory();
        QVERIFY(QDir().mkpath(langDir));
        QFile langFile(langDir + QStringLiteral("/ja_JP.lang"));
        QVERIFY(langFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
        langFile.write("install.category.client=クライアント\n"
                       "fetch.confirm.version=版 %1（%2）\n"
                       "install.group.title.game=必須·本体\n");
        langFile.close();
        QVERIFY2(i18n::selectLanguage(QStringLiteral("ja_JP"), &error), qPrintable(error));
        QCOMPARE(c.selectedVersionId(), selectedBefore);
        QCOMPARE(c.preview().value(QStringLiteral("categories")).toList().first().toMap()
                     .value(QStringLiteral("name")).toString(),
                 QStringLiteral("クライアント"));
        QCOMPARE(c.installGroups().first().toMap().value(QStringLiteral("title")).toString(),
                 QStringLiteral("必須·本体"));
        QVERIFY(c.confirmationText().contains(QStringLiteral("版 1.20.1")));
        QCOMPARE(c.versionModel()->search(), QStringLiteral("1.20"));
        QCOMPARE(sample.network.jsonUrls.size(), jsonCallsBefore);
        QFile::remove(langDir + QStringLiteral("/ja_JP.lang"));

        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        QCOMPARE(c.selectedVersion().value(QStringLiteral("tag")).toString(),
                 QString(QStringLiteral("正式版")));
        QCOMPARE(c.versionModel()->search(), QStringLiteral("1.20"));
    }

    void externalTranslationDoesNotAffectClassificationOrCancelFlow()
    {
        RestoreChineseLanguage restore;
        QString error;
        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        const QString langDir = i18n::languageDirectory();
        QVERIFY(QDir().mkpath(langDir));
        const QString langPath = langDir + QStringLiteral("/ja_JP.lang");
        QFile langFile(langPath);
        QVERIFY(langFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
        langFile.write("fetch.cancelled=停止\n"
                       "install.error.cancelled=停止\n"
                       "fetch.match.timeout=故障\n"
                       "fetch.match.network=故障\n"
                       "fetch.match.connection=故障\n");
        langFile.close();
        QVERIFY2(i18n::selectLanguage(QStringLiteral("ja_JP"), &error), qPrintable(error));

        // 取消是机器状态：即使外置语言改写「已取消」文案，仍按令牌/结构化标志判定。
        DownloadCancelPtr token = std::make_shared<DownloadCancel>();
        token->cancel();
        int calls = 0;
        const DownloadJsonFetch fetch = [&](const QUrl &, QByteArray *, QString *) {
            ++calls;
            return true;
        };
        const auto cancelledMeta = downloadMetadata(
            QUrl(QStringLiteral("https://example.invalid/cancel.json")),
            i18n::source("install.category.versionBody"),
            DownloadSourcePolicy::locked(DownloadSource::Official), fetch, 1024, false, token);
        QVERIFY(!cancelledMeta.ok);
        QVERIFY(cancelledMeta.cancelled);
        QVERIFY(!cancelledMeta.gated);
        QVERIFY(cancelledMeta.recovery.isEmpty());
        QCOMPARE(calls, 0);

        // 错误分类只看稳定原值/技术词，不匹配外置译文：改写匹配词不会让同一错误被重试。
        int classifyCalls = 0;
        const DownloadJsonFetch failing = [&](const QUrl &, QByteArray *, QString *failure) {
            ++classifyCalls;
            *failure = QStringLiteral("故障发生");
            return false;
        };
        MetadataPrefetchItem item;
        item.official = QUrl(QStringLiteral("https://example.invalid/classify.json"));
        item.category = i18n::source("install.category.versionBody");
        MetadataPrefetchOptions options;
        options.concurrency = 1;
        options.retries = 1;
        options.retryDelayMs = 0;
        options.rateLimitDelayMs = 0;
        const auto batch = downloadMetadataBatch({item},
                                                 DownloadSourcePolicy::automatic(), failing,
                                                 options);
        QCOMPARE(classifyCalls, 1);
        QVERIFY(batch.items.first().error.contains(QStringLiteral("故障发生")));
        QFile::remove(langPath);
    }

    void loaderStatusAndFamilyListRetranslateOnLanguageChange()
    {
        RestoreChineseLanguage restore;
        QString error;
        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        Sample sample;
        sample.addLoaderFixtures();
        DownloadController c(sample.catalogSetup(), sample.installSetup());
        c.loadCatalog();
        QVERIFY(waitFor([&] { return c.previewReady() && !c.loadersLoading(); }));
        QVERIFY(c.selectLoaderFamily(QStringLiteral("fabric")));
        QVERIFY(waitFor([&] { return c.previewReady() && !c.loadersLoading()
                                      && c.currentPreview().loaderFamily == QStringLiteral("Fabric Loader"); }));
        const auto zhStatus = c.loaderStatus();
        QVERIFY2(zhStatus.contains(QStringLiteral("Fabric Loader")), qPrintable(zhStatus));
        QVERIFY2(zhStatus.contains(QString::fromUtf8("个可用构建")), qPrintable(zhStatus));

        QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
        // 已选加载器与预览保持不变；状态与族列表按稳定目录数据重译。
        QCOMPARE(c.loaderFamily(), QStringLiteral("fabric"));
        QCOMPARE(c.loaderBuild(), QStringLiteral("0.20.1"));
        QVERIFY2(c.loaderStatus().contains(QStringLiteral("available builds")),
                 qPrintable(c.loaderStatus()));
        QVERIFY(c.loaderStatus() != zhStatus);
        bool sawFabric = false;
        for (const auto &entry : c.loaderFamilies()) {
            const auto map = entry.toMap();
            if (map.value(QStringLiteral("key")).toString() != QStringLiteral("fabric")) continue;
            sawFabric = true;
            QVERIFY(map.value(QStringLiteral("status")).toString().contains(
                QStringLiteral("available builds")));
        }
        QVERIFY(sawFabric);
        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        QVERIFY(c.loaderStatus().contains(QString::fromUtf8("个可用构建")));
    }

    void failedInstallStatusRetranslatesOnLanguageChange()
    {
        RestoreChineseLanguage restore;
        QString error;
        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        Sample sample;
        sample.mirrorAllBodies();
        sample.network.bodies.remove(sample.libraryUrl);
        const auto policy = DownloadSourcePolicy::locked(DownloadSource::Official);
        DownloadController c(sample.catalogSetup(policy), sample.installSetup(policy));
        c.setDownloadOptions(quickOptions(0));
        c.loadCatalog();
        QVERIFY(waitFor([&] { return c.previewReady(); }));
        QVERIFY(c.install());
        QVERIFY(waitFor([&] { return c.installState() == QStringLiteral("failed") && !c.installing(); },
                        15000));
        QVERIFY(c.installError().contains(QString(QStringLiteral("暂停的文件"))));
        QVERIFY(c.installRecoveryActions().join(QStringLiteral(" ")).contains(QStringLiteral("重试")));
        QCOMPARE(c.pausedFiles().size(), 1);

        QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
        // 暂停原因、恢复动作与暂停文件说明都由稳定结果/消息重译。
        QVERIFY(c.installError().contains(QStringLiteral("files are paused")));
        QVERIFY(c.installStatusText().contains(QStringLiteral("Suspended file")));
        QVERIFY(c.installRecoveryActions().join(QStringLiteral(" ")).contains(QStringLiteral("retry")));
        QVERIFY(c.installResult().isEmpty() == false);
        QCOMPARE(c.installResult().value(QStringLiteral("paused")).toInt(), 1);

        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        QVERIFY(c.installError().contains(QStringLiteral("暂停的文件")));
        QVERIFY(c.installStatusText().contains(QStringLiteral("暂停的文件")));
    }

    void progressAndInstallSummaryRetranslateOnLanguageChange()
    {
        RestoreChineseLanguage restore;
        QString error;
        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        Sample sample;
        // 让客户端下载足够慢，能在安装进行中切换语言并观察进度阶段。
        sample.network.slowTimes.insert(sample.clientUrl, 1);
        sample.network.slowTotalMs.insert(sample.clientUrl, 2400);
        DownloadController c(sample.catalogSetup(), sample.installSetup());
        c.setDownloadOptions(quickOptions(0));
        c.loadCatalog();
        QVERIFY(waitFor([&] { return c.previewReady() && c.installReady(); }));
        QVERIFY(c.install());
        QVERIFY(waitFor([&] { return c.installing(); }));
        QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
        const auto phase = c.progressPhase();
        QVERIFY2(phase.contains(QStringLiteral("Preparing"))
                     || phase.contains(QStringLiteral("Downloading"))
                     || phase.contains(QStringLiteral("Reading"))
                     || phase.contains(QStringLiteral("Writing"))
                     || phase.contains(QStringLiteral("Installing")),
                 qPrintable(phase));
        QVERIFY(waitFor([&] { return c.installState() == QStringLiteral("succeeded") && !c.installing(); },
                        20000));
        QVERIFY(c.installSummaryText().contains(QStringLiteral("Installed 1.20.1")));
        QCOMPARE(c.installError(), QString());
        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        QVERIFY(c.installSummaryText().contains(QStringLiteral("已安装 1.20.1")));
    }

};

int main(int argc, char **argv)
{
    // 隔离：临时 HOME/XDG 与固定语言；不读写真实用户目录，也不启动真实账号。
    qputenv("LC_ALL", "zh_CN.UTF-8");
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir home;
    if (!home.isValid()) {
        fprintf(stderr, "tst_downloadcontroller: 无法创建临时 HOME\n");
        return 2;
    }
    const QString homePath = home.path();
    if (!QDir().mkpath(homePath + QStringLiteral("/share"))
        || !QDir().mkpath(homePath + QStringLiteral("/config"))
        || !QDir().mkpath(homePath + QStringLiteral("/cache"))
        || !QDir().mkpath(homePath + QStringLiteral("/state"))) {
        fprintf(stderr, "tst_downloadcontroller: 无法初始化临时 XDG 目录\n");
        return 2;
    }
    qputenv("HOME", homePath.toUtf8());
    qputenv("XDG_DATA_HOME", (homePath + QStringLiteral("/share")).toUtf8());
    qputenv("XDG_CONFIG_HOME", (homePath + QStringLiteral("/config")).toUtf8());
    qputenv("XDG_CACHE_HOME", (homePath + QStringLiteral("/cache")).toUtf8());
    qputenv("XDG_STATE_HOME", (homePath + QStringLiteral("/state")).toUtf8());

    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(
        QStringLiteral("tst_downloadcontroller_%1").arg(QCoreApplication::applicationPid()));

    TestDownloadController tests;
    const int rc = QTest::qExec(&tests, argc, argv);

    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!appData.isEmpty()) QDir(appData).removeRecursively();
    return rc;
}

#include "tst_downloadcontroller.moc"