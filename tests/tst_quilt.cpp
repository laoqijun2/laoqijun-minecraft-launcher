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
#include <QSharedPointer>
#include <QSignalSpy>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QtTest>

namespace {

QByteArray fixture(const QString &name)
{
    static const QString anchor = QFINDTESTDATA("fixtures/quilt/loader-list-1.20.1.json");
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

const QString kListUrl = QStringLiteral("https://meta.quiltmc.org/v3/versions/loader/1.20.1");
const QString kMeta = QStringLiteral("https://meta.quiltmc.org/v3/versions/loader/");
const QString kQuiltMaven = QStringLiteral("https://maven.quiltmc.org/repository/release/");
const QString kFabricMaven = QStringLiteral("https://maven.fabricmc.net/");

QString buildUrl(const QString &build)
{
    return kMeta + QStringLiteral("1.20.1/") + build;
}

QString profileUrl(const QString &build)
{
    return buildUrl(build) + QStringLiteral("/profile/json");
}

QString mavenUrlFor(const QString &name, const QString &baseUrl)
{
    const auto parts = name.split(':');
    if (parts.size() < 3) return {};
    auto path = parts.at(0);
    path.replace('.', '/');
    path += '/' + parts.at(1) + '/' + parts.at(2) + '/' + parts.at(1) + '-' + parts.at(2);
    if (parts.size() > 3) path += '-' + parts.at(3);
    return baseUrl + path + QStringLiteral(".jar");
}

QJsonObject sidecarMap(const QString &name)
{
    return QJsonDocument::fromJson(fixture(name)).object();
}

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
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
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
            requested << url.toString();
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

// 真实的 Quilt Meta 响应（列表、构建信息、profile、官方 Maven 的 .sha1）。
// realNet() 原样返回录制内容用于核对来源与校验值；安装类测试把依赖替换成小
// 文件并同步改写构建信息里的哈希，真正走下载、校验与复用路径。
struct QuiltSample {
    QByteArray listBody = fixture("loader-list-1.20.1.json");
    QJsonObject build024 = QJsonDocument::fromJson(fixture("build-1.20.1-0.24.0.json")).object();
    QJsonObject profile024 =
        QJsonDocument::fromJson(fixture("profile-1.20.1-0.24.0.json")).object();
    QJsonObject build030 = QJsonDocument::fromJson(fixture("build-1.20.1-0.30.2.json")).object();
    QJsonObject profile030 =
        QJsonDocument::fromJson(fixture("profile-1.20.1-0.30.2.json")).object();
    QHash<QString, QByteArray> contents;
    FakeNet net;

    explicit QuiltSample(bool fakeContent = true)
    {
        net.bodies.insert(kListUrl, listBody);
        for (const auto &build : {QStringLiteral("0.24.0"), QStringLiteral("0.30.2")}) {
            auto info = build == QStringLiteral("0.24.0") ? build024 : build030;
            auto profile = build == QStringLiteral("0.24.0") ? profile024 : profile030;
            if (fakeContent) {
                QJsonArray libraries;
                for (const auto &entry : profile.value(QStringLiteral("libraries")).toArray()) {
                    auto library = entry.toObject();
                    const auto name = library.value(QStringLiteral("name")).toString();
                    const auto content = QByteArrayLiteral("quilt-library:") + name.toUtf8();
                    contents.insert(name, content);
                    libraries.append(library);
                }
                profile.insert(QStringLiteral("libraries"), libraries);
                // 构建信息里的 loader/hashed 哈希与大小改为小文件的真实值，
                // 其余依赖继续从 .sha1 文件取得。
                const auto patchObject = [&](const QString &key) {
                    auto object = info.value(key).toObject();
                    const auto maven = object.value(QStringLiteral("maven")).toString();
                    if (!contents.contains(maven)) return;
                    const auto content = contents.value(maven);
                    auto hashes = object.value(QStringLiteral("hashes")).toObject();
                    hashes.insert(QStringLiteral("sha1"), QString::fromLatin1(digest(content)));
                    object.insert(QStringLiteral("hashes"), hashes);
                    object.insert(QStringLiteral("file_size"), content.size());
                    info.insert(key, object);
                };
                patchObject(QStringLiteral("loader"));
                patchObject(QStringLiteral("hashed"));
                for (auto it = contents.constBegin(); it != contents.constEnd(); ++it) {
                    const auto library = findLibrary(profile, it.key());
                    const auto base = library.value(QStringLiteral("url")).toString();
                    const auto jarUrl = mavenUrlFor(it.key(), base.isEmpty() ? kQuiltMaven : base);
                    net.bodies.insert(jarUrl, it.value());
                    net.bodies.insert(jarUrl + QStringLiteral(".sha1"),
                                      digest(it.value()));
                }
            } else {
                const auto sidecars =
                    sidecarMap(build == QStringLiteral("0.24.0")
                                   ? QStringLiteral("sha1-1.20.1-0.24.0.json")
                                   : QStringLiteral("sha1-1.20.1-0.30.2.json"));
                for (auto it = sidecars.constBegin(); it != sidecars.constEnd(); ++it) {
                    const auto library = findLibrary(profile, it.key());
                    const auto base = library.value(QStringLiteral("url")).toString();
                    const auto jarUrl = mavenUrlFor(it.key(), base.isEmpty() ? kQuiltMaven : base);
                    net.bodies.insert(jarUrl + QStringLiteral(".sha1"),
                                      it.value().toString().toUtf8());
                }
            }
            net.bodies.insert(buildUrl(build),
                              QJsonDocument(info).toJson(QJsonDocument::Compact));
            net.bodies.insert(profileUrl(build),
                              QJsonDocument(profile).toJson(QJsonDocument::Compact));
        }
    }

    static QJsonObject findLibrary(const QJsonObject &profile, const QString &name)
    {
        for (const auto &entry : profile.value(QStringLiteral("libraries")).toArray()) {
            const auto library = entry.toObject();
            if (library.value(QStringLiteral("name")).toString() == name) return library;
        }
        return {};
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
        clientDownload.insert(QStringLiteral("sha1"), QString::fromLatin1(digest(client)));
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

struct InstallSample {
    QTemporaryDir temp;
    VanillaSample vanilla;
    QuiltSample quilt;
    FakeNet net;
    QString gameRoot = temp.filePath("managed");

    InstallSample()
    {
        net.bodies = vanilla.net.bodies;
        for (auto it = quilt.net.bodies.constBegin(); it != quilt.net.bodies.constEnd(); ++it)
            net.bodies.insert(it.key(), it.value());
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
        request.loader = LoaderSelection{LoaderKind::Quilt, QStringLiteral("0.24.0")};
        return request;
    }
};

} // namespace

class TestQuilt : public QObject {
    Q_OBJECT

private slots:
    void loadsQuiltCatalogFromOfficialShape()
    {
        FakeNet net;
        net.bodies.insert(kListUrl, fixture("loader-list-1.20.1.json"));
        QTemporaryDir cache;
        const auto catalog = loadLoaderCatalog(LoaderKind::Quilt, QStringLiteral("1.20.1"),
                                               net.catalogFetch(), CatalogCache{cache.path()});
        QVERIFY2(catalog.loaded, qPrintable(catalog.error));
        QVERIFY(catalog.error.isEmpty());
        QCOMPARE(catalog.familyName, QStringLiteral("Quilt Loader"));
        QVERIFY(catalog.kind == LoaderKind::Quilt);
        QVERIFY(catalog.entries.size() >= 4);
        const auto *recommended = catalog.latestStable();
        QVERIFY(recommended);
        // 当前 Quilt Meta 对 1.20.1 的最新稳定版是 0.30.2；0.31.0-beta.9 是预发布版。
        QCOMPARE(recommended->build, QStringLiteral("0.30.2"));
        QVERIFY(recommended->stable);
        QVERIFY(recommended->recommended);
        QCOMPARE(recommended->requiredJavaMajor, 8);
        const auto *stable = catalog.entry(QStringLiteral("0.24.0"));
        QVERIFY(stable);
        QVERIFY(stable->stable);
        QVERIFY(!stable->recommended);
        const auto *beta = catalog.entry(QStringLiteral("0.31.0-beta.9"));
        QVERIFY(beta);
        QVERIFY(!beta->stable);
        const auto *oldBeta = catalog.entry(QStringLiteral("0.20.0-beta.9"));
        QVERIFY(oldBeta);
        QVERIFY(!oldBeta->stable);
        QCOMPARE(oldBeta->requiredJavaMajor, 0);
        // 发行版按版本号从新到旧列出，预发布版不抢在稳定版前面被推荐。
        QVERIFY(catalog.entries.first().build == QStringLiteral("0.31.0-beta.9"));
        QVERIFY(catalog.entries.at(1).build == QStringLiteral("0.30.2"));
        QVERIFY(catalog.entries.at(2).build == QStringLiteral("0.30.1"));
        QVERIFY(catalog.entries.at(3).build == QStringLiteral("0.24.0"));
        // 上游响应写入缓存。
        QVERIFY(QFileInfo(cache.path() + "/quilt").isDir());
    }

    void catalogExplainsUnsupportedGameVersion()
    {
        // Quilt Meta 对未收录的游戏版本返回 404：保留玩家选择并说明没有匹配发行版。
        QTemporaryDir cache;
        auto missing = loadLoaderCatalog(LoaderKind::Quilt, QStringLiteral("1.8.9"),
                                         [&](const QUrl &, QByteArray *, QString *error) {
                                             *error = QStringLiteral("HTTP 404");
                                             return false;
                                         },
                                         CatalogCache{cache.path()});
        QVERIFY(!missing.loaded);
        QVERIFY(missing.entries.isEmpty());
        QVERIFY2(missing.error.contains(QStringLiteral("没有适用于 Minecraft 1.8.9")),
                 qPrintable(missing.error));
        QVERIFY(missing.error.contains(QStringLiteral("Quilt Meta")));

        // 上游返回空列表时同样说明原因，而不是显示一个空列表。
        FakeNet empty;
        empty.bodies.insert(kListUrl, fixture("loaders-unsupported.json"));
        const auto none = loadLoaderCatalog(LoaderKind::Quilt, QStringLiteral("1.20.1"),
                                            empty.catalogFetch(), {});
        QVERIFY(none.loaded);
        QVERIFY(none.entries.isEmpty());
        QVERIFY(!none.latestStable());
        QVERIFY2(none.error.contains(QStringLiteral("没有适用于")), qPrintable(none.error));
    }

    void catalogReportsFetchFailureWithMeaningfulReason()
    {
        QTemporaryDir cache;
        const auto catalog =
            loadLoaderCatalog(LoaderKind::Quilt, QStringLiteral("1.20.1"),
                              [](const QUrl &, QByteArray *, QString *error) {
                                  *error = QStringLiteral("连接超时");
                                  return false;
                              },
                              CatalogCache{cache.path()});
        QVERIFY(!catalog.loaded);
        QVERIFY2(catalog.error.contains(QStringLiteral("无法获取 Quilt Loader 发行版")),
                 qPrintable(catalog.error));
        QVERIFY(catalog.error.contains(QStringLiteral("连接超时")));
    }

    void catalogFallsBackToCacheWhenFetchFails()
    {
        QTemporaryDir cache;
        FakeNet first;
        first.bodies.insert(kListUrl, fixture("loader-list-1.20.1.json"));
        const auto online = loadLoaderCatalog(LoaderKind::Quilt, QStringLiteral("1.20.1"),
                                              first.catalogFetch(), CatalogCache{cache.path()});
        QVERIFY2(online.loaded, qPrintable(online.error));
        QVERIFY(!online.fromCache);

        FakeNet offline;
        const auto cached = loadLoaderCatalog(LoaderKind::Quilt, QStringLiteral("1.20.1"),
                                              offline.catalogFetch(), CatalogCache{cache.path()});
        QVERIFY2(cached.loaded, qPrintable(cached.error));
        QVERIFY(cached.fromCache);
        QCOMPARE(cached.entries.size(), online.entries.size());
        QCOMPARE(cached.latestStable()->build, QStringLiteral("0.30.2"));
        QVERIFY(cached.notes.join(' ').contains(QStringLiteral("缓存")));
    }

    void buildsQuiltPlanFromRealOfficialProfile()
    {
        QuiltSample sample(false);
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        const auto ok = buildLoaderPlan(
            LoaderSelection{LoaderKind::Quilt, QStringLiteral("0.24.0")}, sample.version(),
            sample.net.catalogFetch(), {}, game.path(), {}, &plan, &build, &error);
        QVERIFY2(ok, qPrintable(error));
        QVERIFY(build.valid());
        QCOMPARE(build.kind, LoaderKind::Quilt);
        QCOMPARE(build.fullId, QStringLiteral("quilt-loader-0.24.0-1.20.1"));
        QCOMPARE(build.gameVersion, QStringLiteral("1.20.1"));
        QCOMPARE(build.build, QStringLiteral("0.24.0"));
        QCOMPARE(build.layer.value(QStringLiteral("mainClass")).toString(),
                 QStringLiteral("org.quiltmc.loader.impl.launch.knot.KnotClient"));
        QCOMPARE(build.layer.value(QStringLiteral("inheritsFrom")).toString(),
                 QStringLiteral("1.20.1"));
        QCOMPARE(build.versionDirectory,
                 game.path() + "/versions/quilt-loader-0.24.0-1.20.1");
        QVERIFY(build.requiredJavaMajor >= 8);
        QCOMPARE(build.files.size(), 14);
        QVERIFY(!build.layerBody.isEmpty());
        QCOMPARE(build.layerBody, QJsonDocument(build.layer).toJson(QJsonDocument::Indented));

        // 清单区分 Quilt Loader 自身、它的依赖与启动器写入的层描述。
        const auto *loaderCategory = plan.category(QStringLiteral("Quilt Loader"));
        QVERIFY(loaderCategory);
        QCOMPARE(loaderCategory->count, 1);
        const auto *dependencyCategory = plan.category(QStringLiteral("Quilt 依赖库"));
        QVERIFY(dependencyCategory);
        QCOMPARE(dependencyCategory->count, 13);
        const auto *layerCategory = plan.category(QStringLiteral("加载器描述"));
        QVERIFY(layerCategory);
        QCOMPARE(layerCategory->count, 1);
        QCOMPARE(plan.unknownSizes, 12);
        QVERIFY(plan.notes.join(' ').contains(QStringLiteral("未声明大小")));
        QVERIFY(build.notes.join(' ').contains(QStringLiteral("QSL")));
        QVERIFY(build.notes.join(' ').contains(QStringLiteral("官方 Maven")));
        QVERIFY(plan.notes.join(' ').contains(QStringLiteral("meta.quiltmc.org")));

        // 内容标识来自 Quilt 官方构建信息与官方 Maven 的 .sha1 文件。
        const auto itemFor = [&](const QString &maven) {
            for (const auto &item : build.files) {
                if (item.label == maven) return item;
            }
            return DownloadItem{};
        };
        const auto loaderItem =
            itemFor(QStringLiteral("org.quiltmc:quilt-loader:0.24.0"));
        QCOMPARE(loaderItem.sha1, QStringLiteral("4871568efbf6714774904c97b438d2b2bb7f4eba"));
        QCOMPARE(loaderItem.size, 1835091);
        QCOMPARE(loaderItem.category, QStringLiteral("Quilt Loader"));
        QCOMPARE(loaderItem.url.toString(),
                 QStringLiteral("https://maven.quiltmc.org/repository/release/org/quiltmc/"
                                "quilt-loader/0.24.0/quilt-loader-0.24.0.jar"));
        const auto hashedItem = itemFor(QStringLiteral("org.quiltmc:hashed:1.20.1"));
        QCOMPARE(hashedItem.sha1, QStringLiteral("2348b0ec7955c354ecb49f700b8a7b3f78e65a75"));
        QCOMPARE(hashedItem.size, 798778);
        const auto intermediaryItem =
            itemFor(QStringLiteral("net.fabricmc:intermediary:1.20.1"));
        QCOMPARE(intermediaryItem.sha1,
                 QStringLiteral("97d0bff94981e37bd7a4362deee53c9a84e3fb21"));
        QCOMPARE(intermediaryItem.size, -1);
        QCOMPARE(intermediaryItem.category, QStringLiteral("Quilt 依赖库"));
        QCOMPARE(intermediaryItem.url.toString(),
                 QStringLiteral("https://maven.fabricmc.net/net/fabricmc/intermediary/1.20.1/"
                                "intermediary-1.20.1.jar"));
        // profile 中缺少 inline sha1 的库都要向对应官方 Maven 取 .sha1。
        QVERIFY(sample.net.requested.join(' ').contains(QStringLiteral(
            "https://maven.fabricmc.net/net/fabricmc/intermediary/1.20.1/"
            "intermediary-1.20.1.jar.sha1")));
    }

    void planMarksReusableQuiltLibraries()
    {
        QuiltSample sample;
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY2(buildLoaderPlan(LoaderSelection{LoaderKind::Quilt, QStringLiteral("0.30.2")},
                                 sample.version(), sample.net.catalogFetch(), {}, game.path(), {},
                                 &plan, &build, &error),
                 qPrintable(error));
        QVERIFY(build.valid());
        // 选取声明了大小的加载器依赖：可复用字节数才能计入清单。
        DownloadItem item;
        for (const auto &candidate : build.files) {
            if (candidate.label == QStringLiteral("org.quiltmc:quilt-loader:0.30.2")) item = candidate;
        }
        QVERIFY(!item.label.isEmpty());
        writeFile(game.filePath(item.relativePath), sample.contents.value(item.label));
        InstallPlan second;
        LoaderBuild secondBuild;
        QVERIFY2(buildLoaderPlan(LoaderSelection{LoaderKind::Quilt, QStringLiteral("0.30.2")},
                                 sample.version(), sample.net.catalogFetch(), {}, game.path(), {},
                                 &second, &secondBuild, &error),
                 qPrintable(error));
        QVERIFY(second.reusableFiles >= 1);
        QVERIFY(second.reusableBytes > 0);
        QCOMPARE(second.category(QStringLiteral("Quilt Loader"))->reusable, 1);
    }

    void builderChoosesLatestStableWhenBuildIsEmpty()
    {
        QuiltSample sample;
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY2(buildLoaderPlan(LoaderSelection{LoaderKind::Quilt, {}}, sample.version(),
                                 sample.net.catalogFetch(), {}, game.path(), {}, &plan, &build,
                                 &error),
                 qPrintable(error));
        QCOMPARE(build.build, QStringLiteral("0.30.2"));
        QCOMPARE(build.fullId, QStringLiteral("quilt-loader-0.30.2-1.20.1"));
        QVERIFY(build.notes.join(' ').contains(QStringLiteral("meta.quiltmc.org")));
    }

    void unsupportedOrUnknownBuildIsExplained()
    {
        QuiltSample sample;
        sample.net.bodies.remove(buildUrl(QStringLiteral("0.24.0")));
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::Quilt, QStringLiteral("0.24.0")},
                                 sample.version(), sample.net.catalogFetch(), {}, game.path(), {},
                                 &plan, &build, &error));
        QVERIFY2(error.contains(QStringLiteral("Quilt Loader")), qPrintable(error));
        QVERIFY(error.contains(QStringLiteral("无法获取")));
        QVERIFY(!build.valid());
        QVERIFY(!build.error.isEmpty());

        // 没有任何稳定版时如实说明，不擅自替玩家改选预发布构建。
        QTemporaryDir emptyGame;
        InstallPlan betaPlan;
        LoaderBuild betaBuild;
        QString betaError;
        FakeNet betaOnly;
        betaOnly.bodies.insert(kListUrl,
                               QByteArrayLiteral("[{\"loader\":{\"version\":\"0.31.0-beta.9\"},"
                                                 "\"launcherMeta\":{\"min_java_version\":8}}]"));
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::Quilt, {}}, sample.version(),
                                 betaOnly.catalogFetch(), {}, emptyGame.path(), {}, &betaPlan,
                                 &betaBuild, &betaError));
        QVERIFY2(betaError.contains(QStringLiteral("稳定发行版")), qPrintable(betaError));
    }

    void mismatchedQuiltProfileIsRejected()
    {
        QuiltSample sample;
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;

        // inheritsFrom 与所选游戏版本不符。
        auto wrongParent = sample.profile024;
        wrongParent.insert(QStringLiteral("inheritsFrom"), QStringLiteral("1.20.2"));
        sample.net.bodies.insert(profileUrl(QStringLiteral("0.24.0")),
                                 QJsonDocument(wrongParent).toJson(QJsonDocument::Compact));
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::Quilt, QStringLiteral("0.24.0")},
                                 sample.version(), sample.net.catalogFetch(), {}, game.path(), {},
                                 &plan, &build, &error));
        QVERIFY2(error.contains(QStringLiteral("针对的是 Minecraft 1.20.2")), qPrintable(error));

        // 主类与构建信息不一致。
        QuiltSample sample2;
        auto wrongMain = sample2.profile024;
        wrongMain.insert(QStringLiteral("mainClass"),
                         QStringLiteral("net.minecraft.client.main.Main"));
        sample2.net.bodies.insert(profileUrl(QStringLiteral("0.24.0")),
                                  QJsonDocument(wrongMain).toJson(QJsonDocument::Compact));
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::Quilt, QStringLiteral("0.24.0")},
                                 sample2.version(), sample2.net.catalogFetch(), {}, game.path(),
                                 {}, &plan, &build, &error));
        QVERIFY2(error.contains(QStringLiteral("主类")), qPrintable(error));

        // profile 没有引用所选构建的 quilt-loader 依赖。
        QuiltSample sample3;
        auto wrongLibs = sample3.profile024;
        QJsonArray libs;
        for (const auto &entry : wrongLibs.value(QStringLiteral("libraries")).toArray()) {
            const auto name = entry.toObject().value(QStringLiteral("name")).toString();
            if (name == QStringLiteral("org.quiltmc:quilt-loader:0.24.0")) continue;
            libs.append(entry);
        }
        wrongLibs.insert(QStringLiteral("libraries"), libs);
        sample3.net.bodies.insert(profileUrl(QStringLiteral("0.24.0")),
                                  QJsonDocument(wrongLibs).toJson(QJsonDocument::Compact));
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::Quilt, QStringLiteral("0.24.0")},
                                 sample3.version(), sample3.net.catalogFetch(), {}, game.path(),
                                 {}, &plan, &build, &error));
        QVERIFY2(error.contains(QStringLiteral("加载器依赖")), qPrintable(error));

        // 依赖地址不在允许的官方 Maven 内。
        QuiltSample sample4;
        auto wrongUrl = sample4.profile024;
        QJsonArray libs4;
        for (const auto &entry : wrongUrl.value(QStringLiteral("libraries")).toArray()) {
            auto library = entry.toObject();
            if (library.value(QStringLiteral("name")).toString()
                == QStringLiteral("net.fabricmc:intermediary:1.20.1")) {
                library.insert(QStringLiteral("url"),
                               QStringLiteral("https://example.invalid/maven/"));
            }
            libs4.append(library);
        }
        wrongUrl.insert(QStringLiteral("libraries"), libs4);
        sample4.net.bodies.insert(profileUrl(QStringLiteral("0.24.0")),
                                  QJsonDocument(wrongUrl).toJson(QJsonDocument::Compact));
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::Quilt, QStringLiteral("0.24.0")},
                                 sample4.version(), sample4.net.catalogFetch(), {}, game.path(),
                                 {}, &plan, &build, &error));
        QVERIFY2(error.contains(QStringLiteral("官方 Maven")), qPrintable(error));

        // 缺少 SHA1 的依赖必须失败，不能把未校验的内容放进游戏。
        QuiltSample sample5;
        sample5.net.bodies.remove(
            QByteArrayLiteral("https://maven.fabricmc.net/net/fabricmc/intermediary/1.20.1/"
                              "intermediary-1.20.1.jar.sha1"));
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::Quilt, QStringLiteral("0.24.0")},
                                 sample5.version(), sample5.net.catalogFetch(), {}, game.path(),
                                 {}, &plan, &build, &error));
        QVERIFY2(error.contains(QStringLiteral("SHA1")), qPrintable(error));
    }

    void resolvesQuiltLayerAndDetectsQuilt()
    {
        QuiltSample sample;
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY2(buildLoaderPlan(LoaderSelection{LoaderKind::Quilt, QStringLiteral("0.24.0")},
                                 sample.version(), sample.net.catalogFetch(), {}, game.path(), {},
                                 &plan, &build, &error),
                 qPrintable(error));
        // 写入一个最小原版层与 Quilt 层，核对继承合并与加载器识别。
        writeFile(game.path() + "/versions/1.20.1/1.20.1.json",
                  R"({"id":"1.20.1","type":"release","mainClass":"net.minecraft.client.main.Main",)"
                  R"("javaVersion":{"majorVersion":17},"arguments":{"game":["--version"],"jvm":[]},)"
                  R"("downloads":{},"libraries":[],"assetIndex":{"id":"5"}})");
        writeFile(build.versionDirectory + "/" + build.fullId + ".json", build.layerBody);
        mcmeta::LayeredVersion layered;
        QVERIFY2(mcmeta::resolveVersion(build.versionDirectory, &layered, &error),
                 qPrintable(error));
        QVERIFY(layered.valid());
        QVERIFY(layered.layered);
        QCOMPARE(layered.baseId, QStringLiteral("1.20.1"));
        QCOMPARE(layered.loaderName, QStringLiteral("Quilt Loader"));
        QCOMPARE(layered.loaderVersion, QStringLiteral("0.24.0"));
        QCOMPARE(layered.data.value(QStringLiteral("id")).toString(),
                 QStringLiteral("quilt-loader-0.24.0-1.20.1"));
        QCOMPARE(layered.data.value(QStringLiteral("mainClass")).toString(),
                 QStringLiteral("org.quiltmc.loader.impl.launch.knot.KnotClient"));
        QCOMPARE(layered.data.value(QStringLiteral("libraries")).toArray().size(), 14);
        QVERIFY(!layered.data.value(QStringLiteral("inheritsFrom")).isString());
    }

    void bmclapiDoesNotProvideQuiltResources()
    {
        // 实测 BMCLAPI 的 quilt-meta 与 Quilt/Fabric Maven 路径均为 404；
        // 自动模式下 Quilt 资源只解析到官方发布方，锁定 BMCLAPI 时由下载引擎按缺项处理。
        QVERIFY(sourceProvidesCategory(DownloadSource::Official, QStringLiteral("Quilt Loader")));
        QVERIFY(!sourceProvidesCategory(DownloadSource::BmclApi, QStringLiteral("Quilt Loader")));
        QVERIFY(!sourceProvidesCategory(DownloadSource::BmclApi,
                                        QStringLiteral("Quilt 依赖库")));
        QVERIFY(!sourceProvidesCategory(DownloadSource::BmclApi, QStringLiteral("日志配置")));
        QVERIFY(sourceProvidesCategory(DownloadSource::BmclApi, QStringLiteral("依赖库")));

        const auto order =
            downloadSourceOrder(DownloadSource::BmclApi, QStringLiteral("Quilt Loader"));
        QCOMPARE(order.size(), 1);
        QCOMPARE(order.first(), DownloadSource::Official);
        const QUrl official(
            QStringLiteral("https://maven.quiltmc.org/repository/release/org/quiltmc/"
                           "quilt-loader/0.24.0/quilt-loader-0.24.0.jar"));
        const auto targets =
            downloadTargets(official, DownloadSource::BmclApi, QStringLiteral("Quilt Loader"));
        QCOMPARE(targets.size(), 1);
        QCOMPARE(targets.first().source, DownloadSource::Official);
        QCOMPARE(targets.first().url, official);
    }
    void installsQuiltAfterVanillaAndReusesEverything()
    {
        InstallSample sample;
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
        QVERIFY(result.loaderInstalled);
        QCOMPARE(result.loaderBuild.fullId, QStringLiteral("quilt-loader-0.24.0-1.20.1"));
        QCOMPARE(result.loaderBuild.build, QStringLiteral("0.24.0"));
        const auto profileDirectory =
            sample.gameRoot + "/versions/quilt-loader-0.24.0-1.20.1";
        QCOMPARE(result.versionDirectory, profileDirectory);
        const auto layerPath = profileDirectory + "/quilt-loader-0.24.0-1.20.1.json";
        QVERIFY(QFileInfo(layerPath).isFile());
        QVERIFY(QFileInfo(sample.gameRoot + "/versions/1.20.1/1.20.1.jar").isFile());
        QVERIFY(QFileInfo(sample.gameRoot
                          + "/libraries/org/quiltmc/quilt-loader/0.24.0/"
                            "quilt-loader-0.24.0.jar")
                    .isFile());
        QVERIFY(QFileInfo(sample.gameRoot
                          + "/libraries/org/quiltmc/hashed/1.20.1/hashed-1.20.1.jar")
                    .isFile());
        QVERIFY(QFileInfo(sample.gameRoot
                          + "/libraries/net/fabricmc/intermediary/1.20.1/"
                            "intermediary-1.20.1.jar")
                    .isFile());
        QCOMPARE(result.loaderFiles, 15);
        QCOMPARE(result.plan.files.size(), 5);
        QCOMPARE(result.files, result.plan.files.size() + result.loaderFiles);
        QCOMPARE(result.plan.category(QStringLiteral("Quilt Loader"))->count, 1);
        QCOMPARE(result.plan.category(QStringLiteral("Quilt 依赖库"))->count, 13);
        QCOMPARE(result.plan.category(QStringLiteral("加载器描述"))->count, 1);
        QVERIFY(result.notes.join(' ').contains(QStringLiteral("QSL")));
        QVERIFY(result.notes.join(' ').contains(QStringLiteral("meta.quiltmc.org")));
        QVERIFY(result.notes.join(' ').contains(QStringLiteral("Quilt Loader 0.24.0 已安装")));
        QVERIFY(result.downloaded > 0);
        // 实际来源汇总包含 Quilt 依赖库的官方 Maven 下载；层描述由启动器本地写入。
        QCOMPARE(result.downloadedOfficial, result.downloaded - 1);
        QCOMPARE(result.downloadedBmclapi, 0);
        QVERIFY(result.sourceSummary.contains(QStringLiteral("官方源")));
        QVERIFY(result.notes.join(' ').contains(QStringLiteral("由启动器写入")));
        // 原版版本描述没有被加载器层覆盖，层描述保留继承与 Quilt 主类。
        QFile layer(layerPath);
        QVERIFY(layer.open(QIODevice::ReadOnly));
        const auto layerObject = QJsonDocument::fromJson(layer.readAll()).object();
        QCOMPARE(layerObject.value(QStringLiteral("id")).toString(),
                 QStringLiteral("quilt-loader-0.24.0-1.20.1"));
        QCOMPARE(layerObject.value(QStringLiteral("inheritsFrom")).toString(),
                 QStringLiteral("1.20.1"));
        QCOMPARE(layerObject.value(QStringLiteral("mainClass")).toString(),
                 QStringLiteral("org.quiltmc.loader.impl.launch.knot.KnotClient"));

        const auto second = run(sample.request());
        QVERIFY2(second.ok, qPrintable(second.error));
        QCOMPARE(second.downloaded, 0);
        QCOMPARE(second.reused, second.files);
        QCOMPARE(second.versionDirectory, profileDirectory);
        QVERIFY(second.loaderInstalled);
        QCOMPARE(second.loaderBuild.build, QStringLiteral("0.24.0"));
    }

    void failedQuiltDownloadKeepsVanillaAndIsNotReportedInstalled()
    {
        InstallSample sample;
        sample.net.failed << mavenUrlFor(QStringLiteral("org.quiltmc:quilt-loader:0.24.0"),
                                         kQuiltMaven);
        const auto result = run(sample.request());
        QVERIFY(!result.ok);
        QVERIFY(!result.loaderInstalled);
        QVERIFY2(result.error.contains(QStringLiteral("原版游戏文件已安装")),
                 qPrintable(result.error));
        QVERIFY(result.error.contains(QStringLiteral("Quilt Loader")));
        QVERIFY(result.error.contains(QStringLiteral("未就绪")));
        QVERIFY(result.failures.size() >= 1);
        QCOMPARE(result.versionDirectory, sample.gameRoot + "/versions/1.20.1");
        QVERIFY(QFileInfo(sample.gameRoot + "/versions/1.20.1/1.20.1.jar").isFile());
        QVERIFY(!QFileInfo::exists(sample.gameRoot
                                   + "/versions/quilt-loader-0.24.0-1.20.1/"
                                     "quilt-loader-0.24.0-1.20.1.json"));

        // 恢复后重试：原版文件继续复用，缺失的 Quilt 依赖补齐后仍用玩家选定的 0.24.0。
        sample.net.failed.clear();
        const auto retry = run(sample.request());
        QVERIFY2(retry.ok, qPrintable(retry.error));
        QVERIFY(retry.loaderInstalled);
        QCOMPARE(retry.loaderBuild.build, QStringLiteral("0.24.0"));
        QCOMPARE(retry.versionDirectory,
                 sample.gameRoot + "/versions/quilt-loader-0.24.0-1.20.1");
        QVERIFY(retry.downloaded < retry.files);
    }

    void bmclapiPreferredQuiltFilesUseOfficialPublisher()
    {
        QuiltSample sample;
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY2(buildLoaderPlan(LoaderSelection{LoaderKind::Quilt, QStringLiteral("0.24.0")},
                                 sample.version(), sample.net.catalogFetch(), {}, game.path(), {},
                                 &plan, &build, &error),
                 qPrintable(error));
        sample.net.requested.clear();
        // 首选 BMCLAPI 时 Quilt 资源仍只从发布方官方 Maven 取得：不向 BMCLAPI 发请求。
        const auto downloads =
            downloadFiles(build.files, game.path(), sample.net.downloadFetch(),
                          DownloadSource::BmclApi);
        QVERIFY2(downloads.ok(), qPrintable(downloads.error + '\n'
                                            + downloads.failures.join('\n')));
        QCOMPARE(downloads.failures.size(), 0);
        QCOMPARE(downloads.downloadedBmclapi, 0);
        QCOMPARE(downloads.downloadedOfficial, build.files.size());
        QVERIFY(downloads.sourceSummary().contains(QStringLiteral("官方源")));
        for (const auto &url : sample.net.requested) {
            QVERIFY2(!url.contains(QStringLiteral("bmclapi")), qPrintable(url));
            QVERIFY2(url.startsWith(QStringLiteral("https://maven.quiltmc.org/"))
                         || url.startsWith(QStringLiteral("https://maven.fabricmc.net/")),
                     qPrintable(url));
        }
    }

    void readinessReportsQuiltEvidenceAndMissingLibrary()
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
        QCOMPARE(report.loaderName, QStringLiteral("Quilt Loader"));
        QCOMPARE(report.loaderVersion, QStringLiteral("0.24.0"));
        QCOMPARE(report.loaderProfile, QStringLiteral("quilt-loader-0.24.0-1.20.1"));
        QCOMPARE(report.baseVersionDirectory, sample.gameRoot + "/versions/1.20.1");
        QVERIFY(report.notes.join(' ').contains(QStringLiteral("安装包含 Quilt Loader 0.24.0")));

        QFile::remove(sample.gameRoot
                      + "/libraries/org/quiltmc/quilt-loader/0.24.0/quilt-loader-0.24.0.jar");
        auto broken = checkLocalGame(result.versionDirectory, java);
        broken.waitForFinished();
        const auto brokenReport = broken.result();
        QVERIFY(!brokenReport.ready());
        QVERIFY2(brokenReport.issues.join(' ').contains(QStringLiteral("quilt-loader")),
                 qPrintable(brokenReport.issues.join('\n')));
    }

    void launchUsesQuiltMainClassAndLibraries()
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
                     "org.quiltmc.loader.impl.launch.knot.KnotClient")),
                 qPrintable(command));
        QVERIFY2(command.contains(QStringLiteral("quilt-loader-0.24.0.jar")),
                 qPrintable(command));
        QVERIFY2(command.contains(QStringLiteral("hashed-1.20.1.jar")), qPrintable(command));
        QVERIFY2(command.contains(QStringLiteral("intermediary-1.20.1.jar")),
                 qPrintable(command));
        QVERIFY(command.contains(QStringLiteral("1.20.1.jar")));
        // 假 Java 收到的 --version 是 Quilt 加载器层标识，而不是只启动原版。
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(capture + "/args.txt").isFile(), 3000);
        QFile args(capture + "/args.txt");
        QVERIFY(args.open(QIODevice::ReadOnly));
        const auto received = QString::fromUtf8(args.readAll());
        QVERIFY2(received.contains(QStringLiteral("quilt-loader-0.24.0-1.20.1")),
                 qPrintable(received));
        launcher.stop();
    }

    void launchRefusesMissingQuiltLibrary()
    {
        InstallSample sample;
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error));
        QFile::remove(sample.gameRoot
                      + "/libraries/org/quiltmc/quilt-loader/0.24.0/quilt-loader-0.24.0.jar");
        const auto java = makeJava(sample.temp);
        GameLauncher launcher;
        QSignalSpy phases(&launcher, &GameLauncher::phaseChanged);
        launcher.start({result.versionDirectory, java, QStringLiteral("Tester"),
                        sample.temp.filePath("instance")});
        QVERIFY(!launcher.running());
        QVERIFY(!phases.isEmpty());
        const auto detail = phases.last().at(1).toString();
        QVERIFY2(detail.contains(QStringLiteral("启动所需文件缺失")), qPrintable(detail));
        QVERIFY2(detail.contains(QStringLiteral("quilt-loader")), qPrintable(detail));
    }

    void previewSeparatesQuiltLoaderFromPrerequisites()
    {
        InstallSample sample;
        auto future = previewVersion(sample.vanilla.version, sample.net.catalogFetch(),
                                     CatalogCache{sample.temp.filePath("preview-cache")},
                                     sample.gameRoot, QStringLiteral("quilt"),
                                     QStringLiteral("0.24.0"), sample.gameRoot, {}, false);
        future.waitForFinished();
        const auto preview = future.result();
        QVERIFY2(preview.loaded, qPrintable(preview.error));
        QVERIFY(preview.loaderError.isEmpty());
        QCOMPARE(preview.loaderFamily, QStringLiteral("Quilt Loader"));
        QCOMPARE(preview.loaderBuild, QStringLiteral("0.24.0"));
        QCOMPARE(preview.loaderFullId, QStringLiteral("quilt-loader-0.24.0-1.20.1"));
        QCOMPARE(preview.loaderVersionDirectory,
                 sample.gameRoot + "/versions/quilt-loader-0.24.0-1.20.1");
        QVERIFY(preview.category(QStringLiteral("Quilt Loader")));
        QCOMPARE(preview.category(QStringLiteral("Quilt Loader"))->count, 1);
        QVERIFY(preview.category(QStringLiteral("Quilt 依赖库")));
        QCOMPARE(preview.category(QStringLiteral("Quilt 依赖库"))->count, 13);
        QVERIFY(preview.notes.join(' ').contains(QStringLiteral("QSL")));
        QCOMPARE(preview.javaMajor, 17);
        QVERIFY(preview.downloadBytes > 0);
    }

    void previewExplainsUnavailableQuiltAndBlocksInstall()
    {
        InstallSample sample;
        sample.net.bodies.remove(buildUrl(QStringLiteral("0.24.0")));
        auto future = previewVersion(sample.vanilla.version, sample.net.catalogFetch(), {},
                                     sample.gameRoot, QStringLiteral("quilt"),
                                     QStringLiteral("0.24.0"), sample.gameRoot, {}, false);
        future.waitForFinished();
        const auto preview = future.result();
        QVERIFY(preview.loaded);
        QVERIFY(!preview.loaderError.isEmpty());
        QVERIFY2(preview.loaderError.contains(QStringLiteral("Quilt Loader")),
                 qPrintable(preview.loaderError));
        QVERIFY(preview.notes.join(' ').contains(QStringLiteral("Quilt Loader")));
    }

    void quiltInstanceIsIndependentFromVanillaInstance()
    {
        InstallSample sample;
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error));
        QTemporaryDir data;
        InstanceStore store(data.filePath("instances.json"));
        const auto java = makeJava(sample.temp);
        const auto vanilla =
            store.create({sample.gameRoot + "/versions/1.20.1", QString(), java});
        QVERIFY2(vanilla.isValid(), qPrintable(vanilla.id));
        QCOMPARE(vanilla.gameVersion, QStringLiteral("1.20.1"));
        const auto quilt = store.create({result.versionDirectory, QStringLiteral("Quilt"), java});
        QVERIFY2(quilt.isValid(), qPrintable(quilt.id));
        QCOMPARE(quilt.gameVersion, QStringLiteral("1.20.1"));
        QVERIFY(quilt.id != vanilla.id);
        QVERIFY(quilt.directory != vanilla.directory);
        QVERIFY(quilt.versionDirectory != vanilla.versionDirectory);
        for (const auto &instance : {vanilla, quilt}) {
            QVERIFY(QFileInfo(instance.savesDirectory()).isDir());
            QVERIFY(QFileInfo(instance.modsDirectory()).isDir());
            QVERIFY(QFileInfo(instance.configDirectory()).isDir());
        }
        QVERIFY(store.remove(quilt.id));
        QVERIFY(store.instance(vanilla.id).isValid());
        QVERIFY(QFileInfo(vanilla.savesDirectory()).isDir());
    }
};

QTEST_MAIN(TestQuilt)
#include "tst_quilt.moc"
