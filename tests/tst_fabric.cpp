#include "catalog.h"
#include "download.h"
#include "install.h"
#include "instances.h"
#include "launch.h"
#include "loader.h"
#include "readiness.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QProcess>
#include <QSharedPointer>
#include <QSignalSpy>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <algorithm>

namespace {

QByteArray fixture(const QString &name)
{
    static const QString anchor = QFINDTESTDATA("fixtures/fabric/loader-list-1.20.1.json");
    QFile file(QFileInfo(anchor).absolutePath() + '/' + name);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

QByteArray digest(const QByteArray &data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex();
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

const QString kListUrl = QStringLiteral("https://meta.fabricmc.net/v2/versions/loader/1.20.1");
const QString kSingleUrl = kListUrl + QStringLiteral("/0.20.1");
const QString kProfileUrl = kSingleUrl + QStringLiteral("/profile/json");
const QString kMaven = QStringLiteral("https://maven.fabricmc.net/");

// 上游取数接缝的测试实现：只返回录制或按真实结构改写的小文件，不联网。
class FakeNet {
public:
    QHash<QString, QByteArray> bodies;
    mutable int jsonRequests = 0;
    mutable int downloadRequests = 0;
    QStringList failed;
    mutable QStringList requested;

    CatalogFetch catalogFetch() const
    {
        return [this](const QUrl &url, QByteArray *body, QString *error) {
            QMutexLocker lock(mutex.data());
            ++jsonRequests;
            requested << url.toString();
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 400：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
    }

    DownloadFetch downloadFetch() const
    {
        return [this](const QUrl &url, const DownloadResume &resume,
                      DownloadResponse *response, QString *error) {
            QMutexLocker lock(mutex.data());
            ++downloadRequests;
            if (!bodies.contains(url.toString()) || failed.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            const auto content = bodies.value(url.toString());
            const auto offset = resume.offset;
            if (offset > 0) {
                if (offset >= content.size()) {
                    *error = QStringLiteral("HTTP 416");
                    return false;
                }
                response->body = content.mid(offset);
                response->partial = true;
            } else {
                response->body = content;
                response->partial = false;
            }
            response->totalSize = content.size();
            return true;
        };
    }

private:
    QSharedPointer<QMutex> mutex = QSharedPointer<QMutex>::create();
};

// 真实 Fabric 元数据与真实 profile 结构；把 profile 中每个库替换成小文件，
// 便于安装测试真正走下载、校验与复用路径，而不写入上 MB 的测试数据。
struct FabricSample {
    QJsonObject loaderOne = QJsonDocument::fromJson(fixture("loader-1.20.1-0.20.1.json"))
                                .object();
    QJsonObject profile = QJsonDocument::fromJson(fixture("profile-1.20.1-0.20.1.json"))
                              .object();
    QHash<QString, QByteArray> contents;
    FakeNet net;

    FabricSample()
    {
        QJsonArray libraries;
        for (const auto &entry : profile.value(QStringLiteral("libraries")).toArray()) {
            auto library = entry.toObject();
            const auto name = library.value(QStringLiteral("name")).toString();
            const auto content = QByteArrayLiteral("fabric-library:") + name.toUtf8();
            contents.insert(name, content);
            library.insert(QStringLiteral("sha1"), QString::fromLatin1(digest(content)));
            library.insert(QStringLiteral("size"), content.size());
            libraries.append(library);
        }
        profile.insert(QStringLiteral("libraries"), libraries);

        net.bodies.insert(kListUrl, fixture("loader-list-1.20.1.json"));
        net.bodies.insert(kSingleUrl,
                          QJsonDocument(loaderOne).toJson(QJsonDocument::Compact));
        net.bodies.insert(kProfileUrl,
                          QJsonDocument(profile).toJson(QJsonDocument::Compact));
        for (auto it = contents.constBegin(); it != contents.constEnd(); ++it) {
            net.bodies.insert(mavenUrl(it.key()), it.value());
        }
    }

    static QString mavenUrl(const QString &name)
    {
        const auto parts = name.split(':');
        if (parts.size() < 3) return {};
        auto path = parts.at(0);
        path.replace('.', '/');
        path += '/' + parts.at(1) + '/' + parts.at(2) + '/' + parts.at(1) + '-'
            + parts.at(2);
        if (parts.size() > 3) path += '-' + parts.at(3);
        return kMaven + path + QStringLiteral(".jar");
    }

    CatalogVersion version() const
    {
        CatalogVersion version;
        version.id = QStringLiteral("1.20.1");
        version.type = QStringLiteral("release");
        version.url = QUrl(QStringLiteral("https://piston-meta.mojang.com/v1/packages/v/1.20.1.json"));
        return version;
    }
};

const QString kVanillaVersionUrl =
    QStringLiteral("https://piston-meta.mojang.com/v1/packages/v/1.20.1.json");
const QString kAssetIndexUrl =
    QStringLiteral("https://piston-meta.mojang.com/v1/packages/i/5.json");
const QString kClientUrl =
    QStringLiteral("https://piston-data.mojang.com/v1/objects/c/client.jar");
const QString kVanillaLibraryUrl =
    QStringLiteral("https://libraries.minecraft.net/a/b/1/b-1.jar");
const QString kAssetUrl = QStringLiteral("https://resources.download.minecraft.net/%1/%2");

// 一套最小的原版安装来源：客户端、一个依赖库、资源索引与一个资源对象。
struct VanillaSample {
    QByteArray client = "vanilla client";
    QByteArray library = "vanilla library";
    QByteArray asset = "vanilla asset";
    QByteArray indexBody;
    QByteArray versionBody;
    FakeNet net;
    CatalogVersion version;

    VanillaSample()
    {
        const auto assetSha = QString::fromLatin1(digest(asset));
        QJsonObject assetEntry;
        assetEntry.insert(QStringLiteral("hash"), assetSha);
        assetEntry.insert(QStringLiteral("size"), asset.size());
        QJsonObject objects;
        objects.insert(QStringLiteral("a.txt"), assetEntry);
        QJsonObject indexObject;
        indexObject.insert(QStringLiteral("objects"), objects);
        indexBody = QJsonDocument(indexObject).toJson();
        const auto indexSha = QString::fromLatin1(digest(indexBody));
        QJsonObject arguments;
        arguments.insert(QStringLiteral("game"),
                         QJsonArray{QStringLiteral("--version"),
                                    QStringLiteral("${version_name}"),
                                    QStringLiteral("--gameDir"),
                                    QStringLiteral("${game_directory}")});
        arguments.insert(QStringLiteral("jvm"),
                         QJsonArray{QStringLiteral("-cp"), QStringLiteral("${classpath}")});

        QJsonObject clientDownload;
        clientDownload.insert(QStringLiteral("url"), kClientUrl);
        clientDownload.insert(QStringLiteral("sha1"),
                              QString::fromLatin1(digest(client)));
        clientDownload.insert(QStringLiteral("size"), client.size());
        QJsonObject downloads;
        downloads.insert(QStringLiteral("client"), clientDownload);

        QJsonObject artifact;
        artifact.insert(QStringLiteral("path"), QStringLiteral("a/b/1/b-1.jar"));
        artifact.insert(QStringLiteral("url"), kVanillaLibraryUrl);
        artifact.insert(QStringLiteral("sha1"), QString::fromLatin1(digest(library)));
        artifact.insert(QStringLiteral("size"), library.size());
        QJsonObject libraryDownloads;
        libraryDownloads.insert(QStringLiteral("artifact"), artifact);
        QJsonObject libraryObject;
        libraryObject.insert(QStringLiteral("name"), QStringLiteral("a:b:1"));
        libraryObject.insert(QStringLiteral("downloads"), libraryDownloads);

        QJsonObject javaVersion;
        javaVersion.insert(QStringLiteral("majorVersion"), 17);
        javaVersion.insert(QStringLiteral("component"), QStringLiteral("java-runtime-gamma"));

        QJsonObject assetIndex;
        assetIndex.insert(QStringLiteral("id"), QStringLiteral("5"));
        assetIndex.insert(QStringLiteral("url"), kAssetIndexUrl);
        assetIndex.insert(QStringLiteral("sha1"), indexSha);
        assetIndex.insert(QStringLiteral("size"), indexBody.size());

        QJsonObject versionObject;
        versionObject.insert(QStringLiteral("id"), QStringLiteral("1.20.1"));
        versionObject.insert(QStringLiteral("type"), QStringLiteral("release"));
        versionObject.insert(QStringLiteral("mainClass"),
                             QStringLiteral("net.minecraft.client.main.Main"));
        versionObject.insert(QStringLiteral("javaVersion"), javaVersion);
        versionObject.insert(QStringLiteral("arguments"), arguments);
        versionObject.insert(QStringLiteral("downloads"), downloads);
        versionObject.insert(QStringLiteral("libraries"), QJsonArray{libraryObject});
        versionObject.insert(QStringLiteral("assetIndex"), assetIndex);
        versionBody = QJsonDocument(versionObject).toJson();
        const auto assetUrl = kAssetUrl.arg(assetSha.left(2), assetSha);
        net.bodies.insert(kVanillaVersionUrl, versionBody);
        net.bodies.insert(kAssetIndexUrl, indexBody);
        net.bodies.insert(kClientUrl, client);
        net.bodies.insert(kVanillaLibraryUrl, library);
        net.bodies.insert(assetUrl, asset);

        version.id = QStringLiteral("1.20.1");
        version.type = QStringLiteral("release");
        version.url = QUrl(kVanillaVersionUrl);
        version.sha1 = QString::fromLatin1(digest(versionBody));
    }
};

InstallResult run(const InstallRequest &request)
{
    auto future = installVersion(request);
    future.waitForFinished();
    return future.result();
}

QString managedFile(const QTemporaryDir &root, const QString &relative)
{
    return root.filePath("managed") + '/' + relative;
}

QString makeJava(const QTemporaryDir &temp, const QString &capture = {})
{
    const auto root = temp.filePath("jdk");
    QByteArray script = "#!/bin/sh\n";
    if (!capture.isEmpty()) {
        QDir().mkpath(capture);
        script += "printf '%s\\n' \"$@\" > \"" + capture.toUtf8() + "/args.txt\"\n";
    }
    script += "printf 'Setting user: Tester\\n'\nsleep 5\n";
    writeFile(root + "/bin/java", script);
    QFile::setPermissions(root + "/bin/java",
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner
                              | QFileDevice::ExeOwner);
    writeFile(root + "/release", "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\""
                                     + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
    return root + "/bin/java";
}

// 一个包含原版层与 Fabric 层的版本目录，用于核对继承合并、就绪检查与启动。
struct LayeredSample {
    QTemporaryDir temp;
    QString gameRoot = temp.filePath("game");
    QString baseId = QStringLiteral("1.20.1");
    QString profileId = QStringLiteral("fabric-loader-0.20.1-1.20.1");
    QString baseDirectory = gameRoot + "/versions/1.20.1";
    QString profileDirectory = gameRoot + "/versions/" + profileId;
    QByteArray vanillaBody;
    QByteArray profileBody;

    LayeredSample()
    {
        VanillaSample vanilla;
        FabricSample fabric;
        vanillaBody = vanilla.versionBody;
        writeFile(baseDirectory + "/1.20.1.json", vanillaBody);
        writeFile(baseDirectory + "/1.20.1.jar", vanilla.client);
        writeFile(gameRoot + "/libraries/a/b/1/b-1.jar", vanilla.library);
        writeFile(gameRoot + "/assets/indexes/5.json", vanilla.indexBody);
        const auto assetSha = QString::fromLatin1(digest(vanilla.asset));
        writeFile(gameRoot + "/assets/objects/" + assetSha.left(2) + '/' + assetSha,
                  vanilla.asset);
        profileBody = QJsonDocument(fabric.profile).toJson();
        writeFile(profileDirectory + '/' + profileId + ".json", profileBody);
        for (auto it = fabric.contents.constBegin(); it != fabric.contents.constEnd(); ++it) {
            // 写入与清单一致的加载器依赖库；键是 Maven 名称。
            const auto parts = it.key().split(':');
            QString path = parts.value(0);
            path.replace('.', '/');
            path += '/' + parts.value(1) + '/' + parts.value(2) + '/' + parts.value(1) + '-'
                + parts.value(2) + ".jar";
            writeFile(gameRoot + "/libraries/" + path, it.value());
        }
    }
};

struct InstallSample {
    QTemporaryDir temp;
    VanillaSample vanilla;
    FabricSample fabric;
    FakeNet net;
    QString gameRoot = temp.filePath("managed");

    QByteArray javaManifest;
    QByteArray javaRelease = "JAVA_VERSION=\"17.0.21.1\"\nOS_ARCH=\"amd64\"\n";
    QByteArray javaBinary = "#!/bin/sh\necho java\n";

    InstallSample()
    {
        net.bodies = vanilla.net.bodies;
        for (auto it = fabric.net.bodies.constBegin(); it != fabric.net.bodies.constEnd(); ++it)
            net.bodies.insert(it.key(), it.value());
        // 没有预装 Java 的最小官方运行时清单：用于确认一次即可准备原版 + Java + Fabric。
        const auto platformKey =
            javaPlatformKey(mcmeta::platformName(), mcmeta::nativeArchitecture());
        const QString manifestUrl =
            QStringLiteral("https://piston-meta.mojang.com/v1/packages/eeee/manifest.json");
        const QString binaryUrl =
            QStringLiteral("https://piston-data.mojang.com/v1/objects/java");
        const QString releaseUrl =
            QStringLiteral("https://piston-data.mojang.com/v1/objects/release");
        const QJsonObject runtimeFiles{
            {"bin", QJsonObject{{"type", "directory"}}},
            {"bin/java", QJsonObject{{"type", "file"}, {"executable", true},
                {"downloads", QJsonObject{{"raw", QJsonObject{
                    {"url", binaryUrl},
                    {"sha1", QString::fromLatin1(digest(javaBinary))},
                    {"size", javaBinary.size()}}}}}}},
            {"release", QJsonObject{{"type", "file"},
                {"downloads", QJsonObject{{"raw", QJsonObject{
                    {"url", releaseUrl},
                    {"sha1", QString::fromLatin1(digest(javaRelease))},
                    {"size", javaRelease.size()}}}}}}}};
        javaManifest = QJsonDocument(QJsonObject{{"files", runtimeFiles}}).toJson();
        const QJsonObject all{{platformKey,
            QJsonObject{{"java-runtime-gamma",
                QJsonArray{QJsonObject{
                    {"version", QJsonObject{{"name", "17.0.21.1-1"}}},
                    {"manifest", QJsonObject{{"url", manifestUrl},
                                             {"sha1", QString::fromLatin1(digest(javaManifest))},
                                             {"size", javaManifest.size()}}},
                    {"availability", QJsonObject{{"progress", 100}}}}}}}}};
        net.bodies.insert(manifestUrl, javaManifest);
        net.bodies.insert(binaryUrl, javaBinary);
        net.bodies.insert(releaseUrl, javaRelease);
        net.bodies.insert(javaRuntimesUrl(), QJsonDocument(all).toJson());
    }

    InstallRequest request(bool java = false) const
    {
        InstallRequest request;
        request.version = vanilla.version;
        request.cache = CatalogCache{temp.filePath("catalog")};
        request.fetch = net.catalogFetch();
        request.download = net.downloadFetch();
        request.gameRoot = gameRoot;
        request.javaRoot = temp.filePath("java");
        request.installJava = java;
        request.allowJavaDownload = true;
        request.loader = LoaderSelection{LoaderKind::Fabric, QStringLiteral("0.20.1")};
        return request;
    }
};

} // namespace

class TestFabric : public QObject {
    Q_OBJECT

private slots:
    void loadsFabricCatalogFromUpstreamFixture()
    {
        FakeNet net;
        net.bodies.insert(kListUrl, fixture("loader-list-1.20.1.json"));
        QTemporaryDir cache;
        const auto catalog = loadLoaderCatalog(LoaderKind::Fabric, QStringLiteral("1.20.1"),
                                               net.catalogFetch(), CatalogCache{cache.path()});
        QVERIFY2(catalog.loaded, qPrintable(catalog.error));
        QVERIFY(catalog.error.isEmpty());
        QCOMPARE(catalog.familyName, QStringLiteral("Fabric Loader"));
        QVERIFY(catalog.entries.size() >= 2);
        const auto *recommended = catalog.latestStable();
        QVERIFY(recommended);
        QCOMPARE(recommended->build, QStringLiteral("0.20.1"));
        QVERIFY(recommended->stable);
        QVERIFY(recommended->recommended);
        QCOMPARE(recommended->requiredJavaMajor, 8);
        const auto *unstable = catalog.entry(QStringLiteral("0.20.0"));
        QVERIFY(unstable);
        QVERIFY(!unstable->stable);
        // 上游响应写入缓存：下一次取数失败时仍能看到同一份发行版列表。
        QVERIFY(QFileInfo(cache.path() + "/fabric").isDir());
    }

    void catalogExplainsUnsupportedGameVersion()
    {
        FakeNet net;
        net.bodies.insert(kListUrl, QByteArrayLiteral("[]"));
        QTemporaryDir cache;
        const auto catalog = loadLoaderCatalog(LoaderKind::Fabric, QStringLiteral("1.20.1"),
                                               net.catalogFetch(), CatalogCache{cache.path()});
        QVERIFY(catalog.loaded);
        QVERIFY(catalog.entries.isEmpty());
        QVERIFY(!catalog.latestStable());
        QVERIFY2(catalog.error.contains(QStringLiteral("没有适用于")), qPrintable(catalog.error));
    }

    void catalogReportsFetchFailureWithMeaningfulReason()
    {
        FakeNet net;
        const auto catalog = loadLoaderCatalog(LoaderKind::Fabric, QStringLiteral("1.20.1"),
                                               net.catalogFetch(), {});
        QVERIFY(!catalog.loaded);
        QVERIFY(catalog.error.contains(QStringLiteral("无法获取 Fabric Loader")));
    }

    void catalogFallsBackToCacheWhenFetchFails()
    {
        QTemporaryDir cache;
        FakeNet first;
        first.bodies.insert(kListUrl, fixture("loader-list-1.20.1.json"));
        QVERIFY(loadLoaderCatalog(LoaderKind::Fabric, QStringLiteral("1.20.1"),
                                  first.catalogFetch(), CatalogCache{cache.path()})
                    .loaded);
        FakeNet offline;
        const auto catalog = loadLoaderCatalog(LoaderKind::Fabric, QStringLiteral("1.20.1"),
                                               offline.catalogFetch(), CatalogCache{cache.path()});
        QVERIFY2(catalog.loaded, qPrintable(catalog.error));
        QVERIFY(catalog.fromCache);
        QVERIFY(catalog.entries.size() >= 2);
        QVERIFY(catalog.notes.join(' ').contains(QStringLiteral("缓存")));
    }

    void buildsFabricPlanFromRealProfileFixture()
    {
        FakeNet real;
        real.bodies.insert(kListUrl, fixture("loader-list-1.20.1.json"));
        real.bodies.insert(kSingleUrl, fixture("loader-1.20.1-0.20.1.json"));
        real.bodies.insert(kProfileUrl, fixture("profile-1.20.1-0.20.1.json"));
        real.bodies.insert(kMaven
                               + QStringLiteral("net/fabricmc/intermediary/1.20.1/"
                                                "intermediary-1.20.1.jar.sha1"),
                           fixture("intermediary-1.20.1.jar.sha1"));
        real.bodies.insert(kMaven
                               + QStringLiteral("net/fabricmc/fabric-loader/0.20.1/"
                                                "fabric-loader-0.20.1.jar.sha1"),
                           fixture("fabric-loader-0.20.1.jar.sha1"));
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        LoaderSelection selection{LoaderKind::Fabric, QStringLiteral("0.20.1")};
        QVERIFY2(buildLoaderPlan(selection, FabricSample().version(), real.catalogFetch(), {},
                                 game.path(), {}, &plan, &build, &error),
                 qPrintable(error));
        QVERIFY(build.valid());
        QCOMPARE(build.fullId, QStringLiteral("fabric-loader-0.20.1-1.20.1"));
        QCOMPARE(build.gameVersion, QStringLiteral("1.20.1"));
        QCOMPARE(build.build, QStringLiteral("0.20.1"));
        QCOMPARE(build.layer.value(QStringLiteral("mainClass")).toString(),
                 QStringLiteral("net.fabricmc.loader.impl.launch.knot.KnotClient"));
        QCOMPARE(build.layer.value(QStringLiteral("inheritsFrom")).toString(),
                 QStringLiteral("1.20.1"));
        QCOMPARE(build.versionDirectory,
                 game.path() + "/versions/fabric-loader-0.20.1-1.20.1");
        QVERIFY(build.requiredJavaMajor >= 8);
        QCOMPARE(build.files.size(), 8);
        QVERIFY(!build.layerBody.isEmpty());

        // 清单区分 Fabric Loader（加载器）、Fabric 依赖库与 Fabric API（前置库）。
        const auto *loaderCategory = plan.category(QStringLiteral("Fabric Loader"));
        QVERIFY(loaderCategory);
        QCOMPARE(loaderCategory->count, 1);
        const auto *dependencyCategory = plan.category(QStringLiteral("Fabric 依赖库"));
        QVERIFY(dependencyCategory);
        QCOMPARE(dependencyCategory->count, 7);
        const auto *api = plan.category(QStringLiteral("Fabric API"));
        QVERIFY(api);
        QCOMPARE(api->count, 0);
        QVERIFY(plan.category(QStringLiteral("加载器描述")));
        QCOMPARE(plan.category(QStringLiteral("加载器描述"))->count, 1);
        QVERIFY(build.notes.join(' ').contains(QStringLiteral("Fabric API")));
        QVERIFY(build.notes.join(' ').contains(QStringLiteral("前置库")));
        // 真实 profile 中 intermediary 与 fabric-loader 未声明大小，须如实说明。
        QCOMPARE(plan.unknownSizes, 2);
        QVERIFY(plan.notes.join(' ').contains(QStringLiteral("未声明大小")));
    }

    void planMarksReusableFabricLibraries()
    {
        FabricSample fabric;
        QTemporaryDir game;
        // 写入一个已校验的 Fabric 依赖库，再生成清单：它应计为可复用。
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY(buildLoaderPlan(LoaderSelection{LoaderKind::Fabric, QStringLiteral("0.20.1")},
                                fabric.version(), fabric.net.catalogFetch(), {}, game.path(),
                                {}, &plan, &build, &error));
        const auto item = build.files.first();
        writeFile(game.filePath(item.relativePath), fabric.contents.value(item.label));
        InstallPlan second;
        LoaderBuild secondBuild;
        QVERIFY(buildLoaderPlan(LoaderSelection{LoaderKind::Fabric, QStringLiteral("0.20.1")},
                                fabric.version(), fabric.net.catalogFetch(), {}, game.path(),
                                {}, &second, &secondBuild, &error));
        const auto *loaderCategory = second.category(QStringLiteral("Fabric Loader"));
        const auto *dependencyCategory = second.category(QStringLiteral("Fabric 依赖库"));
        QVERIFY(loaderCategory || dependencyCategory);
        QVERIFY(second.reusableFiles >= 1);
        QVERIFY(second.reusableBytes > 0);
    }

    void builderChoosesLatestStableWhenBuildIsEmpty()
    {
        FabricSample fabric;
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY(buildLoaderPlan(LoaderSelection{LoaderKind::Fabric, {}}, fabric.version(),
                                fabric.net.catalogFetch(), {}, game.path(), {}, &plan, &build,
                                &error));
        QCOMPARE(build.build, QStringLiteral("0.20.1"));
    }

    void unsupportedOrUnknownBuildIsExplained()
    {
        FabricSample fabric;
        fabric.net.bodies.remove(kSingleUrl);
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::Fabric, QStringLiteral("0.20.1")},
                                 fabric.version(), fabric.net.catalogFetch(), {}, game.path(),
                                 {}, &plan, &build, &error));
        QVERIFY(error.contains(QStringLiteral("Fabric Loader")));
        QVERIFY(!build.valid());
    }

    void resolvesLayeredVersionAndDetectsFabric()
    {
        LayeredSample sample;
        mcmeta::LayeredVersion layered;
        QString error;
        QVERIFY2(mcmeta::resolveVersion(sample.profileDirectory, &layered, &error),
                 qPrintable(error));
        QVERIFY(layered.valid());
        QVERIFY(layered.layered);
        QCOMPARE(layered.profileDirectory, sample.profileDirectory);
        QCOMPARE(layered.baseDirectory, sample.baseDirectory);
        QCOMPARE(layered.baseId, QStringLiteral("1.20.1"));
        QCOMPARE(layered.loaderName, QStringLiteral("Fabric Loader"));
        QCOMPARE(layered.loaderVersion, QStringLiteral("0.20.1"));
        QCOMPARE(layered.data.value(QStringLiteral("id")).toString(), sample.profileId);
        QCOMPARE(layered.data.value(QStringLiteral("mainClass")).toString(),
                 QStringLiteral("net.fabricmc.loader.impl.launch.knot.KnotClient"));
        QCOMPARE(layered.data.value(QStringLiteral("libraries")).toArray().size(), 9);
        QCOMPARE(layered.data.value(QStringLiteral("arguments")).toObject()
                     .value(QStringLiteral("game")).toArray().size(), 4);
        QCOMPARE(layered.data.value(QStringLiteral("arguments")).toObject()
                     .value(QStringLiteral("jvm")).toArray().size(), 5);
    }

    void layeredVersionReportsMissingParentAndCycle()
    {
        LayeredSample sample;
        auto profile = QJsonDocument::fromJson(sample.profileBody).object();
        profile.insert(QStringLiteral("inheritsFrom"), QStringLiteral("9.9"));
        writeFile(sample.profileDirectory + '/' + sample.profileId + ".json",
                  QJsonDocument(profile).toJson());
        mcmeta::LayeredVersion layered;
        QString error;
        QVERIFY(!mcmeta::resolveVersion(sample.profileDirectory, &layered, &error));
        QVERIFY2(error.contains(QStringLiteral("找不到继承的原版版本")), qPrintable(error));

        // 两个版本互相继承：必须报告循环而不是无限读取。
        const auto first = sample.gameRoot + "/versions/cycle-a";
        const auto second = sample.gameRoot + "/versions/cycle-b";
        writeFile(first + "/cycle-a.json",
                  R"({"id":"cycle-a","inheritsFrom":"cycle-b"})");
        writeFile(second + "/cycle-b.json",
                  R"({"id":"cycle-b","inheritsFrom":"cycle-a"})");
        QVERIFY(!mcmeta::resolveVersion(first, &layered, &error));
        QVERIFY2(error.contains(QStringLiteral("循环")), qPrintable(error));
    }

    void installsFabricAfterVanillaAndReusesEverything()
    {
        InstallSample sample;
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
        QVERIFY(result.loaderInstalled);
        QCOMPARE(result.loaderBuild.fullId, QStringLiteral("fabric-loader-0.20.1-1.20.1"));
        QCOMPARE(result.loaderBuild.build, QStringLiteral("0.20.1"));
        const auto profileDirectory =
            sample.gameRoot + "/versions/fabric-loader-0.20.1-1.20.1";
        QCOMPARE(result.versionDirectory, profileDirectory);
        QVERIFY(QFileInfo(profileDirectory + "/fabric-loader-0.20.1-1.20.1.json").isFile());
        QVERIFY(QFileInfo(sample.gameRoot + "/versions/1.20.1/1.20.1.jar").isFile());
        QVERIFY(QFileInfo(sample.gameRoot
                          + "/libraries/net/fabricmc/fabric-loader/0.20.1/"
                            "fabric-loader-0.20.1.jar")
                    .isFile());
        QCOMPARE(result.loaderFiles, 9);
        QCOMPARE(result.plan.files.size(), 5);
        QCOMPARE(result.files, result.plan.files.size() + result.loaderFiles);
        QCOMPARE(result.plan.category(QStringLiteral("Fabric Loader"))->count, 1);
        QCOMPARE(result.plan.category(QStringLiteral("Fabric API"))->count, 0);
        QVERIFY(result.notes.join(' ').contains(QStringLiteral("Fabric API")));
        QVERIFY(result.downloaded > 0);

        const auto second = run(sample.request());
        QVERIFY2(second.ok, qPrintable(second.error));
        QCOMPARE(second.downloaded, 0);
        QCOMPARE(second.reused, second.files);
        QCOMPARE(second.versionDirectory, profileDirectory);
    }

    void installsJavaAndFabricWithoutPreinstalledJava()
    {
        InstallSample sample;
        const auto result = run(sample.request(true));
        QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
        QVERIFY(result.loaderInstalled);
        QVERIFY(result.java.isValid());
        QCOMPARE(result.java.major, 17);
        QVERIFY(result.javaDownloaded);
        QVERIFY(QFileInfo(result.java.executable).isExecutable());
        QVERIFY(QFileInfo(result.versionDirectory + "/fabric-loader-0.20.1-1.20.1.json")
                    .isFile());
        QVERIFY(QFileInfo(sample.gameRoot + "/versions/1.20.1/1.20.1.jar").isFile());
        // 只确认一次：原版、Java 与 Fabric 同时就绪，返回的版本目录就是加载器层。
        QCOMPARE(result.versionDirectory,
                 sample.gameRoot + "/versions/fabric-loader-0.20.1-1.20.1");
    }

    void failedFabricDownloadKeepsVanillaAndIsNotReportedInstalled()
    {
        InstallSample sample;
        sample.net.failed << FabricSample::mavenUrl(
            QStringLiteral("net.fabricmc:fabric-loader:0.20.1"));
        const auto result = run(sample.request());
        QVERIFY(!result.ok);
        QVERIFY(!result.loaderInstalled);
        QVERIFY(result.error.contains(QStringLiteral("原版游戏文件已安装")));
        QVERIFY(result.error.contains(QStringLiteral("Fabric Loader")));
        QVERIFY(result.failures.size() >= 1);
        QCOMPARE(result.versionDirectory, sample.gameRoot + "/versions/1.20.1");
        QVERIFY(QFileInfo(sample.gameRoot + "/versions/1.20.1/1.20.1.jar").isFile());
        QVERIFY(!QFileInfo::exists(sample.gameRoot
                                   + "/versions/fabric-loader-0.20.1-1.20.1/"
                                     "fabric-loader-0.20.1-1.20.1.json"));

        // 恢复后重试：原版文件继续复用，加载器补齐后成功。
        sample.net.failed.clear();
        const auto retry = run(sample.request());
        QVERIFY2(retry.ok, qPrintable(retry.error));
        QVERIFY(retry.loaderInstalled);
        QCOMPARE(retry.versionDirectory,
                 sample.gameRoot + "/versions/fabric-loader-0.20.1-1.20.1");
        QVERIFY(retry.downloaded < retry.files);
    }

    // 加载器下载失败时，本地补件与暂停数量必须进入 InstallResult 计数与来源摘要，
    // 成功补齐后也保持同一口径。
    void loaderFailureReportsLocalAndPausedInResultAndSummary()
    {
        InstallSample sample;
        QStringList names = sample.fabric.contents.keys();
        std::sort(names.begin(), names.end());
        QVERIFY(names.size() >= 2);
        const auto urlA = FabricSample::mavenUrl(names.at(0));
        const auto urlB = FabricSample::mavenUrl(names.at(1));
        const auto relA = QStringLiteral("libraries/") + urlA.mid(kMaven.size());
        const auto relB = QStringLiteral("libraries/") + urlB.mid(kMaven.size());
        sample.net.failed << urlA << urlB;

        const auto localA = sample.temp.filePath("fabric-local-a.jar");
        writeFile(localA, sample.fabric.contents.value(names.at(0)));
        const auto localB = sample.temp.filePath("fabric-local-b.jar");
        writeFile(localB, sample.fabric.contents.value(names.at(1)));

        auto request = sample.request();
        request.source = DownloadSourcePolicy::locked(DownloadSource::Official);
        request.downloadOptions.retries = 0;
        request.downloadOptions.retryDelayMs = 0;
        request.downloadOptions.sourceSwitchDelayMs = 0;
        request.downloadOptions.recoveries[relA].localFile = localA;

        const auto failed = run(request);
        QVERIFY(!failed.ok);
        QVERIFY(!failed.loaderInstalled);
        QCOMPARE(failed.local, 1);
        QVERIFY(failed.paused >= 1);
        QVERIFY2(failed.sourceSummary.contains(QStringLiteral("本地补件 1 个")),
                 qPrintable(failed.sourceSummary));
        QVERIFY2(failed.sourceSummary.contains(QStringLiteral("已暂停")),
                 qPrintable(failed.sourceSummary));
        QVERIFY2(failed.notes.join(QStringLiteral("\n"))
                     .contains(QStringLiteral("实际来源：") + failed.sourceSummary),
                 qPrintable(failed.notes.join(QStringLiteral("\n"))));
        QVERIFY(!failed.pausedFiles.isEmpty());
        QVERIFY(!QFileInfo::exists(sample.gameRoot
                                   + "/versions/fabric-loader-0.20.1-1.20.1/"
                                     "fabric-loader-0.20.1-1.20.1.json"));

        request.downloadOptions.recoveries[relB].localFile = localB;
        const auto recovered = run(request);
        QVERIFY2(recovered.ok,
                 qPrintable(recovered.error + '\n' + recovered.failures.join('\n')));
        QVERIFY(recovered.loaderInstalled);
        QCOMPARE(recovered.local, 2);
        QCOMPARE(recovered.paused, 0);
        QVERIFY2(recovered.sourceSummary.contains(QStringLiteral("本地补件 2 个")),
                 qPrintable(recovered.sourceSummary));
        QVERIFY2(recovered.notes.join(QStringLiteral("\n"))
                     .contains(QStringLiteral("实际来源：") + recovered.sourceSummary),
                 qPrintable(recovered.notes.join(QStringLiteral("\n"))));
    }

    void mismatchedFabricProfileIsRejectedBeforeWriting()
    {
        InstallSample sample;
        auto profile = QJsonDocument(sample.fabric.profile).object();
        profile.insert(QStringLiteral("inheritsFrom"), QStringLiteral("1.20.2"));
        const auto body = QJsonDocument(profile).toJson();
        sample.net.bodies.insert(kProfileUrl, body);
        const auto result = run(sample.request());
        QVERIFY(!result.ok);
        QVERIFY2(result.error.contains(QStringLiteral("针对的是 Minecraft")),
                 qPrintable(result.error));
        QVERIFY(!QFileInfo::exists(sample.gameRoot + "/versions/1.20.1/1.20.1.jar"));
    }

    void readinessReportsFabricEvidenceAndMissingLibrary()
    {
        InstallSample sample;
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error));
        const auto java = makeJava(sample.temp);
        auto future = checkLocalGame(result.versionDirectory, java);
        future.waitForFinished();
        const auto report = future.result();
        QVERIFY2(report.ready(), qPrintable(report.issues.join('\n')));
        QCOMPARE(report.version, QStringLiteral("1.20.1"));
        QCOMPARE(report.loaderName, QStringLiteral("Fabric Loader"));
        QCOMPARE(report.loaderVersion, QStringLiteral("0.20.1"));
        QCOMPARE(report.loaderProfile, QStringLiteral("fabric-loader-0.20.1-1.20.1"));
        QCOMPARE(report.baseVersionDirectory,
                 sample.gameRoot + "/versions/1.20.1");
        QVERIFY(report.notes.join(' ').contains(QStringLiteral("安装包含 Fabric Loader 0.20.1")));

        QFile::remove(sample.gameRoot
                      + "/libraries/net/fabricmc/fabric-loader/0.20.1/"
                        "fabric-loader-0.20.1.jar");
        auto broken = checkLocalGame(result.versionDirectory, java);
        broken.waitForFinished();
        const auto brokenReport = broken.result();
        QVERIFY(!brokenReport.ready());
        QVERIFY2(brokenReport.issues.join(' ').contains(QStringLiteral("fabric-loader")),
                 qPrintable(brokenReport.issues.join('\n')));
    }

