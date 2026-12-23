#include "catalog.h"
#include "download.h"
#include "install.h"
#include "instances.h"
#include "launch.h"
#include "legacy.h"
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
    static const QString anchor = QFINDTESTDATA("fixtures/legacyfabric/loader-list-1.12.2.json");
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

QByteArray storedZip(const QByteArray &name, const QByteArray &content)
{
    QByteArray local, central;
    auto put32 = [](QByteArray &out, quint32 value) {
        for (int i = 0; i < 4; ++i) out.append(char((value >> (8 * i)) & 0xff));
    };
    auto put16 = [](QByteArray &out, quint16 value) {
        for (int i = 0; i < 2; ++i) out.append(char((value >> (8 * i)) & 0xff));
    };
    put32(local, 0x04034b50); put16(local, 20); put16(local, 0); put16(local, 0);
    put16(local, 0); put16(local, 0);
    put32(local, 0); put32(local, content.size()); put32(local, content.size());
    put16(local, name.size()); put16(local, 0); local += name; local += content;
    put32(central, 0x02014b50); put16(central, 20); put16(central, 20); put16(central, 0);
    put16(central, 0); put16(central, 0); put16(central, 0);
    put32(central, 0); put32(central, content.size()); put32(central, content.size());
    put16(central, name.size()); put16(central, 0); put16(central, 0);
    put16(central, 0); put16(central, 0); put32(central, 0); put32(central, 0);
    central += name;
    QByteArray out = local + central;
    put32(out, 0x06054b50); put16(out, 0); put16(out, 0); put16(out, 1); put16(out, 1);
    put32(out, central.size()); put32(out, local.size()); put16(out, 0);
    return out;
}

const QString kListUrl =
    QStringLiteral("https://meta.legacyfabric.net/v2/versions/loader/1.12.2");
const QString kMeta = QStringLiteral("https://meta.legacyfabric.net/v2/versions/loader/");
const QString kFabricMaven = QStringLiteral("https://maven.fabricmc.net/");
const QString kLegacyMaven = QStringLiteral("https://maven.legacyfabric.net/");

QString buildUrl(const QString &build)
{
    return kMeta + QStringLiteral("1.12.2/") + build;
}

QString profileUrl(const QString &build)
{
    return buildUrl(build) + QStringLiteral("/profile/json");
}

QString mavenUrlFor(const QString &name, const QString &baseUrl, const QString &classifier = {})
{
    const auto parts = name.split(':');
    if (parts.size() < 3) return {};
    auto path = parts.at(0);
    path.replace('.', '/');
    path += '/' + parts.at(1) + '/' + parts.at(2) + '/' + parts.at(1) + '-' + parts.at(2);
    if (parts.size() > 3) path += '-' + parts.at(3);
    if (!classifier.isEmpty()) path += '-' + classifier;
    auto base = baseUrl;
    if (!base.endsWith('/')) base += '/';
    return base + path + QStringLiteral(".jar");
}