    void launchUsesFabricMainClassAndLibraries()
    {
        InstallSample sample;
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error));
        const auto capture = sample.temp.filePath("capture");
        auto java = makeJava(sample.temp, capture);
        GameLauncher launcher;
        QSignalSpy phases(&launcher, &GameLauncher::phaseChanged);
        launcher.start({result.versionDirectory, java, QStringLiteral("Tester"),
                        sample.temp.filePath("instance")});
        for (int attempt = 0; attempt < 100 && phases.count() == 0; ++attempt)
            QTest::qWait(50);
        QVERIFY(!phases.isEmpty());
        const auto command = launcher.commandLine();
        QVERIFY2(command.contains(QStringLiteral(
                     "net.fabricmc.loader.impl.launch.knot.KnotClient")),
                 qPrintable(command));
        QVERIFY2(command.contains(QStringLiteral("fabric-loader-0.20.1.jar")),
                 qPrintable(command));
        QVERIFY(command.contains(QStringLiteral("1.20.1.jar")));
        // 假 Java 收到的 --version 是加载器层标识，而不是只启动原版。
        // 重定向文件可能先出现、参数稍后才写完：等完整参数出现再核对。
        QString received;
        for (int attempt = 0; attempt < 100; ++attempt) {
            QFile args(capture + "/args.txt");
            if (args.open(QIODevice::ReadOnly)) {
                received = QString::fromUtf8(args.readAll());
                if (received.contains(QStringLiteral("fabric-loader-0.20.1-1.20.1"))) break;
            }
            QTest::qWait(50);
        }
        QVERIFY2(received.contains(QStringLiteral("fabric-loader-0.20.1-1.20.1")),
                 qPrintable(received));
        launcher.stop();
    }

    void launchRefusesMissingFabricLibrary()
    {
        InstallSample sample;
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error));
        QFile::remove(sample.gameRoot
                      + "/libraries/net/fabricmc/fabric-loader/0.20.1/"
                        "fabric-loader-0.20.1.jar");
        const auto java = makeJava(sample.temp);
        GameLauncher launcher;
        QSignalSpy phases(&launcher, &GameLauncher::phaseChanged);
        launcher.start({result.versionDirectory, java, QStringLiteral("Tester"),
                        sample.temp.filePath("instance")});
        QVERIFY(!launcher.running());
        QVERIFY(!phases.isEmpty());
        const auto detail = phases.last().at(1).toString();
        QVERIFY2(detail.contains(QStringLiteral("启动所需文件缺失")), qPrintable(detail));
        QVERIFY2(detail.contains(QStringLiteral("fabric-loader")), qPrintable(detail));
    }

    void previewSeparatesFabricLoaderFromFabricApi()
    {
        InstallSample sample;
        auto future = previewVersion(sample.vanilla.version, sample.net.catalogFetch(),
                                     CatalogCache{sample.temp.filePath("preview-cache")},
                                     sample.gameRoot, QStringLiteral("fabric"),
                                     QStringLiteral("0.20.1"), sample.gameRoot, {}, false);
        future.waitForFinished();
        const auto preview = future.result();
        QVERIFY2(preview.loaded, qPrintable(preview.error));
        QVERIFY(preview.loaderError.isEmpty());
        QCOMPARE(preview.loaderFamily, QStringLiteral("Fabric Loader"));
        QCOMPARE(preview.loaderBuild, QStringLiteral("0.20.1"));
        QCOMPARE(preview.loaderFullId, QStringLiteral("fabric-loader-0.20.1-1.20.1"));
        QCOMPARE(preview.loaderVersionDirectory,
                 sample.gameRoot + "/versions/fabric-loader-0.20.1-1.20.1");
        QCOMPARE(preview.category(QStringLiteral("Fabric Loader"))->count, 1);
        const auto *api = preview.category(QStringLiteral("Fabric API"));
        QVERIFY(api);
        QCOMPARE(api->count, 0);
        QVERIFY(preview.notes.join(' ').contains(QStringLiteral("Fabric API")));
        QCOMPARE(preview.javaMajor, 17);
        QVERIFY(preview.downloadBytes > 0);
    }

    void previewExplainsUnavailableFabricAndBlocksInstall()
    {
        InstallSample sample;
        sample.net.bodies.remove(kSingleUrl);
        auto future = previewVersion(sample.vanilla.version, sample.net.catalogFetch(), {},
                                     sample.gameRoot, QStringLiteral("fabric"),
                                     QStringLiteral("0.20.1"), sample.gameRoot, {}, false);
        future.waitForFinished();
        const auto preview = future.result();
        QVERIFY(preview.loaded);
        QVERIFY(!preview.loaderError.isEmpty());
        QVERIFY(preview.loaderError.contains(QStringLiteral("Fabric Loader")));
        QVERIFY(preview.notes.join(' ').contains(QStringLiteral("Fabric Loader")));
    }

    void fabricInstanceIsIndependentFromVanillaInstance()
    {
        LayeredSample sample;
        QTemporaryDir data;
        InstanceStore store(data.filePath("instances.json"));
        const auto java = makeJava(sample.temp);
        const auto vanilla = store.create({sample.baseDirectory, QString(), java});
        QVERIFY2(vanilla.isValid(), qPrintable(vanilla.id));
        QCOMPARE(vanilla.gameVersion, QStringLiteral("1.20.1"));
        const auto fabric = store.create({sample.profileDirectory, QStringLiteral("Fabric"),
                                          java});
        QVERIFY2(fabric.isValid(), qPrintable(fabric.id));
        QCOMPARE(fabric.gameVersion, QStringLiteral("1.20.1"));
        QVERIFY(fabric.id != vanilla.id);
        QVERIFY(fabric.directory != vanilla.directory);
        QVERIFY(fabric.versionDirectory != vanilla.versionDirectory);
        // 每套实例拥有自己的存档、模组与配置目录。
        for (const auto &instance : {vanilla, fabric}) {
            QVERIFY(QFileInfo(instance.savesDirectory()).isDir());
            QVERIFY(QFileInfo(instance.modsDirectory()).isDir());
            QVERIFY(QFileInfo(instance.configDirectory()).isDir());
        }
        QVERIFY(store.remove(fabric.id));
        QVERIFY(store.instance(vanilla.id).isValid());
        QVERIFY(QFileInfo(vanilla.savesDirectory()).isDir());
    }
};

QTEST_MAIN(TestFabric)
#include "tst_fabric.moc"