QString classifierOf(const QJsonObject &library)
{
    return legacy::nativeClassifier(library, mcmeta::platformName(), mcmeta::nativeArchitecture());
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
        return [this](const QUrl &url, const DownloadResume &resume, DownloadResponse *response,
                      QString *error) {
            QMutexLocker lock(mutex.data());
            ++downloadRequests;
            requested << url.toString();
            if (!bodies.contains(url.toString()) || failed.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            const auto content = bodies.value(url.toString());
            if (resume.offset > 0) {
                if (resume.offset >= content.size()) {
                    *error = QStringLiteral("HTTP 416");
                    return false;
                }
                response->body = content.mid(resume.offset);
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

QJsonObject sidecarMap(const QString &name)
{
    return QJsonDocument::fromJson(fixture(name)).object();
}

QJsonObject findLibrary(const QJsonObject &profile, const QString &name)
{
    for (const auto &entry : profile.value(QStringLiteral("libraries")).toArray()) {
        const auto library = entry.toObject();
        if (library.value(QStringLiteral("name")).toString() == name) return library;
    }
    return {};
}

// 真实的 Legacy Fabric Meta 响应（1.12.2 的 76 个发行版、0.20.1 构建信息、profile，
// 以及官方 Maven 的 5 个 .sha1）。realNet() 原样返回录制内容用于核对来源与校验值；
// 安装类测试把依赖替换成小文件并同步改写 profile 内联哈希与 .sha1 响应。
struct LegacyFabricSample {
    QByteArray listBody = fixture("loader-list-1.12.2.json");
    QJsonObject build020 =
        QJsonDocument::fromJson(fixture("build-1.12.2-0.20.1.json")).object();
    QJsonObject profile020 =
        QJsonDocument::fromJson(fixture("profile-1.12.2-0.20.1.json")).object();
    QJsonObject sidecars = sidecarMap("sha1-1.12.2-0.20.1.json");
    QHash<QString, QByteArray> contents;
    FakeNet net;

    explicit LegacyFabricSample(bool fakeContent = true)
    {
        QJsonObject profile = profile020;
        QJsonArray libraries;
        for (const auto &entry : profile020.value(QStringLiteral("libraries")).toArray()) {
            auto library = entry.toObject();
            const auto name = library.value(QStringLiteral("name")).toString();
            const auto classifier = classifierOf(library);
            const auto base = library.value(QStringLiteral("url")).toString();
            const auto url = mavenUrlFor(name, base, classifier);
            if (!fakeContent) {
                if (!library.contains(QStringLiteral("sha1"))) {
                    QString sidecar;
                    if (sidecars.value(name).isObject())
                        sidecar = sidecars.value(name).toObject().value(classifier).toString();
                    else
                        sidecar = sidecars.value(name).toString();
                    net.bodies.insert(url + QStringLiteral(".sha1"), sidecar.toUtf8());
                }
                libraries.append(library);
                continue;
            }
            QByteArray content;
            if (library.contains(QStringLiteral("natives")))
                content = storedZip(QByteArrayLiteral("liblwjgl.so"),
                                    QByteArrayLiteral("legacyfabric-native"));
            else
                content = QByteArrayLiteral("legacyfabric-library:") + name.toUtf8();
            contents.insert(name, content);
            if (library.contains(QStringLiteral("sha1"))) {
                library.insert(QStringLiteral("sha1"), QString::fromLatin1(digest(content)));
                library.insert(QStringLiteral("size"), content.size());
            }
            libraries.append(library);
            net.bodies.insert(url, content);
            net.bodies.insert(url + QStringLiteral(".sha1"), digest(content));
        }
        profile.insert(QStringLiteral("libraries"), libraries);
        profile020 = profile;
        net.bodies.insert(kListUrl, listBody);
        net.bodies.insert(buildUrl(QStringLiteral("0.20.1")),
                          QJsonDocument(build020).toJson(QJsonDocument::Compact));
        net.bodies.insert(profileUrl(QStringLiteral("0.20.1")),
                          QJsonDocument(profile020).toJson(QJsonDocument::Compact));
    }

    CatalogVersion version() const
    {
        CatalogVersion version;
        version.id = QStringLiteral("1.12.2");
        version.type = QStringLiteral("release");
        version.url =
            QUrl(QStringLiteral("https://piston-meta.mojang.com/v1/packages/v/1.12.2.json"));
        return version;
    }
};

const QString kVanillaVersionUrl =
    QStringLiteral("https://piston-meta.mojang.com/v1/packages/v/1.12.2.json");
const QString kAssetIndexUrl =
    QStringLiteral("https://piston-meta.mojang.com/v1/packages/i/1.12.json");
const QString kClientUrl =
    QStringLiteral("https://piston-data.mojang.com/v1/objects/c/client.jar");
const QString kAssetUrl = QStringLiteral("https://resources.download.minecraft.net/%1/%2");

// 1.12.2 旧格式最小安装来源：minecraftArguments、Java 8、资源索引与客户端；
// 原版依赖里带同族的 LWJGL 2 旧条目，用来核对加载器层对同族依赖的替换。
struct VanillaSample {
    QByteArray client = "vanilla client";
    QByteArray legacyLwjgl = "vanilla lwjgl 2.9.4-nightly";
    QByteArray legacyLwjglUtil = "vanilla lwjgl_util 2.9.4-nightly";
    QByteArray library = "vanilla library";
    QByteArray asset = "vanilla asset";
    QByteArray indexBody;
    QByteArray versionBody;
    FakeNet net;
    CatalogVersion version;

    static QString libraryUrl(const QString &path)
    {
        return QStringLiteral("https://libraries.minecraft.net/") + path;
    }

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

        auto artifact = [&](const QString &name, const QString &path, const QByteArray &content) {
            QJsonObject artifact;
            artifact.insert(QStringLiteral("path"), path);
            artifact.insert(QStringLiteral("url"), libraryUrl(path));
            artifact.insert(QStringLiteral("sha1"), QString::fromLatin1(digest(content)));
            artifact.insert(QStringLiteral("size"), content.size());
            net.bodies.insert(libraryUrl(path), content);
            return QJsonObject{{QStringLiteral("name"), name},
                               {QStringLiteral("downloads"),
                                QJsonObject{{QStringLiteral("artifact"), artifact}}}};
        };

        QJsonArray libraries;
        libraries.append(artifact(QStringLiteral("a:b:1"),
                                  QStringLiteral("a/b/1/b-1.jar"), library));
        libraries.append(artifact(QStringLiteral("org.lwjgl.lwjgl:lwjgl:2.9.4-nightly-20150209"),
                                  QStringLiteral("org/lwjgl/lwjgl/lwjgl/"
                                                 "2.9.4-nightly-20150209/"
                                                 "lwjgl-2.9.4-nightly-20150209.jar"),
                                  legacyLwjgl));
        libraries.append(artifact(
            QStringLiteral("org.lwjgl.lwjgl:lwjgl_util:2.9.4-nightly-20150209"),
            QStringLiteral("org/lwjgl/lwjgl/lwjgl_util/2.9.4-nightly-20150209/"
                           "lwjgl_util-2.9.4-nightly-20150209.jar"),
            legacyLwjglUtil));

        QJsonObject clientDownload;
        clientDownload.insert(QStringLiteral("url"), kClientUrl);
        clientDownload.insert(QStringLiteral("sha1"), QString::fromLatin1(digest(client)));
        clientDownload.insert(QStringLiteral("size"), client.size());
        QJsonObject downloads;
        downloads.insert(QStringLiteral("client"), clientDownload);

        QJsonObject javaVersion;
        javaVersion.insert(QStringLiteral("majorVersion"), 8);
        javaVersion.insert(QStringLiteral("component"), QStringLiteral("jre-legacy"));

        QJsonObject assetIndex;
        assetIndex.insert(QStringLiteral("id"), QStringLiteral("1.12"));
        assetIndex.insert(QStringLiteral("url"), kAssetIndexUrl);
        assetIndex.insert(QStringLiteral("sha1"), indexSha);
        assetIndex.insert(QStringLiteral("size"), indexBody.size());

        QJsonObject versionObject;
        versionObject.insert(QStringLiteral("id"), QStringLiteral("1.12.2"));
        versionObject.insert(QStringLiteral("type"), QStringLiteral("release"));
        versionObject.insert(QStringLiteral("mainClass"),
                             QStringLiteral("net.minecraft.client.main.Main"));
        versionObject.insert(QStringLiteral("javaVersion"), javaVersion);
        versionObject.insert(QStringLiteral("assets"), QStringLiteral("1.12"));
        versionObject.insert(
            QStringLiteral("minecraftArguments"),
            QStringLiteral("--username ${auth_player_name} --version ${version_name} --gameDir "
                           "${game_directory} --assetsDir ${assets_root} --assetIndex "
                           "${assets_index_name} --uuid ${auth_uuid} --accessToken "
                           "${auth_access_token} --userType ${user_type} --versionType "
                           "${version_type}"));
        versionObject.insert(QStringLiteral("downloads"), downloads);
        versionObject.insert(QStringLiteral("libraries"), libraries);
        versionObject.insert(QStringLiteral("assetIndex"), assetIndex);
        versionBody = QJsonDocument(versionObject).toJson();
        const auto assetUrl = kAssetUrl.arg(assetSha.left(2), assetSha);
        net.bodies.insert(kVanillaVersionUrl, versionBody);
        net.bodies.insert(kAssetIndexUrl, indexBody);
        net.bodies.insert(kClientUrl, client);
        net.bodies.insert(assetUrl, asset);

        version.id = QStringLiteral("1.12.2");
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

// 假 Java 8：记录收到的游戏参数，输出运行信号后保持存活。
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
    writeFile(root + "/release", "JAVA_VERSION=\"1.8.0_202\"\nOS_ARCH=\""
                                     + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
    return root + "/bin/java";
}

struct InstallSample {
    QTemporaryDir temp;
    VanillaSample vanilla;
    LegacyFabricSample legacy;
    FakeNet net;
    QString gameRoot = temp.filePath("managed");

    InstallSample()
    {
        net.bodies = vanilla.net.bodies;
        for (auto it = legacy.net.bodies.constBegin(); it != legacy.net.bodies.constEnd(); ++it)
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
        request.loader = LoaderSelection{LoaderKind::LegacyFabric, QStringLiteral("0.20.1")};
        return request;
    }
};

QString legacyLwjglJar(const QString &gameRoot)
{
    return gameRoot
        + "/libraries/org/lwjgl/lwjgl/lwjgl/2.9.4+legacyfabric.18/"
          "lwjgl-2.9.4+legacyfabric.18.jar";
}

QString legacyLwjglPlatformJar(const QString &gameRoot)
{
    const auto classifier = classifierOf(findLibrary(
        QJsonDocument::fromJson(fixture("profile-1.12.2-0.20.1.json")).object(),
        QStringLiteral("org.lwjgl.lwjgl:lwjgl-platform:2.9.4+legacyfabric.18")));
    return gameRoot
        + "/libraries/org/lwjgl/lwjgl/lwjgl-platform/2.9.4+legacyfabric.18/"
          "lwjgl-platform-2.9.4+legacyfabric.18-" + classifier + ".jar";
}

} // namespace

class TestLegacyFabric : public QObject {
    Q_OBJECT

private slots:
    void loadsLegacyFabricCatalogFromOfficialShape()
    {
        FakeNet net;
        net.bodies.insert(kListUrl, fixture("loader-list-1.12.2.json"));
        QTemporaryDir cache;
        const auto catalog = loadLoaderCatalog(LoaderKind::LegacyFabric,
                                               QStringLiteral("1.12.2"), net.catalogFetch(),
                                               CatalogCache{cache.path()});
        QVERIFY2(catalog.loaded, qPrintable(catalog.error));
        QVERIFY(catalog.error.isEmpty());
        QCOMPARE(catalog.familyName, QStringLiteral("Legacy Fabric"));
        QVERIFY(catalog.kind == LoaderKind::LegacyFabric);
        // 2026-12-22 实测官方 /v2/versions/loader/1.12.2 返回 76 个条目。
        QCOMPARE(catalog.entries.size(), 76);
        const auto *recommended = catalog.latestStable();
        QVERIFY(recommended);
        QCOMPARE(recommended->build, QStringLiteral("0.20.1"));
        QVERIFY(recommended->stable);
        QVERIFY(recommended->recommended);
        QCOMPARE(recommended->requiredJavaMajor, 8);
        // 上游顺序是最新在前；除 0.20.1 外的构建都标为非稳定。
        QCOMPARE(catalog.entries.first().build, QStringLiteral("0.20.1"));
        QCOMPARE(catalog.entries.at(1).build, QStringLiteral("0.20.0"));
        QVERIFY(!catalog.entries.at(1).stable);
        const auto *old = catalog.entry(QStringLiteral("0.13.0"));
        QVERIFY(old);
        QVERIFY(!old->stable);
        QCOMPARE(old->requiredJavaMajor, 0);
        QVERIFY(QFileInfo(cache.path() + "/legacyfabric").isDir());
        QVERIFY(net.requested.join(' ').contains(kListUrl));
    }

    void catalogExplainsUnsupportedGameVersion()
    {
        // Legacy Fabric Meta 未收录的版本返回 HTTP 400 + 空数组 []（2026-12-22 实测）：
        // 保留玩家选择并说明原因。旧接口/代理可能表现为 404，同样处理。
        QTemporaryDir cache;
        auto missing = loadLoaderCatalog(LoaderKind::LegacyFabric, QStringLiteral("1.20.1"),
                                         [&](const QUrl &, QByteArray *, QString *error) {
                                             *error = QStringLiteral("HTTP 400：Bad Request");
                                             return false;
                                         },
                                         CatalogCache{cache.path()});
        QVERIFY(!missing.loaded);
        QVERIFY(missing.entries.isEmpty());
        QVERIFY2(missing.error.contains(QStringLiteral("没有适用于 Minecraft 1.20.1")),
                 qPrintable(missing.error));
        QVERIFY(missing.error.contains(QStringLiteral("Legacy Fabric Meta")));
        const auto missing404 = loadLoaderCatalog(
            LoaderKind::LegacyFabric, QStringLiteral("1.20.1"),
            [](const QUrl &, QByteArray *, QString *error) {
                *error = QStringLiteral("HTTP 404");
                return false;
            },
            CatalogCache{cache.path()});
        QVERIFY(!missing404.loaded);
        QVERIFY2(missing404.error.contains(QStringLiteral("没有适用于 Minecraft 1.20.1")),
                 qPrintable(missing404.error));

        // 上游空列表同样说明原因，而不是显示空列表；也不会去请求现代 Fabric Meta。
        FakeNet empty;
        empty.bodies.insert(kListUrl, fixture("loaders-unsupported.json"));
        const auto none = loadLoaderCatalog(LoaderKind::LegacyFabric,
                                            QStringLiteral("1.12.2"), empty.catalogFetch(), {});
        QVERIFY(none.loaded);
        QVERIFY(none.entries.isEmpty());
        QVERIFY(!none.latestStable());
        QVERIFY2(none.error.contains(QStringLiteral("没有适用于")), qPrintable(none.error));
        for (const auto &url : empty.requested)
            QVERIFY2(url.startsWith(QStringLiteral("https://meta.legacyfabric.net/")),
                     qPrintable(url));
    }

    void catalogReportsFetchFailureWithMeaningfulReason()
    {
        QTemporaryDir cache;
        const auto catalog =
            loadLoaderCatalog(LoaderKind::LegacyFabric, QStringLiteral("1.12.2"),
                              [](const QUrl &, QByteArray *, QString *error) {
                                  *error = QStringLiteral("连接超时");
                                  return false;
                              },
                              CatalogCache{cache.path()});
        QVERIFY(!catalog.loaded);
        QVERIFY2(catalog.error.contains(QStringLiteral("无法获取 Legacy Fabric 发行版")),
                 qPrintable(catalog.error));
        QVERIFY(catalog.error.contains(QStringLiteral("连接超时")));
    }

    void catalogFallsBackToCacheWhenFetchFails()
    {
        QTemporaryDir cache;
        FakeNet first;
        first.bodies.insert(kListUrl, fixture("loader-list-1.12.2.json"));
        const auto online = loadLoaderCatalog(LoaderKind::LegacyFabric,
                                              QStringLiteral("1.12.2"), first.catalogFetch(),
                                              CatalogCache{cache.path()});
        QVERIFY2(online.loaded, qPrintable(online.error));
        QVERIFY(!online.fromCache);

        FakeNet offline;
        const auto cached = loadLoaderCatalog(LoaderKind::LegacyFabric,
                                              QStringLiteral("1.12.2"), offline.catalogFetch(),
                                              CatalogCache{cache.path()});
        QVERIFY2(cached.loaded, qPrintable(cached.error));
        QVERIFY(cached.fromCache);
        QCOMPARE(cached.entries.size(), online.entries.size());
        QCOMPARE(cached.latestStable()->build, QStringLiteral("0.20.1"));
        QVERIFY(cached.notes.join(' ').contains(QStringLiteral("缓存")));
    }

    void buildsLegacyFabricPlanFromRealOfficialProfile()
    {
        LegacyFabricSample sample(false);
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        const auto ok = buildLoaderPlan(
            LoaderSelection{LoaderKind::LegacyFabric, QStringLiteral("0.20.1")},
            sample.version(), sample.net.catalogFetch(), {}, game.path(), {}, &plan, &build,
            &error);
        QVERIFY2(ok, qPrintable(error));
        QVERIFY(build.valid());
        QCOMPARE(build.kind, LoaderKind::LegacyFabric);
        QCOMPARE(build.fullId, QStringLiteral("fabric-loader-0.20.1-1.12.2"));
        QCOMPARE(build.gameVersion, QStringLiteral("1.12.2"));
        QCOMPARE(build.build, QStringLiteral("0.20.1"));
        QCOMPARE(build.requiredJavaMajor, 8);
        QCOMPARE(build.layer.value(QStringLiteral("mainClass")).toString(),
                 QStringLiteral("net.fabricmc.loader.impl.launch.knot.KnotClient"));
        QCOMPARE(build.layer.value(QStringLiteral("inheritsFrom")).toString(),
                 QStringLiteral("1.12.2"));
        QCOMPARE(build.versionDirectory,
                 game.path() + "/versions/fabric-loader-0.20.1-1.12.2");
        QCOMPARE(build.files.size(), 11);
        QVERIFY(!build.layerBody.isEmpty());
        QCOMPARE(build.layerBody, QJsonDocument(build.layer).toJson(QJsonDocument::Indented));
        // 层描述保持官方 profile 原样：加载器、Legacy 映射与 LWJGL 2 兼容条目都在。
        QVERIFY(build.layerBody.contains("net.legacyfabric:intermediary:1.12.2"));
        QVERIFY(build.layerBody.contains("net.fabricmc:fabric-loader:0.20.1"));
        QVERIFY(!build.layerBody.contains("net.fabricmc:intermediary"));

        const auto *loaderCategory = plan.category(QStringLiteral("Legacy Fabric Loader"));
        QVERIFY(loaderCategory);
        QCOMPARE(loaderCategory->count, 1);
        const auto *dependencyCategory = plan.category(QStringLiteral("Legacy Fabric 依赖库"));
        QVERIFY(dependencyCategory);
        QCOMPARE(dependencyCategory->count, 10);
        const auto *layerCategory = plan.category(QStringLiteral("加载器描述"));
        QVERIFY(layerCategory);
        QCOMPARE(layerCategory->count, 1);
        // 只有 fabric-loader、intermediary 与 3 个 LWJGL 2 条目没有内联大小。
        QCOMPARE(plan.unknownSizes, 5);
        QVERIFY(plan.notes.join(' ').contains(QStringLiteral("未声明大小")));
        QVERIFY(build.notes.join(' ').contains(QStringLiteral("Legacy Fabric API")));
        QVERIFY(build.notes.join(' ').contains(QStringLiteral("maven.legacyfabric.net")));
        QVERIFY(build.notes.join(' ').contains(QStringLiteral("net.legacyfabric:intermediary")));
        QVERIFY(build.notes.join(' ').contains(QStringLiteral("不会回落")) || build.notes.join(' ').contains(QStringLiteral("没有回落")) || build.notes.join(' ').contains(QStringLiteral("meta.fabricmc.net")));
        QVERIFY(plan.notes.join(' ').contains(QStringLiteral("meta.legacyfabric.net")));

        const auto itemFor = [&](const QString &maven) {
            for (const auto &item : build.files) {
                if (item.label == maven) return item;
            }
            return DownloadItem{};
        };
        const auto loaderItem = itemFor(QStringLiteral("net.fabricmc:fabric-loader:0.20.1"));
        QCOMPARE(loaderItem.sha1, QStringLiteral("7c7f9831e9f27b303d5d08decb5f4258a9f03296"));
        QCOMPARE(loaderItem.size, -1);
        QCOMPARE(loaderItem.category, QStringLiteral("Legacy Fabric Loader"));
        QCOMPARE(loaderItem.url.toString(),
                 QStringLiteral("https://maven.fabricmc.net/net/fabricmc/fabric-loader/0.20.1/"
                                "fabric-loader-0.20.1.jar"));
        const auto intermediaryItem =
            itemFor(QStringLiteral("net.legacyfabric:intermediary:1.12.2"));
        QCOMPARE(intermediaryItem.sha1,
                 QStringLiteral("373243ac526581daf41efa646466e7b24bc8d260"));
        QCOMPARE(intermediaryItem.size, -1);
        QCOMPARE(intermediaryItem.category, QStringLiteral("Legacy Fabric 依赖库"));
        QCOMPARE(intermediaryItem.url.toString(),
                 QStringLiteral("https://maven.legacyfabric.net/net/legacyfabric/intermediary/"
                                "1.12.2/intermediary-1.12.2.jar"));
        const auto lwjglItem = itemFor(QStringLiteral("org.lwjgl.lwjgl:lwjgl:2.9.4+legacyfabric.18"));
        QCOMPARE(lwjglItem.sha1, QStringLiteral("79f6fff1b28e0299326dc310b994a5e93779b38e"));
        QCOMPARE(lwjglItem.url.toString(),
                 QStringLiteral("https://maven.legacyfabric.net/org/lwjgl/lwjgl/lwjgl/"
                                "2.9.4+legacyfabric.18/lwjgl-2.9.4+legacyfabric.18.jar"));
        const auto platformClassifier = classifierOf(findLibrary(
            sample.profile020, QStringLiteral("org.lwjgl.lwjgl:lwjgl-platform:2.9.4+legacyfabric.18")));
        const auto platformItem = itemFor(
            QStringLiteral("org.lwjgl.lwjgl:lwjgl-platform:2.9.4+legacyfabric.18:")
            + platformClassifier);
        QVERIFY(!platformItem.label.isEmpty());
        QCOMPARE(platformItem.category, QStringLiteral("Legacy Fabric 依赖库"));
        QCOMPARE(platformItem.url.toString(),
                 QStringLiteral("https://maven.legacyfabric.net/org/lwjgl/lwjgl/lwjgl-platform/"
                                "2.9.4+legacyfabric.18/lwjgl-platform-2.9.4+legacyfabric.18-")
                     + platformClassifier + QStringLiteral(".jar"));
        QCOMPARE(platformItem.sha1,
                 sample.sidecars.value(QStringLiteral(
                     "org.lwjgl.lwjgl:lwjgl-platform:2.9.4+legacyfabric.18")).toObject()
                     .value(platformClassifier).toString());
        // profile 中缺少 inline sha1 的库都向对应官方 Maven 取 .sha1；没有请求 BMCLAPI 或 Fabric Meta。
        QVERIFY(sample.net.requested.join(' ').contains(
            QStringLiteral("https://maven.legacyfabric.net/net/legacyfabric/intermediary/1.12.2/"
                           "intermediary-1.12.2.jar.sha1")));
        for (const auto &url : sample.net.requested) {
            QVERIFY2(!url.contains(QStringLiteral("bmclapi")), qPrintable(url));
            QVERIFY2(!url.contains(QStringLiteral("meta.fabricmc.net")), qPrintable(url));
        }
    }

    void planMarksReusableLegacyFabricLibraries()
    {
        LegacyFabricSample sample;
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY2(buildLoaderPlan(LoaderSelection{LoaderKind::LegacyFabric, QStringLiteral("0.20.1")},
                                 sample.version(), sample.net.catalogFetch(), {}, game.path(), {},
                                 &plan, &build, &error),
                 qPrintable(error));
        QVERIFY(build.valid());
        // 选取带内联大小的混入依赖：可复用字节数才能计入清单。
        DownloadItem item;
        for (const auto &candidate : build.files) {
            if (candidate.label == QStringLiteral("net.fabricmc:sponge-mixin:0.17.5+mixin.0.8.7"))
                item = candidate;
        }
        QVERIFY(!item.label.isEmpty());
        QVERIFY(item.size > 0);
        writeFile(game.filePath(item.relativePath), sample.contents.value(item.label));
        InstallPlan second;
        LoaderBuild secondBuild;
        QVERIFY2(buildLoaderPlan(LoaderSelection{LoaderKind::LegacyFabric, QStringLiteral("0.20.1")},
                                 sample.version(), sample.net.catalogFetch(), {}, game.path(), {},
                                 &second, &secondBuild, &error),
                 qPrintable(error));
        QVERIFY(second.reusableFiles >= 1);
        QVERIFY(second.reusableBytes > 0);
        QCOMPARE(second.category(QStringLiteral("Legacy Fabric 依赖库"))->reusable, 1);
    }

    void builderChoosesLatestStableWhenBuildIsEmpty()
    {
        LegacyFabricSample sample;
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY2(buildLoaderPlan(LoaderSelection{LoaderKind::LegacyFabric, {}}, sample.version(),
                                 sample.net.catalogFetch(), {}, game.path(), {}, &plan, &build,
                                 &error),
                 qPrintable(error));
        QCOMPARE(build.build, QStringLiteral("0.20.1"));
        QCOMPARE(build.fullId, QStringLiteral("fabric-loader-0.20.1-1.12.2"));
        QVERIFY(build.notes.join(' ').contains(QStringLiteral("meta.legacyfabric.net")));
    }

    void unsupportedOrUnknownBuildIsExplained()
    {
        LegacyFabricSample sample;
        sample.net.bodies.remove(buildUrl(QStringLiteral("0.20.1")));
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::LegacyFabric, QStringLiteral("0.20.1")},
                                 sample.version(), sample.net.catalogFetch(), {}, game.path(), {},
                                 &plan, &build, &error));
        QVERIFY2(error.contains(QStringLiteral("Legacy Fabric")), qPrintable(error));
        QVERIFY(error.contains(QStringLiteral("无法获取")));
        QVERIFY(!build.valid());
        QVERIFY(!build.error.isEmpty());

        // 没有任何稳定版时如实说明，不擅自替玩家改选非稳定构建。
        QTemporaryDir emptyGame;
        InstallPlan unstablePlan;
        LoaderBuild unstableBuild;
        QString unstableError;
        FakeNet unstableOnly;
        unstableOnly.bodies.insert(
            kListUrl,
            QByteArrayLiteral("[{\"loader\":{\"version\":\"0.20.0\",\"maven\":"
                              "\"net.fabricmc:fabric-loader:0.20.0\",\"stable\":false},"
                              "\"intermediary\":{\"maven\":\"net.legacyfabric:intermediary:1.12.2\"},"
                              "\"launcherMeta\":{\"min_java_version\":8}}]"));
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::LegacyFabric, {}}, sample.version(),
                                 unstableOnly.catalogFetch(), {}, emptyGame.path(), {},
                                 &unstablePlan, &unstableBuild, &unstableError));
        QVERIFY2(unstableError.contains(QStringLiteral("稳定发行版")), qPrintable(unstableError));
    }

    void mismatchedLegacyProfileIsRejected()
    {
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        const auto selection =
            LoaderSelection{LoaderKind::LegacyFabric, QStringLiteral("0.20.1")};

        // inheritsFrom 与所选游戏版本不符。
        {
            LegacyFabricSample sample;
            auto wrong = sample.profile020;
            wrong.insert(QStringLiteral("inheritsFrom"), QStringLiteral("1.11.2"));
            sample.net.bodies.insert(profileUrl(QStringLiteral("0.20.1")),
                                     QJsonDocument(wrong).toJson(QJsonDocument::Compact));
            QVERIFY(!buildLoaderPlan(selection, sample.version(), sample.net.catalogFetch(), {},
                                     game.path(), {}, &plan, &build, &error));
            QVERIFY2(error.contains(QStringLiteral("针对的是 Minecraft 1.11.2")),
                     qPrintable(error));
        }
        // 主类与构建信息不一致。
        {
            LegacyFabricSample sample;
            auto wrong = sample.profile020;
            wrong.insert(QStringLiteral("mainClass"),
                         QStringLiteral("net.minecraft.client.main.Main"));
            sample.net.bodies.insert(profileUrl(QStringLiteral("0.20.1")),
                                     QJsonDocument(wrong).toJson(QJsonDocument::Compact));
            QVERIFY(!buildLoaderPlan(selection, sample.version(), sample.net.catalogFetch(), {},
                                     game.path(), {}, &plan, &build, &error));
            QVERIFY2(error.contains(QStringLiteral("主类")), qPrintable(error));
        }
        // profile 没有引用所选构建的 fabric-loader 依赖。
        {
            LegacyFabricSample sample;
            auto wrong = sample.profile020;
            QJsonArray libs;
            for (const auto &entry : wrong.value(QStringLiteral("libraries")).toArray()) {
                if (entry.toObject().value(QStringLiteral("name")).toString()
                    == QStringLiteral("net.fabricmc:fabric-loader:0.20.1"))
                    continue;
                libs.append(entry);
            }
            wrong.insert(QStringLiteral("libraries"), libs);
            sample.net.bodies.insert(profileUrl(QStringLiteral("0.20.1")),
                                     QJsonDocument(wrong).toJson(QJsonDocument::Compact));
            QVERIFY(!buildLoaderPlan(selection, sample.version(), sample.net.catalogFetch(), {},
                                     game.path(), {}, &plan, &build, &error));
            QVERIFY2(error.contains(QStringLiteral("加载器依赖")), qPrintable(error));
        }
        // 缺少 Legacy Fabric 映射，或换成现代 Fabric 映射：拒绝按现代 Fabric 安装。
        {
            LegacyFabricSample sample;
            auto wrong = sample.profile020;
            QJsonArray libs;
            for (const auto &entry : wrong.value(QStringLiteral("libraries")).toArray()) {
                auto library = entry.toObject();
                const auto name = library.value(QStringLiteral("name")).toString();
                if (name == QStringLiteral("net.legacyfabric:intermediary:1.12.2")) {
                    library.insert(QStringLiteral("name"),
                                   QStringLiteral("net.fabricmc:intermediary:1.12.2"));
                }
                libs.append(library);
            }
            wrong.insert(QStringLiteral("libraries"), libs);
            sample.net.bodies.insert(profileUrl(QStringLiteral("0.20.1")),
                                     QJsonDocument(wrong).toJson(QJsonDocument::Compact));
            QVERIFY(!buildLoaderPlan(selection, sample.version(), sample.net.catalogFetch(), {},
                                     game.path(), {}, &plan, &build, &error));
            QVERIFY2(error.contains(QStringLiteral("现代 Fabric")), qPrintable(error));
        }
        {
            LegacyFabricSample sample;
            auto wrong = sample.profile020;
            QJsonArray libs;
            for (const auto &entry : wrong.value(QStringLiteral("libraries")).toArray()) {
                if (entry.toObject().value(QStringLiteral("name")).toString()
                    == QStringLiteral("net.legacyfabric:intermediary:1.12.2"))
                    continue;
                libs.append(entry);
            }
            wrong.insert(QStringLiteral("libraries"), libs);
            sample.net.bodies.insert(profileUrl(QStringLiteral("0.20.1")),
                                     QJsonDocument(wrong).toJson(QJsonDocument::Compact));
            QVERIFY(!buildLoaderPlan(selection, sample.version(), sample.net.catalogFetch(), {},
                                     game.path(), {}, &plan, &build, &error));
            QVERIFY2(error.contains(QStringLiteral("Legacy 映射依赖")), qPrintable(error));
        }
        // 构建信息给出的是现代 Fabric 的映射：在读取 profile 前就拒绝。
        {
            LegacyFabricSample sample;
            auto wrongBuild = sample.build020;
            auto intermediary = wrongBuild.value(QStringLiteral("intermediary")).toObject();
            intermediary.insert(QStringLiteral("maven"),
                                QStringLiteral("net.fabricmc:intermediary:1.12.2"));
            wrongBuild.insert(QStringLiteral("intermediary"), intermediary);
            sample.net.bodies.insert(buildUrl(QStringLiteral("0.20.1")),
                                     QJsonDocument(wrongBuild).toJson(QJsonDocument::Compact));
            QVERIFY(!buildLoaderPlan(selection, sample.version(), sample.net.catalogFetch(), {},
                                     game.path(), {}, &plan, &build, &error));
            QVERIFY2(error.contains(QStringLiteral("现代 Fabric")), qPrintable(error));
        }
        // 依赖地址不在允许的官方 Maven 内。
        {
            LegacyFabricSample sample;
            auto wrong = sample.profile020;
            QJsonArray libs;
            for (const auto &entry : wrong.value(QStringLiteral("libraries")).toArray()) {
                auto library = entry.toObject();
                if (library.value(QStringLiteral("name")).toString()
                    == QStringLiteral("net.fabricmc:fabric-loader:0.20.1")) {
                    library.insert(QStringLiteral("url"),
                                   QStringLiteral("https://example.invalid/maven/"));
                }
                libs.append(library);
            }
            wrong.insert(QStringLiteral("libraries"), libs);
            sample.net.bodies.insert(profileUrl(QStringLiteral("0.20.1")),
                                     QJsonDocument(wrong).toJson(QJsonDocument::Compact));
            QVERIFY(!buildLoaderPlan(selection, sample.version(), sample.net.catalogFetch(), {},
                                     game.path(), {}, &plan, &build, &error));
            QVERIFY2(error.contains(QStringLiteral("官方 Maven")), qPrintable(error));
        }
        // 缺少 SHA1 的依赖必须失败，不能把未校验的内容放进游戏。
        {
            LegacyFabricSample sample;
            sample.net.bodies.remove(
                QByteArrayLiteral("https://maven.fabricmc.net/net/fabricmc/fabric-loader/0.20.1/"
                                  "fabric-loader-0.20.1.jar.sha1"));
            QVERIFY(!buildLoaderPlan(selection, sample.version(), sample.net.catalogFetch(), {},
                                     game.path(), {}, &plan, &build, &error));
            QVERIFY2(error.contains(QStringLiteral("SHA1")), qPrintable(error));
        }
    }

    void resolvesLegacyFabricLayerAndDetectsLegacyFabric()
    {
        LegacyFabricSample sample;
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY2(buildLoaderPlan(LoaderSelection{LoaderKind::LegacyFabric, QStringLiteral("0.20.1")},
                                 sample.version(), sample.net.catalogFetch(), {}, game.path(), {},
                                 &plan, &build, &error),
                 qPrintable(error));
        // 写入 1.12.2 原版层（含同族 LWJGL 2 旧条目）与 Legacy Fabric 层。
        auto vanilla = QJsonDocument::fromJson(
            [] {
                VanillaSample v;
                return v.versionBody;
            }()).object();
        auto libraries = vanilla.value(QStringLiteral("libraries")).toArray();
        // 原版既有的同族 LWJGL 2 条目（由加载器层替换）。
        QJsonObject oldLwjgl{
            {QStringLiteral("name"), QStringLiteral("org.lwjgl.lwjgl:lwjgl:2.9.4-nightly-20150209")},
            {QStringLiteral("downloads"),
             QJsonObject{{QStringLiteral("artifact"),
                          QJsonObject{{QStringLiteral("path"),
                                       QStringLiteral("org/lwjgl/lwjgl/lwjgl/"
                                                      "2.9.4-nightly-20150209/"
                                                      "lwjgl-2.9.4-nightly-20150209.jar")}}}}}};
        libraries.append(oldLwjgl);
        vanilla.insert(QStringLiteral("libraries"), libraries);
        writeFile(game.path() + "/versions/1.12.2/1.12.2.json",
                  QJsonDocument(vanilla).toJson(QJsonDocument::Compact));
        writeFile(build.versionDirectory + "/" + build.fullId + ".json", build.layerBody);

        mcmeta::LayeredVersion layered;
        QVERIFY2(mcmeta::resolveVersion(build.versionDirectory, &layered, &error),
                 qPrintable(error));
        QVERIFY(layered.valid());
        QVERIFY(layered.layered);
        QCOMPARE(layered.baseId, QStringLiteral("1.12.2"));
        QCOMPARE(layered.loaderName, QStringLiteral("Legacy Fabric"));
        QCOMPARE(layered.loaderVersion, QStringLiteral("0.20.1"));
        QCOMPARE(layered.data.value(QStringLiteral("id")).toString(),
                 QStringLiteral("fabric-loader-0.20.1-1.12.2"));
        QCOMPARE(layered.data.value(QStringLiteral("mainClass")).toString(),
                 QStringLiteral("net.fabricmc.loader.impl.launch.knot.KnotClient"));
        // 加载器层在前；原版同族 LWJGL 2 条目（含测试追加的同族旧条目）被 Legacy Fabric
        // 的兼容条目替换，原版不相干的依赖只保留 a:b:1。
        const auto merged = layered.data.value(QStringLiteral("libraries")).toArray();
        // 层条目数 = 依赖库数（LWJGL 原生库在 profile 里算一条 natives）+ 层描述本身。
        QCOMPARE(build.files.size(), 11);
        QCOMPARE(merged.size(), build.files.size() + 1);
        QCOMPARE(merged.first().toObject().value(QStringLiteral("name")).toString(),
                 QStringLiteral("org.ow2.asm:asm:9.10.1"));
        bool hasLegacyLwjgl = false;
        bool hasOldLwjgl = false;
        bool hasBaseLibrary = false;
        for (const auto &entry : merged) {
            const auto name = entry.toObject().value(QStringLiteral("name")).toString();
            if (name == QStringLiteral("org.lwjgl.lwjgl:lwjgl:2.9.4+legacyfabric.18"))
                hasLegacyLwjgl = true;
            if (name == QStringLiteral("org.lwjgl.lwjgl:lwjgl:2.9.4-nightly-20150209"))
                hasOldLwjgl = true;
            if (name == QStringLiteral("a:b:1")) hasBaseLibrary = true;
        }
        QVERIFY(hasLegacyLwjgl);
        QVERIFY(!hasOldLwjgl);
        QVERIFY(hasBaseLibrary);
        QVERIFY(!layered.data.value(QStringLiteral("inheritsFrom")).isString());
        // 控制组：现代 Fabric 的 net.fabricmc:intermediary 仍识别为 Fabric Loader。
        QJsonObject modern{
            {QStringLiteral("id"), QStringLiteral("fabric-loader-0.20.1-1.20.1")},
            {QStringLiteral("inheritsFrom"), QStringLiteral("1.20.1")},
            {QStringLiteral("mainClass"),
             QStringLiteral("net.fabricmc.loader.impl.launch.knot.KnotClient")},
            {QStringLiteral("libraries"),
             QJsonArray{
                 QJsonObject{{QStringLiteral("name"),
                              QStringLiteral("net.fabricmc:intermediary:1.20.1")}},
                 QJsonObject{{QStringLiteral("name"),
                              QStringLiteral("net.fabricmc:fabric-loader:0.20.1")}}}}};
        writeFile(game.path() + "/versions/1.20.1/1.20.1.json",
                  R"({"id":"1.20.1","type":"release","mainClass":"net.minecraft.client.main.Main",)"
                  R"("arguments":{"game":[],"jvm":[]},"libraries":[],"assetIndex":{"id":"5"}})");
        writeFile(game.path() + "/versions/fabric-loader-0.20.1-1.20.1/"
                               "fabric-loader-0.20.1-1.20.1.json",
                  QJsonDocument(modern).toJson(QJsonDocument::Compact));
        mcmeta::LayeredVersion modernLayered;
        QVERIFY2(mcmeta::resolveVersion(
                     game.path() + "/versions/fabric-loader-0.20.1-1.20.1", &modernLayered,
                     &error),
                 qPrintable(error));
        QCOMPARE(modernLayered.loaderName, QStringLiteral("Fabric Loader"));
        QCOMPARE(modernLayered.loaderVersion, QStringLiteral("0.20.1"));
    }

    void bmclapiDoesNotProvideLegacyFabricResources()
    {
        // 实测 BMCLAPI 的 /maven/net/legacyfabric 与 /maven/org/lwjgl 路径均为 404；
        // 自动模式下 Legacy Fabric 资源只解析到官方发布方，锁定 BMCLAPI 时按缺项处理。
        QVERIFY(sourceProvidesCategory(DownloadSource::Official,
                                       QStringLiteral("Legacy Fabric Loader")));
        QVERIFY(sourceProvidesCategory(DownloadSource::Official,
                                       QStringLiteral("Legacy Fabric 依赖库")));
        QVERIFY(!sourceProvidesCategory(DownloadSource::BmclApi,
                                        QStringLiteral("Legacy Fabric Loader")));
        QVERIFY(!sourceProvidesCategory(DownloadSource::BmclApi,
                                        QStringLiteral("Legacy Fabric 依赖库")));
        QVERIFY(!sourceProvidesCategory(DownloadSource::BmclApi,
                                        QStringLiteral("Legacy Fabric 加载器元数据")));
        QVERIFY(sourceProvidesCategory(DownloadSource::BmclApi, QStringLiteral("依赖库")));

        const auto order =
            downloadSourceOrder(DownloadSource::BmclApi, QStringLiteral("Legacy Fabric Loader"));
        QCOMPARE(order.size(), 1);
        QCOMPARE(order.first(), DownloadSource::Official);
        const QUrl official(
            QStringLiteral("https://maven.legacyfabric.net/net/legacyfabric/intermediary/1.12.2/"
                           "intermediary-1.12.2.jar"));
        const auto targets = downloadTargets(official, DownloadSource::BmclApi,
                                             QStringLiteral("Legacy Fabric 依赖库"));
        QCOMPARE(targets.size(), 1);
        QCOMPARE(targets.first().source, DownloadSource::Official);
        QCOMPARE(targets.first().url, official);
    }

    void lockedBmclapiGatesLegacyFabricMetadataAndPausesDependencies()
    {
        LegacyFabricSample sample;
        const auto policy = DownloadSourcePolicy::locked(DownloadSource::BmclApi);
        // 锁定 BMCLAPI：Legacy Fabric Meta 不在镜像内，列表取数被拦下且不向官方源发请求；
        // 玩家明确授权仅为元数据换源后才向发布方请求。
        bool gated = false;
        QString gateError;
        const auto gatedFetch = policyLoaderFetch(sample.net.catalogFetch(), policy, false, &gated,
                                                  &gateError);
        QVERIFY(gatedFetch);
        const auto blocked = loadLoaderCatalog(LoaderKind::LegacyFabric, QStringLiteral("1.12.2"),
                                               gatedFetch, {});
        QVERIFY(!blocked.loaded);
        QVERIFY(gated);
        QVERIFY2(blocked.error.contains(QStringLiteral("锁定的BMCLAPI")), qPrintable(blocked.error));
        QVERIFY(blocked.error.contains(QStringLiteral("Legacy Fabric 加载器元数据")));
        QVERIFY2(sample.net.requested.isEmpty(),
                 qPrintable("锁定来源下不应发出请求：" + sample.net.requested.join(' ')));

        bool allowedGated = false;
        const auto allowedFetch = policyLoaderFetch(sample.net.catalogFetch(), policy, true,
                                                    &allowedGated, nullptr);
        const auto catalog = loadLoaderCatalog(LoaderKind::LegacyFabric, QStringLiteral("1.12.2"),
                                               allowedFetch, {});
        QVERIFY2(catalog.loaded, qPrintable(catalog.error));
        QVERIFY(!allowedGated);
        QCOMPARE(catalog.latestStable()->build, QStringLiteral("0.20.1"));
        for (const auto &url : sample.net.requested)
            QVERIFY2(!url.contains(QStringLiteral("bmclapi")), qPrintable(url));

        // 锁定 BMCLAPI 且未授权换源：Legacy Fabric 依赖库类别不向官方 Maven 请求，按缺项暂停。
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY2(buildLoaderPlan(LoaderSelection{LoaderKind::LegacyFabric, QStringLiteral("0.20.1")},
                                 sample.version(), sample.net.catalogFetch(), {}, game.path(), {},
                                 &plan, &build, &error),
                 qPrintable(error));
        sample.net.requested.clear();
        DownloadOptions options;
        options.allowSourceSwitch = false;
        const auto downloads = downloadFiles(build.files, game.path(), sample.net.downloadFetch(),
                                             DownloadSource::BmclApi, {}, options);
        QVERIFY(!downloads.ok());
        QCOMPARE(downloads.downloaded, 0);
        QCOMPARE(downloads.paused, build.files.size());
        QVERIFY(downloads.failures.size() >= 1);
        QVERIFY2(sample.net.requested.isEmpty(),
                 qPrintable("锁定缺项时不应请求官方来源：" + sample.net.requested.join(' ')));
        QVERIFY(downloads.sourceSummary().contains(QStringLiteral("暂停")));
    }

    void installsLegacyFabricAfterVanillaAndReusesEverything()
    {
        InstallSample sample;
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
        QVERIFY(result.loaderInstalled);
        QCOMPARE(result.loaderBuild.fullId, QStringLiteral("fabric-loader-0.20.1-1.12.2"));
        QCOMPARE(result.loaderBuild.build, QStringLiteral("0.20.1"));
        QCOMPARE(result.loaderBuild.requiredJavaMajor, 8);
        const auto profileDirectory =
            sample.gameRoot + "/versions/fabric-loader-0.20.1-1.12.2";
        QCOMPARE(result.versionDirectory, profileDirectory);
        const auto layerPath = profileDirectory + "/fabric-loader-0.20.1-1.12.2.json";
        QVERIFY(QFileInfo(layerPath).isFile());
        QVERIFY(QFileInfo(sample.gameRoot + "/versions/1.12.2/1.12.2.json").isFile());
        QVERIFY(QFileInfo(sample.gameRoot + "/versions/1.12.2/1.12.2.jar").isFile());
        QVERIFY(QFileInfo(sample.gameRoot
                          + "/libraries/net/legacyfabric/intermediary/1.12.2/"
                            "intermediary-1.12.2.jar")
                    .isFile());
        QVERIFY(QFileInfo(sample.gameRoot
                          + "/libraries/net/fabricmc/fabric-loader/0.20.1/"
                            "fabric-loader-0.20.1.jar")
                    .isFile());
        QVERIFY(QFileInfo(legacyLwjglJar(sample.gameRoot)).isFile());
        QVERIFY(QFileInfo(legacyLwjglPlatformJar(sample.gameRoot)).isFile());
        QCOMPARE(result.loaderFiles, 12);
        QCOMPARE(result.files, result.plan.files.size() + result.loaderFiles);
        QCOMPARE(result.plan.category(QStringLiteral("Legacy Fabric Loader"))->count, 1);
        QCOMPARE(result.plan.category(QStringLiteral("Legacy Fabric 依赖库"))->count, 10);
        QCOMPARE(result.plan.category(QStringLiteral("加载器描述"))->count, 1);
        QVERIFY(result.notes.join(' ').contains(QStringLiteral("Legacy Fabric API")));
        QVERIFY(result.notes.join(' ').contains(QStringLiteral("meta.legacyfabric.net")));
        QVERIFY(result.notes.join(' ').contains(QStringLiteral("旧版启动参数")));
        QVERIFY(result.notes.join(' ').contains(QStringLiteral("Legacy Fabric 0.20.1 已安装")));
        QVERIFY(result.downloaded > 0);
        // 实际来源汇总包含 Legacy Fabric 依赖库的官方 Maven 下载；层描述由启动器本地写入。
        QCOMPARE(result.downloadedOfficial, result.downloaded - 1);
        QCOMPARE(result.downloadedBmclapi, 0);
        QVERIFY(result.sourceSummary.contains(QStringLiteral("官方源")));
        QVERIFY(result.notes.join(' ').contains(QStringLiteral("由启动器写入")));
        // 原版版本描述没有被加载器层覆盖，层描述保留继承与 Legacy Fabric 主类。
        QFile layer(layerPath);
        QVERIFY(layer.open(QIODevice::ReadOnly));
        const auto layerObject = QJsonDocument::fromJson(layer.readAll()).object();
        QCOMPARE(layerObject.value(QStringLiteral("id")).toString(),
                 QStringLiteral("fabric-loader-0.20.1-1.12.2"));
        QCOMPARE(layerObject.value(QStringLiteral("inheritsFrom")).toString(),
                 QStringLiteral("1.12.2"));
        QCOMPARE(layerObject.value(QStringLiteral("mainClass")).toString(),
                 QStringLiteral("net.fabricmc.loader.impl.launch.knot.KnotClient"));

        const auto second = run(sample.request());
        QVERIFY2(second.ok, qPrintable(second.error));
        QCOMPARE(second.downloaded, 0);
        QCOMPARE(second.reused, second.files);
        QCOMPARE(second.versionDirectory, profileDirectory);
        QVERIFY(second.loaderInstalled);
        QCOMPARE(second.loaderBuild.build, QStringLiteral("0.20.1"));
    }

    void failedLegacyFabricDownloadKeepsVanillaAndIsNotReportedInstalled()
    {
        InstallSample sample;
        sample.net.failed << mavenUrlFor(QStringLiteral("net.fabricmc:fabric-loader:0.20.1"),
                                         kFabricMaven);
        const auto result = run(sample.request());
        QVERIFY(!result.ok);
        QVERIFY(!result.loaderInstalled);
        QVERIFY2(result.error.contains(QStringLiteral("原版游戏文件已安装")),
                 qPrintable(result.error));
        QVERIFY(result.error.contains(QStringLiteral("Legacy Fabric")));
        QVERIFY(result.error.contains(QStringLiteral("未就绪")));
        QVERIFY(result.failures.size() >= 1);
        QCOMPARE(result.versionDirectory, sample.gameRoot + "/versions/1.12.2");
        QVERIFY(QFileInfo(sample.gameRoot + "/versions/1.12.2/1.12.2.jar").isFile());
        QVERIFY(!QFileInfo::exists(sample.gameRoot
                                   + "/versions/fabric-loader-0.20.1-1.12.2/"
                                     "fabric-loader-0.20.1-1.12.2.json"));

        // 恢复后重试：原版文件继续复用，缺失的 Legacy Fabric 依赖补齐后仍用玩家选定的 0.20.1。
        sample.net.failed.clear();
        const auto retry = run(sample.request());
        QVERIFY2(retry.ok, qPrintable(retry.error));
        QVERIFY(retry.loaderInstalled);
        QCOMPARE(retry.loaderBuild.build, QStringLiteral("0.20.1"));
        QCOMPARE(retry.versionDirectory,
                 sample.gameRoot + "/versions/fabric-loader-0.20.1-1.12.2");
        QVERIFY(retry.downloaded < retry.files);
        QVERIFY(retry.reused > 0);
    }

    void bmclapiPreferredLegacyFabricFilesUseOfficialPublisher()
    {
        LegacyFabricSample sample;
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY2(buildLoaderPlan(LoaderSelection{LoaderKind::LegacyFabric, QStringLiteral("0.20.1")},
                                 sample.version(), sample.net.catalogFetch(), {}, game.path(), {},
                                 &plan, &build, &error),
                 qPrintable(error));
        sample.net.requested.clear();
        // 首选 BMCLAPI 时 Legacy Fabric 资源仍只从发布方官方 Maven 取得：不向 BMCLAPI 发请求。
        const auto downloads = downloadFiles(build.files, game.path(), sample.net.downloadFetch(),
                                             DownloadSource::BmclApi);
        QVERIFY2(downloads.ok(), qPrintable(downloads.error + '\n'
                                            + downloads.failures.join('\n')));
        QCOMPARE(downloads.failures.size(), 0);
        QCOMPARE(downloads.downloadedBmclapi, 0);
        QCOMPARE(downloads.downloadedOfficial, build.files.size());
        QVERIFY(downloads.sourceSummary().contains(QStringLiteral("官方源")));
        for (const auto &url : sample.net.requested) {
            QVERIFY2(!url.contains(QStringLiteral("bmclapi")), qPrintable(url));
            QVERIFY2(url.startsWith(QStringLiteral("https://maven.fabricmc.net/"))
                         || url.startsWith(QStringLiteral("https://maven.legacyfabric.net/")),
                     qPrintable(url));
        }
    }

    void readinessReportsLegacyFabricEvidenceAndMissingLibrary()
    {
        InstallSample sample;
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error));
        const auto java = makeJava(sample.temp);
        auto future = checkLocalGame(result.versionDirectory, java);
        future.waitForFinished();
        const auto report = future.result();
        QVERIFY2(report.ready(), qPrintable(report.issues.join('\n')));
        QCOMPARE(report.version, QStringLiteral("1.12.2"));
        QCOMPARE(report.loaderName, QStringLiteral("Legacy Fabric"));
        QCOMPARE(report.loaderVersion, QStringLiteral("0.20.1"));
        QCOMPARE(report.loaderProfile, QStringLiteral("fabric-loader-0.20.1-1.12.2"));
        QCOMPARE(report.baseVersionDirectory, sample.gameRoot + "/versions/1.12.2");
        QVERIFY(report.notes.join(' ').contains(QStringLiteral("旧版启动参数")));
        QVERIFY(report.notes.join(' ').contains(QStringLiteral("安装包含 Legacy Fabric 0.20.1")));

        QFile::remove(sample.gameRoot
                      + "/libraries/net/legacyfabric/intermediary/1.12.2/"
                        "intermediary-1.12.2.jar");
        auto broken = checkLocalGame(result.versionDirectory, java);
        broken.waitForFinished();
        const auto brokenReport = broken.result();
        QVERIFY(!brokenReport.ready());
        QVERIFY2(brokenReport.issues.join(' ').contains(QStringLiteral("intermediary")),
                 qPrintable(brokenReport.issues.join('\n')));
    }

    void launchUsesLegacyFabricMainClassAndOldArguments()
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
        QVERIFY2(command.contains(QStringLiteral("fabric-loader-0.20.1.jar")), qPrintable(command));
        QVERIFY2(command.contains(QStringLiteral("intermediary-1.12.2.jar")), qPrintable(command));
        QVERIFY2(command.contains(QStringLiteral("lwjgl-2.9.4+legacyfabric.18.jar")),
                 qPrintable(command));
        QVERIFY2(command.contains(QStringLiteral("lwjgl_util-2.9.4+legacyfabric.18.jar")),
                 qPrintable(command));
        // 原版同族 LWJGL 2 旧条目被加载器层替换：不在 classpath 里。
        QVERIFY2(!command.contains(QStringLiteral("lwjgl-2.9.4-nightly-20150209.jar")),
                 qPrintable(command));
        // 原生库压缩包只解压，不进入 classpath。
        QVERIFY2(!command.contains(QStringLiteral("lwjgl-platform-2.9.4+legacyfabric.18-")
                                   + classifierOf(findLibrary(
                                       QJsonDocument::fromJson(
                                           fixture("profile-1.12.2-0.20.1.json")).object(),
                                       QStringLiteral(
                                           "org.lwjgl.lwjgl:lwjgl-platform:2.9.4+legacyfabric.18")))
                                   + QStringLiteral(".jar")),
                 qPrintable(command));
        QVERIFY(command.contains(QStringLiteral("1.12.2.jar")));
        // 旧版启动路径：补充 JVM 参数并使用 minecraftArguments 展开的游戏参数。
        QVERIFY2(command.contains(QStringLiteral("-Djava.library.path=")), qPrintable(command));
        QVERIFY2(command.contains(QStringLiteral("-cp")), qPrintable(command));
        // 假 Java 的重定向文件可能先出现、内容稍后才写完：等到完整参数出现再核对。
        QString received;
        for (int attempt = 0; attempt < 100; ++attempt) {
            QFile args(capture + "/args.txt");
            if (args.open(QIODevice::ReadOnly)) {
                received = QString::fromUtf8(args.readAll());
                if (received.contains(QStringLiteral("fabric-loader-0.20.1-1.12.2"))) break;
            }
            QTest::qWait(50);
        }
        QVERIFY2(received.contains(QStringLiteral("fabric-loader-0.20.1-1.12.2")),
                 qPrintable(received));
        QVERIFY2(received.contains(QStringLiteral("--gameDir")), qPrintable(received));
        QVERIFY2(received.contains(QStringLiteral("--assetsDir")), qPrintable(received));
        QVERIFY2(received.contains(QStringLiteral("--assetIndex\n1.12")), qPrintable(received));
        QVERIFY2(received.contains(QStringLiteral("--username\nTester")), qPrintable(received));
        // 加载器层的 LWJGL 2 原生库被解压到实例原生库目录。
        const auto natives = sample.temp.filePath("instance")
            + "/.launcher/natives/fabric-loader-0.20.1-1.12.2-" + mcmeta::nativeArchitecture()
            + "/liblwjgl.so";
        QVERIFY2(QFileInfo(natives).isFile(), qPrintable(natives));
        launcher.stop();
    }

    void launchRefusesMissingLegacyFabricLibrary()
    {
        InstallSample sample;
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error));
        QFile::remove(sample.gameRoot
                      + "/libraries/net/legacyfabric/intermediary/1.12.2/"
                        "intermediary-1.12.2.jar");
        const auto java = makeJava(sample.temp);
        GameLauncher launcher;
        QSignalSpy phases(&launcher, &GameLauncher::phaseChanged);
        launcher.start({result.versionDirectory, java, QStringLiteral("Tester"),
                        sample.temp.filePath("instance")});
        QVERIFY(!launcher.running());
        QVERIFY(!phases.isEmpty());
        const auto detail = phases.last().at(1).toString();
        QVERIFY2(detail.contains(QStringLiteral("启动所需文件缺失")), qPrintable(detail));
        QVERIFY2(detail.contains(QStringLiteral("intermediary")), qPrintable(detail));
    }

    void previewSeparatesLegacyFabricLoaderFromPrerequisites()
    {
        InstallSample sample;
        auto future = previewVersion(sample.vanilla.version, sample.net.catalogFetch(),
                                     CatalogCache{sample.temp.filePath("preview-cache")},
                                     sample.gameRoot, QStringLiteral("legacyfabric"),
                                     QStringLiteral("0.20.1"), sample.gameRoot);
        future.waitForFinished();
        const auto preview = future.result();
        QVERIFY2(preview.loaded, qPrintable(preview.error));
        QVERIFY(preview.loaderError.isEmpty());
        QCOMPARE(preview.loaderFamily, QStringLiteral("Legacy Fabric"));
        QCOMPARE(preview.loaderBuild, QStringLiteral("0.20.1"));
        QCOMPARE(preview.loaderFullId, QStringLiteral("fabric-loader-0.20.1-1.12.2"));
        QCOMPARE(preview.loaderVersionDirectory,
                 sample.gameRoot + "/versions/fabric-loader-0.20.1-1.12.2");
        QVERIFY(preview.category(QStringLiteral("Legacy Fabric Loader")));
        QCOMPARE(preview.category(QStringLiteral("Legacy Fabric Loader"))->count, 1);
        QVERIFY(preview.category(QStringLiteral("Legacy Fabric 依赖库")));
        QCOMPARE(preview.category(QStringLiteral("Legacy Fabric 依赖库"))->count, 10);
        QVERIFY(preview.notes.join(' ').contains(QStringLiteral("Legacy Fabric API")));
        QCOMPARE(preview.javaMajor, 8);
        QVERIFY(preview.downloadBytes > 0);
    }

    void previewExplainsUnavailableLegacyFabricAndBlocksInstall()
    {
        InstallSample sample;
        sample.net.bodies.remove(buildUrl(QStringLiteral("0.20.1")));
        auto future = previewVersion(sample.vanilla.version, sample.net.catalogFetch(), {},
                                     sample.gameRoot, QStringLiteral("legacyfabric"),
                                     QStringLiteral("0.20.1"), sample.gameRoot);
        future.waitForFinished();
        const auto preview = future.result();
        QVERIFY(preview.loaded);
        QVERIFY(!preview.loaderError.isEmpty());
        QVERIFY2(preview.loaderError.contains(QStringLiteral("Legacy Fabric")),
                 qPrintable(preview.loaderError));
        QVERIFY(preview.notes.join(' ').contains(QStringLiteral("Legacy Fabric")));
        QVERIFY(preview.loaderFullId.isEmpty());
    }

    void legacyFabricInstanceIsIndependentFromVanillaInstance()
    {
        InstallSample sample;
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error));
        QTemporaryDir data;
        InstanceStore store(data.filePath("instances.json"));
        const auto java = makeJava(sample.temp);
        const auto vanilla =
            store.create({sample.gameRoot + "/versions/1.12.2", QString(), java});
        QVERIFY2(vanilla.isValid(), qPrintable(vanilla.id));
        QCOMPARE(vanilla.gameVersion, QStringLiteral("1.12.2"));
        const auto legacyFabric =
            store.create({result.versionDirectory, QStringLiteral("Legacy Fabric"), java});
        QVERIFY2(legacyFabric.isValid(), qPrintable(legacyFabric.id));
        QCOMPARE(legacyFabric.gameVersion, QStringLiteral("1.12.2"));
        QVERIFY(legacyFabric.id != vanilla.id);
        QVERIFY(legacyFabric.directory != vanilla.directory);
        QVERIFY(legacyFabric.versionDirectory != vanilla.versionDirectory);
        for (const auto &instance : {vanilla, legacyFabric}) {
            QVERIFY(QFileInfo(instance.savesDirectory()).isDir());
            QVERIFY(QFileInfo(instance.modsDirectory()).isDir());
            QVERIFY(QFileInfo(instance.configDirectory()).isDir());
        }
        QVERIFY(store.remove(legacyFabric.id));
        QVERIFY(store.instance(vanilla.id).isValid());
        QVERIFY(QFileInfo(vanilla.savesDirectory()).isDir());
    }
};

QTEST_MAIN(TestLegacyFabric)
#include "tst_legacyfabric.moc"
