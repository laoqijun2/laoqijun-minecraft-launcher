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
    static const QString anchor = QFINDTESTDATA("fixtures/liteloader/versions.json");
    QFile file(QFileInfo(anchor).absolutePath() + '/' + name);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

QByteArray digest(const QByteArray &data, QCryptographicHash::Algorithm algorithm)
{
    return QCryptographicHash::hash(data, algorithm).toHex();
}

QByteArray digest(const QByteArray &data)
{
    return digest(data, QCryptographicHash::Sha1);
}

void writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("测试文件写入失败");
}

const QString kOfficialManifest =
    QStringLiteral("https://dl.liteloader.com/versions/versions.json");
const QString kMirrorManifest =
    QStringLiteral("https://bmclapi2.bangbang93.com/maven/com/mumfrey/liteloader/versions.json");
const QString kPublisherRoot = QStringLiteral("https://dl.liteloader.com/versions/");
const QString kMirrorRoot = QStringLiteral("https://bmclapi2.bangbang93.com/maven/");
const QString kLaunchwrapperUrl = QStringLiteral(
    "https://libraries.minecraft.net/net/minecraft/launchwrapper/1.12/launchwrapper-1.12.jar");
const QString kAsm52Url = QStringLiteral(
    "https://repo.maven.apache.org/maven2/org/ow2/asm/asm-all/5.2/asm-all-5.2.jar");
const QString kAsm503Url = QStringLiteral(
    "https://repo.maven.apache.org/maven2/org/ow2/asm/asm-all/5.0.3/asm-all-5.0.3.jar");
const QString kTweak = QStringLiteral("com.mumfrey.liteloader.launch.LiteLoaderTweaker");

// 上游取数接缝的测试实现：只返回录制或按真实结构改写的小文件，不联网。
class FakeNet {
public:
    QHash<QString, QByteArray> bodies;
    QStringList failed;
    mutable QStringList requested;

    CatalogFetch catalogFetch() const
    {
        return [this](const QUrl &url, QByteArray *body, QString *error) {
            QMutexLocker lock(mutex.data());
            requested << url.toString();
            if (!bodies.contains(url.toString()) || failed.contains(url.toString())) {
                *error = QStringLiteral("HTTP 500：%1").arg(url.toString());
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
            requested << url.toString();
            if (!bodies.contains(url.toString()) || failed.contains(url.toString())) {
                *error = QStringLiteral("HTTP 500：%1").arg(url.toString());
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

QJsonObject sidecars()
{
    return QJsonDocument::fromJson(fixture("sidecars.json")).object();
}

// 官方清单里的真实 1.12.2 / 1.10.2 版本描述；当前官方清单 URL 与 SHA1 取自 Mojang。
CatalogVersion realBase(const QString &id)
{
    CatalogVersion version;
    version.id = id;
    version.type = QStringLiteral("release");
    if (id == QStringLiteral("1.12.2")) {
        version.url = QUrl(QStringLiteral(
            "https://piston-meta.mojang.com/v1/packages/832d95b9f40699d4961394dcf6cf549e65f15dc5/1.12.2.json"));
        version.sha1 = QStringLiteral("832d95b9f40699d4961394dcf6cf549e65f15dc5");
    } else {
        version.url = QUrl(QStringLiteral(
            "https://piston-meta.mojang.com/v1/packages/819460dcabf1a2e41b0cf65d342b18ad8dc12281/1.10.2.json"));
        version.sha1 = QStringLiteral("819460dcabf1a2e41b0cf65d342b18ad8dc12281");
    }
    return version;
}

// 真实元数据夹具夹具：官方主机 500、BMCLAPI 镜像返回发布方清单；版本描述与
// 官方 Maven 的 .sha1 都是录制值。
struct RealMetadata {
    FakeNet net;

    explicit RealMetadata(const QString &id = QStringLiteral("1.12.2"))
        : base(realBase(id))
    {
        net.bodies.insert(kMirrorManifest, fixture("versions.json"));
        net.bodies.insert(base.url.toString(), fixture(id + QStringLiteral(".json")));
        const auto side = sidecars();
        for (auto it = side.constBegin(); it != side.constEnd(); ++it) {
            net.bodies.insert(it.key() + QStringLiteral(".sha1"), it.value().toString().toUtf8());
            const QUrl official(it.key());
            const auto mirror = sourceUrl(official, DownloadSource::BmclApi);
            if (mirror.isValid() && mirror != official)
                net.bodies.insert(mirror.toString() + QStringLiteral(".sha1"),
                                  it.value().toString().toUtf8());
        }
    }

    CatalogVersion base;
};

// 预览/安装用的最小原版安装来源（旧格式 Minecraft 1.12.2）。
struct VanillaLegacySample {
    QByteArray client = "legacy client";
    QByteArray library = "legacy base library";
    QByteArray asset = "legacy asset";
    QByteArray indexBody;
    QByteArray versionBody;
    FakeNet net;
    CatalogVersion version;

    VanillaLegacySample()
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

        QJsonObject clientDownload;
        clientDownload.insert(QStringLiteral("url"),
                              QStringLiteral("https://piston-data.mojang.com/v1/objects/c/1.12.2.jar"));
        clientDownload.insert(QStringLiteral("sha1"), QString::fromLatin1(digest(client)));
        clientDownload.insert(QStringLiteral("size"), client.size());

        QJsonObject artifact;
        artifact.insert(QStringLiteral("path"), QStringLiteral("com/example/base/1.0/base-1.0.jar"));
        artifact.insert(QStringLiteral("url"),
                        QStringLiteral("https://libraries.minecraft.net/com/example/base/1.0/base-1.0.jar"));
        artifact.insert(QStringLiteral("sha1"), QString::fromLatin1(digest(library)));
        artifact.insert(QStringLiteral("size"), library.size());
        QJsonObject libraryObject;
        libraryObject.insert(QStringLiteral("name"), QStringLiteral("com.example:base:1.0"));
        libraryObject.insert(QStringLiteral("downloads"),
                             QJsonObject{{QStringLiteral("artifact"), artifact}});

        QJsonObject javaVersion;
        javaVersion.insert(QStringLiteral("component"), QStringLiteral("jre-legacy"));
        javaVersion.insert(QStringLiteral("majorVersion"), 8);

        QJsonObject assetIndex;
        assetIndex.insert(QStringLiteral("id"), QStringLiteral("12"));
        assetIndex.insert(QStringLiteral("url"),
                          QStringLiteral("https://piston-meta.mojang.com/v1/packages/i/12.json"));
        assetIndex.insert(QStringLiteral("sha1"), indexSha);
        assetIndex.insert(QStringLiteral("size"), indexBody.size());

        QJsonObject versionObject;
        versionObject.insert(QStringLiteral("id"), QStringLiteral("1.12.2"));
        versionObject.insert(QStringLiteral("type"), QStringLiteral("release"));
        versionObject.insert(QStringLiteral("mainClass"),
                             QStringLiteral("net.minecraft.client.main.Main"));
        versionObject.insert(
            QStringLiteral("minecraftArguments"),
            QStringLiteral("--username ${auth_player_name} --version ${version_name} "
                           "--gameDir ${game_directory} --assetsDir ${assets_root} "
                           "--assetIndex ${assets_index_name} --uuid ${auth_uuid} "
                           "--accessToken ${auth_access_token} --userType ${user_type} "
                           "--versionType ${version_type}"));
        versionObject.insert(QStringLiteral("javaVersion"), javaVersion);
        versionObject.insert(QStringLiteral("downloads"),
                             QJsonObject{{QStringLiteral("client"), clientDownload}});
        versionObject.insert(QStringLiteral("libraries"), QJsonArray{libraryObject});
        versionObject.insert(QStringLiteral("assetIndex"), assetIndex);
        versionBody = QJsonDocument(versionObject).toJson();

        const auto assetUrl = QStringLiteral("https://resources.download.minecraft.net/%1/%2")
                                  .arg(assetSha.left(2), assetSha);
        net.bodies.insert(version.url.toString(), versionBody);
        net.bodies.insert(QStringLiteral("https://piston-meta.mojang.com/v1/packages/i/12.json"),
                          indexBody);
        net.bodies.insert(QStringLiteral("https://piston-data.mojang.com/v1/objects/c/1.12.2.jar"),
                          client);
        net.bodies.insert(
            QStringLiteral("https://libraries.minecraft.net/com/example/base/1.0/base-1.0.jar"),
            library);
        net.bodies.insert(assetUrl, asset);

        version.id = QStringLiteral("1.12.2");
        version.type = QStringLiteral("release");
        version.url = QUrl(QStringLiteral(
            "https://piston-meta.mojang.com/v1/packages/v/1.12.2.json"));
        version.sha1 = QString::fromLatin1(digest(versionBody));
        net.bodies.insert(version.url.toString(), versionBody);
    }
};

// 把真实清单里 1.12.2 的构建 MD5 改成小文件的 MD5，并同步生成依赖库的 SHA1；
// 安装路径、层结构、来源与校验逻辑仍走真实实现，只是不提交 1.7 MB 的发布方 jar。
struct PatchConfig {
    QByteArray liteloaderJar = "fake liteloader 1.12.2 jar";
    QByteArray launchwrapper = "fake launchwrapper 1.12";
    QByteArray asmAll = "fake asm-all 5.2";
};

QByteArray patchedManifest(const PatchConfig &config, const QString &mc = QStringLiteral("1.12.2"))
{
    auto root = QJsonDocument::fromJson(fixture("versions.json")).object();
    auto versions = root.value(QStringLiteral("versions")).toObject();
    auto entry = versions.value(mc).toObject();
    const auto jarMd5 = QString::fromLatin1(digest(config.liteloaderJar, QCryptographicHash::Md5));
    auto snapshots = entry.value(QStringLiteral("snapshots")).toObject();
    auto artefacts = snapshots.value(QStringLiteral("com.mumfrey:liteloader")).toObject();
    for (auto it = artefacts.begin(); it != artefacts.end(); ++it) {
        auto object = it.value().toObject();
        object.insert(QStringLiteral("md5"), jarMd5);
        it.value() = object;
    }
    snapshots.insert(QStringLiteral("com.mumfrey:liteloader"), artefacts);
    entry.insert(QStringLiteral("snapshots"), snapshots);
    versions.insert(mc, entry);
    root.insert(QStringLiteral("versions"), versions);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

struct LiteInstallSample {
    QTemporaryDir temp;
    VanillaLegacySample vanilla;
    PatchConfig patch;
    FakeNet net;
    QString gameRoot = temp.filePath("managed");

    LiteInstallSample()
    {
        net.bodies = vanilla.net.bodies;
        net.bodies.insert(kMirrorManifest, patchedManifest(patch));
        // 依赖库：官方仓库与 BMCLAPI 镜像都能提供；sha1 是小文件的真实值。
        const auto launchwrapperSha = QString::fromLatin1(digest(patch.launchwrapper));
        const auto asmSha = QString::fromLatin1(digest(patch.asmAll));
        net.bodies.insert(kLaunchwrapperUrl, patch.launchwrapper);
        net.bodies.insert(kLaunchwrapperUrl + QStringLiteral(".sha1"), launchwrapperSha.toUtf8());
        net.bodies.insert(kAsm52Url, patch.asmAll);
        net.bodies.insert(kAsm52Url + QStringLiteral(".sha1"), asmSha.toUtf8());
        const auto launchwrapperMirror = sourceUrl(QUrl(kLaunchwrapperUrl), DownloadSource::BmclApi);
        const auto asmMirror = sourceUrl(QUrl(kAsm52Url), DownloadSource::BmclApi);
        net.bodies.insert(launchwrapperMirror.toString(), patch.launchwrapper);
        net.bodies.insert(launchwrapperMirror.toString() + QStringLiteral(".sha1"),
                          launchwrapperSha.toUtf8());
        net.bodies.insert(asmMirror.toString(), patch.asmAll);
        net.bodies.insert(asmMirror.toString() + QStringLiteral(".sha1"), asmSha.toUtf8());
        // LiteLoader jar：发布方主机的版本坐标路径当前不可用，BMCLAPI 镜像可用。
        const auto officialJar = kPublisherRoot
            + QStringLiteral("com/mumfrey/liteloader/1.12.2-SNAPSHOT/liteloader-1.12.2-SNAPSHOT.jar");
        const auto mirrorJar = kMirrorRoot
            + QStringLiteral("com/mumfrey/liteloader/1.12.2-SNAPSHOT/liteloader-1.12.2-SNAPSHOT.jar");
        net.failed << officialJar;
        net.bodies.insert(mirrorJar, patch.liteloaderJar);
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
        request.loader =
            LoaderSelection{LoaderKind::LiteLoader, QStringLiteral("1.12.2-SNAPSHOT")};
        return request;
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
    const auto root = temp.filePath("jdk8");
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

} // namespace

class TestLiteLoader : public QObject {
    Q_OBJECT

private slots:
    void catalogListsHistoricalBuildsFromPublisherManifest()
    {
        // 发布方清单保留 16 个游戏版本：1.10.2 有稳定版与快照，1.12.2 只有快照，
        // 1.7.10 保留 6 个 release 构建。官方主机本次 500，回落到 BMCLAPI 镜像。
        RealMetadata real(QStringLiteral("1.12.2"));
        QTemporaryDir cache;
        const auto catalog = loadLoaderCatalog(
            LoaderKind::LiteLoader, QStringLiteral("1.12.2"), real.net.catalogFetch(),
            CatalogCache{cache.path()});
        QVERIFY2(catalog.loaded, qPrintable(catalog.error));
        QCOMPARE(catalog.familyName, QStringLiteral("LiteLoader"));
        QVERIFY(catalog.kind == LoaderKind::LiteLoader);
        QCOMPARE(catalog.entries.size(), 1);
        QCOMPARE(catalog.entries.first().build, QStringLiteral("1.12.2-SNAPSHOT"));
        QVERIFY(!catalog.entries.first().stable);
        QVERIFY(!catalog.latestStable());
        QCOMPARE(catalog.entries.first().requiredJavaMajor, 8);
        // 官方源失败后只请求一次镜像；请求里没有降级成 HTTP。
        QCOMPARE(real.net.requested,
                 QStringList({kOfficialManifest, kMirrorManifest}));
        for (const auto &url : real.net.requested) QVERIFY(url.startsWith(QStringLiteral("https://")));
        QVERIFY2(catalog.notes.join(' ').contains(QStringLiteral("BMCLAPI 镜像")),
                 qPrintable(catalog.notes.join('\n')));
        QVERIFY(catalog.notes.join(' ').contains(QStringLiteral("HTTP 500")));
        QVERIFY(QFileInfo::exists(cache.path() + "/liteloader/versions.json"));

        const auto stable = loadLoaderCatalog(
            LoaderKind::LiteLoader, QStringLiteral("1.10.2"), real.net.catalogFetch(),
            CatalogCache{cache.path()});
        QVERIFY2(stable.loaded, qPrintable(stable.error));
        QCOMPARE(stable.entries.size(), 2);
        QCOMPARE(stable.entries.at(0).build, QStringLiteral("1.10.2"));
        QVERIFY(stable.entries.at(0).stable);
        QCOMPARE(stable.entries.at(1).build, QStringLiteral("1.10.2-SNAPSHOT"));
        QVERIFY(!stable.entries.at(1).stable);
        QVERIFY(stable.entries.at(0).recommended);
        QVERIFY(!stable.entries.at(1).recommended);
        QCOMPARE(stable.latestStable()->build, QStringLiteral("1.10.2"));
        QVERIFY(stable.notes.join(' ').contains(QStringLiteral("release")));

        const auto old = loadLoaderCatalog(
            LoaderKind::LiteLoader, QStringLiteral("1.7.10"), real.net.catalogFetch(),
            CatalogCache{cache.path()});
        QVERIFY2(old.loaded, qPrintable(old.error));
        QCOMPARE(old.entries.size(), 5);  // 1.7.10_00.._04；latest 是同一内容的别名
        QCOMPARE(old.entries.first().build, QStringLiteral("1.7.10_04"));
        QVERIFY(old.entries.first().stable);
        QVERIFY(old.entries.first().recommended);
        QVERIFY(old.entry(QStringLiteral("1.7.10_00")));
        QVERIFY(old.entry(QStringLiteral("1.7.10_03")));
        QVERIFY(old.notes.join(' ').contains(QStringLiteral("最新构建")));
    }

    void catalogExplainsUnsupportedVersionAndBothSourcesUnavailable()
    {
        RealMetadata real;
        QTemporaryDir cache;
        // 发布方清单没有 1.20.1：保留玩家选择并说明没有匹配发行版，LiteLoader 只到 1.12.2。
        const auto unsupported = loadLoaderCatalog(
            LoaderKind::LiteLoader, QStringLiteral("1.20.1"), real.net.catalogFetch(),
            CatalogCache{cache.path()});
        QVERIFY(!unsupported.loaded);
        QVERIFY(unsupported.entries.isEmpty());
        QVERIFY2(unsupported.error.contains(QStringLiteral("没有适用于 Minecraft 1.20.1")),
                 qPrintable(unsupported.error));
        QVERIFY(unsupported.error.contains(QStringLiteral("1.12.2")));

        // 官方清单与镜像都失败且没有缓存：给出两个来源各自的原因。
        QTemporaryDir emptyCache;
        const auto failed = loadLoaderCatalog(
            LoaderKind::LiteLoader, QStringLiteral("1.12.2"),
            [](const QUrl &, QByteArray *, QString *error) {
                *error = QStringLiteral("HTTP 500");
                return false;
            },
            CatalogCache{emptyCache.path()});
        QVERIFY(!failed.loaded);
        QVERIFY2(failed.error.contains(QStringLiteral("无法获取 LiteLoader 发行清单")),
                 qPrintable(failed.error));
        QVERIFY(failed.error.contains(QStringLiteral("BMCLAPI 镜像")));
        QVERIFY(failed.error.contains(QStringLiteral("HTTP 500")));
    }

    void catalogFallsBackToCacheAfterMirrorStopsWorking()
    {
        QTemporaryDir cache;
        RealMetadata online;
        const auto first = loadLoaderCatalog(
            LoaderKind::LiteLoader, QStringLiteral("1.10.2"), online.net.catalogFetch(),
            CatalogCache{cache.path()});
        QVERIFY2(first.loaded, qPrintable(first.error));
        QVERIFY(!first.fromCache);
        FakeNet offline;
        const auto cached = loadLoaderCatalog(
            LoaderKind::LiteLoader, QStringLiteral("1.10.2"), offline.catalogFetch(),
            CatalogCache{cache.path()});
        QVERIFY2(cached.loaded, qPrintable(cached.error));
        QVERIFY(cached.fromCache);
        QCOMPARE(cached.entries.size(), 2);
        QCOMPARE(cached.latestStable()->build, QStringLiteral("1.10.2"));
        QVERIFY(cached.notes.join(' ').contains(QStringLiteral("缓存")));
    }

    void realMetadataBuildsLaunchwrapperPlan()
    {
        // 真实 1.12.2 元数据：launchwrapper 1.12 + asm-all 5.2 + tweak 类；
        // 发布方清单只给 32 位 MD5，依赖库通过官方 Maven 的 .sha1 取得 SHA1。
        RealMetadata real;
        QTemporaryDir game;
        QTemporaryDir cache;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        const auto ok = buildLoaderPlan(
            LoaderSelection{LoaderKind::LiteLoader, QStringLiteral("1.12.2-SNAPSHOT")},
            real.base, real.net.catalogFetch(), CatalogCache{cache.path()}, game.path(), {},
            &plan, &build, &error);
        QVERIFY2(ok, qPrintable(error));
        QVERIFY(build.valid());
        QCOMPARE(build.kind, LoaderKind::LiteLoader);
        QCOMPARE(build.fullId, QStringLiteral("liteloader-1.12.2-SNAPSHOT"));
        QCOMPARE(build.build, QStringLiteral("1.12.2-SNAPSHOT"));
        QCOMPARE(build.gameVersion, QStringLiteral("1.12.2"));
        QCOMPARE(build.requiredJavaMajor, 8);
        QCOMPARE(build.versionDirectory, game.path() + "/versions/liteloader-1.12.2-SNAPSHOT");
        QVERIFY(build.layerBody == QJsonDocument(build.layer).toJson(QJsonDocument::Indented));

        const auto base = QJsonDocument::fromJson(fixture("1.12.2.json")).object();
        QCOMPARE(build.layer.value(QStringLiteral("id")).toString(),
                 QStringLiteral("liteloader-1.12.2-SNAPSHOT"));
        QCOMPARE(build.layer.value(QStringLiteral("inheritsFrom")).toString(),
                 QStringLiteral("1.12.2"));
        QCOMPARE(build.layer.value(QStringLiteral("mainClass")).toString(),
                 QStringLiteral("net.minecraft.launchwrapper.Launch"));
        QCOMPARE(build.layer.value(QStringLiteral("minecraftArguments")).toString(),
                 base.value(QStringLiteral("minecraftArguments")).toString()
                     + QStringLiteral(" --tweakClass ") + kTweak);
        QCOMPARE(build.layer.value(QStringLiteral("type")).toString(),
                 QStringLiteral("snapshot"));
        QCOMPARE(build.layer.value(QStringLiteral("time")).toString(),
                 QStringLiteral("2017-11-28T14:44:31Z"));
        QCOMPARE(build.layer.value(QStringLiteral("releaseTime")).toString(),
                 QStringLiteral("2017-11-28T14:44:31Z"));
        QCOMPARE(build.layer.value(QStringLiteral("libraries")).toArray().size(), 3);
        QCOMPARE(build.layer.value(QStringLiteral("libraries")).toArray().at(0).toObject()
                     .value(QStringLiteral("name")).toString(),
                 QStringLiteral("net.minecraft:launchwrapper:1.12"));
        QCOMPARE(build.layer.value(QStringLiteral("libraries")).toArray().at(1).toObject()
                     .value(QStringLiteral("name")).toString(),
                 QStringLiteral("org.ow2.asm:asm-all:5.2"));
        QCOMPARE(build.layer.value(QStringLiteral("libraries")).toArray().at(2).toObject()
                     .value(QStringLiteral("name")).toString(),
                 QStringLiteral("com.mumfrey:liteloader:1.12.2-SNAPSHOT"));

        // 清单：2 个依赖 + 1 个加载器 jar + 1 个本地层描述；大小未声明。
        QCOMPARE(build.files.size(), 3);
        const auto *dependencies = plan.category(QStringLiteral("LiteLoader 依赖库"));
        QVERIFY(dependencies);
        QCOMPARE(dependencies->count, 2);
        const auto *loader = plan.category(QStringLiteral("LiteLoader 加载器"));
        QVERIFY(loader);
        QCOMPARE(loader->count, 1);
        const auto *layer = plan.category(QStringLiteral("加载器描述"));
        QVERIFY(layer);
        QCOMPARE(layer->count, 1);
        QCOMPARE(plan.unknownSizes, 3);
        QVERIFY(plan.notes.join(' ').contains(QStringLiteral("未声明大小")));

        const auto itemFor = [&](const QString &label) {
            for (const auto &item : build.files) {
                if (item.label == label) return item;
            }
            return DownloadItem{};
        };
        const auto launchwrapper = itemFor(QStringLiteral("net.minecraft:launchwrapper:1.12"));
        QCOMPARE(launchwrapper.sha1,
                 QStringLiteral("111e7bea9c968cdb3d06ef4632bf7ff0824d0f36"));
        QCOMPARE(launchwrapper.md5, QString());
        QCOMPARE(launchwrapper.size, -1);
        QCOMPARE(launchwrapper.category, QStringLiteral("LiteLoader 依赖库"));
        QCOMPARE(launchwrapper.url.toString(), kLaunchwrapperUrl);
        QCOMPARE(launchwrapper.relativePath,
                 QStringLiteral("libraries/net/minecraft/launchwrapper/1.12/launchwrapper-1.12.jar"));
        const auto asmItem = itemFor(QStringLiteral("org.ow2.asm:asm-all:5.2"));
        QCOMPARE(asmItem.sha1, QStringLiteral("2ea49e08b876bbd33e0a7ce75c8f371d29e1f10a"));
        QCOMPARE(asmItem.url.toString(), kAsm52Url);
        QCOMPARE(asmItem.relativePath,
                 QStringLiteral("libraries/org/ow2/asm/asm-all/5.2/asm-all-5.2.jar"));
        const auto jar = itemFor(QStringLiteral("liteloader-1.12.2-SNAPSHOT.jar"));
        QCOMPARE(jar.md5, QStringLiteral("1420785ecbfed5aff4a586c5c9dd97eb"));
        QCOMPARE(jar.sha1, QString());
        QCOMPARE(jar.category, QStringLiteral("LiteLoader 加载器"));
        QCOMPARE(jar.url.toString(),
                 QStringLiteral("https://dl.liteloader.com/versions/com/mumfrey/liteloader/"
                                "1.12.2-SNAPSHOT/liteloader-1.12.2-SNAPSHOT.jar"));
        QCOMPARE(jar.relativePath,
                 QStringLiteral("libraries/com/mumfrey/liteloader/1.12.2-SNAPSHOT/"
                                "liteloader-1.12.2-SNAPSHOT.jar"));

        // 说明面向玩家：launchwrapper/tweak/Java、来源与缺项边界都要写明。
        const auto joined = build.notes.join(QStringLiteral(" "));
        QVERIFY(joined.contains(QStringLiteral("launchwrapper")));
        QVERIFY(joined.contains(kTweak));
        QVERIFY(joined.contains(QStringLiteral("Java 8")));
        QVERIFY(joined.contains(QStringLiteral("BMCLAPI")));
        QVERIFY(joined.contains(QStringLiteral("1.12.2")));
        QVERIFY(joined.contains(QStringLiteral("1.10.2")));
        QVERIFY(plan.notes.join(' ').contains(QStringLiteral("发布方 versions.json")));
        // 依赖 .sha1 与版本描述取数都走官方编辑；不向 BMCLAPI 请求 .sha1。
        QVERIFY(real.net.requested.join(' ').contains(kLaunchwrapperUrl + QStringLiteral(".sha1")));
        QVERIFY(real.net.requested.join(' ').contains(kAsm52Url + QStringLiteral(".sha1")));
    }

    void stable1102IsDefaultAndSnapshotHistoryIsExplained()
    {
        RealMetadata real(QStringLiteral("1.10.2"));
        QTemporaryDir game;
        QTemporaryDir cache;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        // 不指定构建：有稳定版时选最新稳定版 1.10.2，而不是快照。
        QVERIFY2(buildLoaderPlan(LoaderSelection{LoaderKind::LiteLoader, {}}, real.base,
                                 real.net.catalogFetch(), CatalogCache{cache.path()}, game.path(),
                                 {}, &plan, &build, &error),
                 qPrintable(error));
        QCOMPARE(build.build, QStringLiteral("1.10.2"));
        QCOMPARE(build.fullId, QStringLiteral("liteloader-1.10.2"));
        QVERIFY(build.layer.value(QStringLiteral("type")).toString() == QStringLiteral("release"));
        QCOMPARE(build.layer.value(QStringLiteral("time")).toString(),
                 QStringLiteral("2016-11-18T12:52:50Z"));
        const auto base = QJsonDocument::fromJson(fixture("1.10.2.json")).object();
        QCOMPARE(build.layer.value(QStringLiteral("minecraftArguments")).toString(),
                 base.value(QStringLiteral("minecraftArguments")).toString()
                     + QStringLiteral(" --tweakClass ") + kTweak);
        const auto jar = [&] {
            for (const auto &item : build.files) {
                if (item.category == QStringLiteral("LiteLoader 加载器")) return item;
            }
            return DownloadItem{};
        }();
        QCOMPARE(jar.md5, QStringLiteral("8a7c21f32d77ee08b393dd3921ced8eb"));
        QCOMPARE(jar.url.toString(),
                 QStringLiteral("https://dl.liteloader.com/versions/com/mumfrey/liteloader/"
                                "1.10.2/liteloader-1.10.2.jar"));
        QCOMPARE(jar.relativePath,
                 QStringLiteral("libraries/com/mumfrey/liteloader/1.10.2/liteloader-1.10.2.jar"));
        QVERIFY(build.notes.join(' ').contains(QStringLiteral("1.12.2")));
        const auto asmItem = [&] {
            for (const auto &item : build.files) {
                if (item.label == QStringLiteral("org.ow2.asm:asm-all:5.0.3")) return item;
            }
            return DownloadItem{};
        }();
        QCOMPARE(asmItem.sha1, QStringLiteral("4333508b8dd8ee72aa4e39afa713b3a74579b773"));

        // 显式选择 1.10.2 的快照：仍按玩家选择生成，但说明镜像只保存最新稳定版，
        // 下载会报告缺项；不悄悄改回 1.10.2。
        InstallPlan snapshotPlan;
        LoaderBuild snapshotBuild;
        QString snapshotError;
        QVERIFY2(buildLoaderPlan(
                     LoaderSelection{LoaderKind::LiteLoader, QStringLiteral("1.10.2-SNAPSHOT")},
                     real.base, real.net.catalogFetch(), CatalogCache{cache.path()}, game.path(),
                     {}, &snapshotPlan, &snapshotBuild, &snapshotError),
                 qPrintable(snapshotError));
        QCOMPARE(snapshotBuild.build, QStringLiteral("1.10.2-SNAPSHOT"));
        QCOMPARE(snapshotBuild.fullId, QStringLiteral("liteloader-1.10.2-SNAPSHOT"));
        const auto snapshotJar = [&] {
            for (const auto &item : snapshotBuild.files) {
                if (item.category == QStringLiteral("LiteLoader 加载器")) return item;
            }
            return DownloadItem{};
        }();
        QCOMPARE(snapshotJar.md5, QStringLiteral("1cdd72f7232e45551f16cc8ffd27ccf3"));
        QCOMPARE(snapshotJar.url.toString(),
                 QStringLiteral("https://dl.liteloader.com/versions/com/mumfrey/liteloader/"
                                "1.10.2-SNAPSHOT/liteloader-1.10.2-SNAPSHOT.jar"));
        const auto snapshotNotes = snapshotBuild.notes.join(QStringLiteral(" "));
        QVERIFY(snapshotNotes.contains(QStringLiteral("不是该游戏版本的最新构建")));
        QVERIFY(snapshotNotes.contains(QStringLiteral("1.10.2")));
    }

    void unsupportedOrUnknownBuildAndBadMetadataAreRejected()
    {
        // 没有匹配构建：保留理由，不悄悄改选别的构建。
        RealMetadata real;
        QTemporaryDir game;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::LiteLoader, QStringLiteral("9.9.9")},
                                 real.base, real.net.catalogFetch(), {}, game.path(), {}, &plan,
                                 &build, &error));
        QVERIFY2(error.contains(QStringLiteral("9.9.9")), qPrintable(error));
        QVERIFY(error.contains(QStringLiteral("1.12.2-SNAPSHOT")));
        QVERIFY(!build.valid());

        // 游戏版本本身不在清单里。
        CatalogVersion modern = real.base;
        modern.id = QStringLiteral("1.20.1");
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::LiteLoader, {}}, modern,
                                 real.net.catalogFetch(), {}, game.path(), {}, &plan, &build,
                                 &error));
        QVERIFY2(error.contains(QStringLiteral("没有适用于 Minecraft 1.20.1")), qPrintable(error));

        // 元数据缺 launchwrapper：不能生成无法启动的 launchwrapper 层。
        QTemporaryDir cache;
        // 所有构建条目都要改掉，避免按 md5 键选中旧条目。
        RealMetadata missingWrapper;
        auto wrapperRoot = QJsonDocument::fromJson(fixture("versions.json")).object();
        {
            auto wv = wrapperRoot.value(QStringLiteral("versions")).toObject();
            auto we = wv.value(QStringLiteral("1.12.2")).toObject();
            auto ws = we.value(QStringLiteral("snapshots")).toObject();
            auto wb = ws.value(QStringLiteral("com.mumfrey:liteloader")).toObject();
            for (auto it = wb.begin(); it != wb.end(); ++it) {
                auto object = it.value().toObject();
                object.insert(QStringLiteral("libraries"), QJsonArray{});
                it.value() = object;
            }
            ws.insert(QStringLiteral("com.mumfrey:liteloader"), wb);
            we.insert(QStringLiteral("snapshots"), ws);
            wv.insert(QStringLiteral("1.12.2"), we);
            wrapperRoot.insert(QStringLiteral("versions"), wv);
        }
        missingWrapper.net.bodies.insert(
            kMirrorManifest, QJsonDocument(wrapperRoot).toJson(QJsonDocument::Compact));
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::LiteLoader, {}}, real.base,
                                 missingWrapper.net.catalogFetch(), CatalogCache{cache.path()},
                                 game.path(), {}, &plan, &build, &error));
        QVERIFY2(error.contains(QStringLiteral("launchwrapper")), qPrintable(error));

        // tweak 类不是 LiteLoader 发布方的类：拒绝，避免把任意类当启动器。
        RealMetadata badTweak;
        auto tweakRoot = QJsonDocument::fromJson(fixture("versions.json")).object();
        {
            auto tv = tweakRoot.value(QStringLiteral("versions")).toObject();
            auto te = tv.value(QStringLiteral("1.12.2")).toObject();
            auto ts = te.value(QStringLiteral("snapshots")).toObject();
            auto tb = ts.value(QStringLiteral("com.mumfrey:liteloader")).toObject();
            for (auto it = tb.begin(); it != tb.end(); ++it) {
                auto object = it.value().toObject();
                object.insert(QStringLiteral("tweakClass"), QStringLiteral("java.lang.Runtime"));
                it.value() = object;
            }
            ts.insert(QStringLiteral("com.mumfrey:liteloader"), tb);
            te.insert(QStringLiteral("snapshots"), ts);
            tv.insert(QStringLiteral("1.12.2"), te);
            tweakRoot.insert(QStringLiteral("versions"), tv);
        }
        // 校验在解析阶段就拒绝不是 com.mumfrey.liteloader.* 的 tweak 类。
        badTweak.net.bodies.insert(kMirrorManifest,
                                   QJsonDocument(tweakRoot).toJson(QJsonDocument::Compact));
        const auto badCatalog = loadLoaderCatalog(
            LoaderKind::LiteLoader, QStringLiteral("1.12.2"), badTweak.net.catalogFetch(), {});
        QVERIFY(!badCatalog.loaded);
        QVERIFY2(badCatalog.error.contains(QStringLiteral("构建信息无效")),
                 qPrintable(badCatalog.error));

        // 依赖库 .sha1 取不到：构建解析失败，不把未校验的依赖放进游戏。
        RealMetadata noSidecar;
        noSidecar.net.bodies.remove(kAsm52Url + QStringLiteral(".sha1"));
        noSidecar.net.bodies.remove(
            sourceUrl(QUrl(kAsm52Url), DownloadSource::BmclApi).toString()
            + QStringLiteral(".sha1"));
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::LiteLoader, {}}, real.base,
                                 noSidecar.net.catalogFetch(), {}, game.path(), {}, &plan,
                                 &build, &error));
        QVERIFY2(error.contains(QStringLiteral("SHA1")), qPrintable(error));
        QVERIFY(error.contains(QStringLiteral("org.ow2.asm:asm-all:5.2")));
    }

    void nonLegacyBaseVersionIsRejected()
    {
        // 现代版本（arguments.game）没有 minecraftArguments：不生成损坏的旧格式层。
        RealMetadata real;
        QTemporaryDir game;
        auto base = QJsonDocument::fromJson(fixture("1.12.2.json")).object();
        base.remove(QStringLiteral("minecraftArguments"));
        base.insert(QStringLiteral("arguments"),
                    QJsonObject{{QStringLiteral("game"), QJsonArray{QStringLiteral("--version")}},
                                {QStringLiteral("jvm"), QJsonArray{QStringLiteral("-cp")}}});
        const auto body = QJsonDocument(base).toJson();
        real.net.bodies.insert(real.base.url.toString(), body);
        real.base.sha1 = QString::fromLatin1(digest(body));
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::LiteLoader, {}}, real.base,
                                 real.net.catalogFetch(), {}, game.path(), {}, &plan, &build,
                                 &error));
        QVERIFY2(error.contains(QStringLiteral("旧版启动参数")), qPrintable(error));
        QVERIFY(!build.valid());

        // 原版参数里已有 --tweakClass 时拒绝叠加。
        RealMetadata duplicate;
        auto base2 = QJsonDocument::fromJson(fixture("1.12.2.json")).object();
        base2.insert(QStringLiteral("minecraftArguments"),
                     base2.value(QStringLiteral("minecraftArguments")).toString()
                         + QStringLiteral(" --tweakClass other.Tweaker"));
        const auto duplicateBody = QJsonDocument(base2).toJson();
        duplicate.net.bodies.insert(duplicate.base.url.toString(), duplicateBody);
        duplicate.base.sha1 = QString::fromLatin1(digest(duplicateBody));
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::LiteLoader, {}}, duplicate.base,
                                 duplicate.net.catalogFetch(), {}, game.path(), {}, &plan,
                                 &build, &error));
        QVERIFY2(error.contains(QStringLiteral("--tweakClass")), qPrintable(error));
    }

    void bmclapiMirrorMapsLiteLoaderAndDependencies()
    {
        // 文档映射：dl.liteloader.com 的 versions/ 树与 repo.liteloader.com 都映射到
        // BMCLAPI 的 /maven/；Maven Central 的路径同样镜像到 /maven/。
        const QUrl jar(QStringLiteral(
            "https://dl.liteloader.com/versions/com/mumfrey/liteloader/1.7.10/liteloader-1.7.10.jar"));
        QCOMPARE(sourceUrl(jar, DownloadSource::BmclApi).toString(),
                 QStringLiteral("https://bmclapi2.bangbang93.com/maven/com/mumfrey/liteloader/"
                                "1.7.10/liteloader-1.7.10.jar"));
        QCOMPARE(sourceUrl(QUrl(kOfficialManifest), DownloadSource::BmclApi), QUrl(kMirrorManifest));
        QCOMPARE(sourceUrl(QUrl(kAsm52Url), DownloadSource::BmclApi).toString(),
                 QStringLiteral("https://bmclapi2.bangbang93.com/maven/org/ow2/asm/asm-all/5.2/"
                                "asm-all-5.2.jar"));
        // 官方源不改写。
        QCOMPARE(sourceUrl(jar, DownloadSource::Official), jar);

        QVERIFY(sourceProvidesCategory(DownloadSource::Official,
                                       QStringLiteral("LiteLoader 加载器")));
        QVERIFY(sourceProvidesCategory(DownloadSource::BmclApi,
                                       QStringLiteral("LiteLoader 加载器")));
        QVERIFY(sourceProvidesCategory(DownloadSource::BmclApi,
                                       QStringLiteral("LiteLoader 依赖库")));

        // 自动模式下先请求官方地址，校验标识（MD5）已知，失败后才换到 BMCLAPI。
        const auto targets = downloadTargets(jar, DownloadSource::Official,
                                             QStringLiteral("LiteLoader 加载器"));
        QCOMPARE(targets.size(), 2);
        QCOMPARE(targets.at(0).source, DownloadSource::Official);
        QCOMPARE(targets.at(0).url, jar);
        QCOMPARE(targets.at(1).source, DownloadSource::BmclApi);
        QCOMPARE(targets.at(1).url.toString(),
                 QStringLiteral("https://bmclapi2.bangbang93.com/maven/com/mumfrey/liteloader/"
                                "1.7.10/liteloader-1.7.10.jar"));
    }

    void installsLiteLoaderOnLegacyVanillaAndReusesEverything()
    {
        LiteInstallSample sample;
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
        QVERIFY(result.loaderInstalled);
        QCOMPARE(result.loaderBuild.fullId, QStringLiteral("liteloader-1.12.2-SNAPSHOT"));
        QCOMPARE(result.loaderBuild.build, QStringLiteral("1.12.2-SNAPSHOT"));
        const auto profile = sample.gameRoot + "/versions/liteloader-1.12.2-SNAPSHOT";
        QCOMPARE(result.versionDirectory, profile);
        QVERIFY(QFileInfo(profile + "/liteloader-1.12.2-SNAPSHOT.json").isFile());
        QVERIFY(QFileInfo(sample.gameRoot + "/versions/1.12.2/1.12.2.json").isFile());
        QVERIFY(QFileInfo(sample.gameRoot + "/versions/1.12.2/1.12.2.jar").isFile());
        QVERIFY(QFileInfo(sample.gameRoot
                          + "/libraries/net/minecraft/launchwrapper/1.12/launchwrapper-1.12.jar")
                    .isFile());
        QVERIFY(QFileInfo(sample.gameRoot
                          + "/libraries/org/ow2/asm/asm-all/5.2/asm-all-5.2.jar")
                    .isFile());
        const auto installedJar = sample.gameRoot
            + "/libraries/com/mumfrey/liteloader/1.12.2-SNAPSHOT/liteloader-1.12.2-SNAPSHOT.jar";
        QVERIFY(QFileInfo(installedJar).isFile());
        QFile jarFile(installedJar);
        QVERIFY(jarFile.open(QIODevice::ReadOnly));
        QCOMPARE(jarFile.readAll(), sample.patch.liteloaderJar);

        QCOMPARE(result.plan.files.size(), 5);
        QCOMPARE(result.loaderFiles, 4);  // 2 个依赖 + 1 个 jar + 1 个本地写入的层描述
        QCOMPARE(result.files, 9);
        // 原版版本描述与资源索引在下载前已写入并通过校验（复用 2）；其余 7 项下载
        // （原版 3 + 依赖 2 + 加载器 jar 1 + 本地层描述 1），其中 jar 由 BMCLAPI 提供。
        QCOMPARE(result.downloaded, 7);
        QCOMPARE(result.reused, 2);
        QCOMPARE(result.switched, 1);  // 只有 LiteLoader jar 从官方源换到了 BMCLAPI
        QCOMPARE(result.downloadedBmclapi, 1);
        QCOMPARE(result.downloadedOfficial, 5);
        QVERIFY(result.sourceSummary.contains(QStringLiteral("BMCLAPI 1 个")));
        QVERIFY(result.sourceSummary.contains(QStringLiteral("1 个文件已换源")));
        QVERIFY(result.notes.join(' ').contains(QStringLiteral("由启动器写入")));
        QVERIFY(result.notes.join(' ').contains(QStringLiteral("LiteLoader 1.12.2-SNAPSHOT")));
        QVERIFY(result.notes.join(' ').contains(QStringLiteral("BMCLAPI 镜像")));
        QVERIFY(result.notes.join(' ').contains(QStringLiteral("launchwrapper")));
        // 实际请求：LiteLoader jar 只请求了官方地址与 BMCLAPI 镜像；.sha1 走官方仓库。
        QVERIFY(sample.net.requested.contains(
            kPublisherRoot
            + QStringLiteral("com/mumfrey/liteloader/1.12.2-SNAPSHOT/liteloader-1.12.2-SNAPSHOT.jar")));
        QVERIFY(sample.net.requested.contains(
            kMirrorRoot
            + QStringLiteral("com/mumfrey/liteloader/1.12.2-SNAPSHOT/liteloader-1.12.2-SNAPSHOT.jar")));
        for (const auto &url : sample.net.requested) {
            QVERIFY2(url.startsWith(QStringLiteral("https://")), qPrintable(url));
        }

        // 层描述保留继承、launchwrapper 主类与 tweak 参数；原版版本描述没有被改写。
        QFile layer(profile + "/liteloader-1.12.2-SNAPSHOT.json");
        QVERIFY(layer.open(QIODevice::ReadOnly));
        const auto layerObject = QJsonDocument::fromJson(layer.readAll()).object();
        QCOMPARE(layerObject.value(QStringLiteral("id")).toString(),
                 QStringLiteral("liteloader-1.12.2-SNAPSHOT"));
        QCOMPARE(layerObject.value(QStringLiteral("inheritsFrom")).toString(),
                 QStringLiteral("1.12.2"));
        QCOMPARE(layerObject.value(QStringLiteral("mainClass")).toString(),
                 QStringLiteral("net.minecraft.launchwrapper.Launch"));
        QVERIFY(layerObject.value(QStringLiteral("minecraftArguments")).toString()
                    .endsWith(QStringLiteral(" --tweakClass ") + kTweak));
        // 第二次安装全部复用，仍使用玩家选定的 LiteLoader 快照。
        const auto second = run(sample.request());
        QVERIFY2(second.ok, qPrintable(second.error));
        QCOMPARE(second.downloaded, 0);
        QCOMPARE(second.reused, second.files);
        QVERIFY(second.loaderInstalled);
        QCOMPARE(second.loaderBuild.build, QStringLiteral("1.12.2-SNAPSHOT"));
        QCOMPARE(second.versionDirectory, profile);
    }

    void failedOrCorruptLiteLoaderDownloadKeepsVanillaUsable()
    {
        // 镜像也取不到：原版文件已安装，但 LiteLoader 未就绪，不写成加载器成功，
        // 也不留下可被当成已安装的层描述；原版版本目录保持可用。
        LiteInstallSample sample;
        const auto mirrorJar = kMirrorRoot
            + QStringLiteral("com/mumfrey/liteloader/1.12.2-SNAPSHOT/liteloader-1.12.2-SNAPSHOT.jar");
        sample.net.failed << mirrorJar;
        const auto result = run(sample.request());
        QVERIFY(!result.ok);
        QVERIFY(!result.loaderInstalled);
        QVERIFY2(result.error.contains(QStringLiteral("原版游戏文件已安装")),
                 qPrintable(result.error));
        QVERIFY(result.error.contains(QStringLiteral("LiteLoader")));
        QVERIFY(result.error.contains(QStringLiteral("未就绪")));
        QVERIFY(!result.failures.isEmpty());
        QCOMPARE(result.versionDirectory, sample.gameRoot + "/versions/1.12.2");
        QVERIFY(QFileInfo(sample.gameRoot + "/versions/1.12.2/1.12.2.jar").isFile());
        QVERIFY(!QFileInfo::exists(sample.gameRoot
                                   + "/versions/liteloader-1.12.2-SNAPSHOT/"
                                     "liteloader-1.12.2-SNAPSHOT.json"));
        QVERIFY(!QFileInfo::exists(sample.gameRoot
                                   + "/libraries/com/mumfrey/liteloader/1.12.2-SNAPSHOT/"
                                     "liteloader-1.12.2-SNAPSHOT.jar"));

        // 恢复后重试：原版文件继续复用，只补 LiteLoader 的文件。
        sample.net.failed.clear();
        const auto retry = run(sample.request());
        QVERIFY2(retry.ok, qPrintable(retry.error));
        QVERIFY(retry.loaderInstalled);
        QCOMPARE(retry.versionDirectory, sample.gameRoot + "/versions/liteloader-1.12.2-SNAPSHOT");
        QVERIFY(retry.downloaded < retry.files);

        // MD5 与发布方清单不符：下载引擎拒绝发布，不留下损坏的 jar 或层描述。
        LiteInstallSample corrupt;
        corrupt.net.bodies.insert(mirrorJar, QByteArrayLiteral("not the published liteloader jar"));
        const auto mismatch = run(corrupt.request());
        QVERIFY(!mismatch.ok);
        QVERIFY(!mismatch.loaderInstalled);
        QVERIFY2(mismatch.error.contains(QStringLiteral("MD5")), qPrintable(mismatch.error));
        QVERIFY(!QFileInfo::exists(corrupt.gameRoot
                                   + "/libraries/com/mumfrey/liteloader/1.12.2-SNAPSHOT/"
                                     "liteloader-1.12.2-SNAPSHOT.jar"));
        QVERIFY(!QFileInfo::exists(corrupt.gameRoot
                                   + "/versions/liteloader-1.12.2-SNAPSHOT/"
                                     "liteloader-1.12.2-SNAPSHOT.json"));
    }

    // 加载器失败时，已发生的换源数量与来源摘要也要进入 InstallResult 与说明，
    // 不能只保留基础下载阶段的旧摘要。
    void loaderFailureReportsSwitchedSourceInResultAndSummary()
    {
        LiteInstallSample sample;
        const auto mirrorLaunchwrapper =
            sourceUrl(QUrl(kLaunchwrapperUrl), DownloadSource::BmclApi).toString();
        sample.net.failed << kLaunchwrapperUrl << mirrorLaunchwrapper;
        const auto result = run(sample.request());
        QVERIFY(!result.ok);
        QVERIFY(!result.loaderInstalled);
        QCOMPARE(result.switched, 1);
        QCOMPARE(result.downloadedBmclapi, 1);
        QVERIFY2(result.sourceSummary.contains(QStringLiteral("BMCLAPI 1 个")),
                 qPrintable(result.sourceSummary));
        QVERIFY2(result.sourceSummary.contains(QStringLiteral("1 个文件已换源")),
                 qPrintable(result.sourceSummary));
        QVERIFY2(result.notes.join(QStringLiteral("\n"))
                     .contains(QStringLiteral("实际来源：") + result.sourceSummary),
                 qPrintable(result.notes.join(QStringLiteral("\n"))));
        QVERIFY(!QFileInfo::exists(sample.gameRoot
                                   + "/versions/liteloader-1.12.2-SNAPSHOT/"
                                     "liteloader-1.12.2-SNAPSHOT.json"));
    }

    void resolvesLayeredMetadataAndDetectsLiteLoader()
    {
        LiteInstallSample sample;
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error));
        mcmeta::LayeredVersion layered;
        QString error;
        QVERIFY2(mcmeta::resolveVersion(result.versionDirectory, &layered, &error),
                 qPrintable(error));
        QVERIFY(layered.valid());
        QVERIFY(layered.layered);
        QCOMPARE(layered.baseId, QStringLiteral("1.12.2"));
        QCOMPARE(layered.loaderName, QStringLiteral("LiteLoader"));
        QCOMPARE(layered.loaderVersion, QStringLiteral("1.12.2-SNAPSHOT"));
        QCOMPARE(layered.data.value(QStringLiteral("id")).toString(),
                 QStringLiteral("liteloader-1.12.2-SNAPSHOT"));
        QCOMPARE(layered.data.value(QStringLiteral("mainClass")).toString(),
                 QStringLiteral("net.minecraft.launchwrapper.Launch"));
        QVERIFY(layered.data.value(QStringLiteral("minecraftArguments")).toString()
                    .contains(QStringLiteral("--tweakClass ") + kTweak));
        // 继承合并后保留原版的资源索引与 Java 声明，并追加加载器依赖。
        QVERIFY(layered.data.value(QStringLiteral("javaVersion")).toObject()
                    .value(QStringLiteral("majorVersion")).toInt() == 8);
        QCOMPARE(layered.data.value(QStringLiteral("libraries")).toArray().size(), 4);
    }

    void readinessReportsLiteLoaderAndMissingLoaderJar()
    {
        LiteInstallSample sample;
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error));
        const auto java = makeJava(sample.temp);
        auto future = checkLocalGame(result.versionDirectory, java);
        future.waitForFinished();
        const auto report = future.result();
        QVERIFY2(report.ready(), qPrintable(report.issues.join('\n')));
        QCOMPARE(report.version, QStringLiteral("1.12.2"));
        QCOMPARE(report.loaderName, QStringLiteral("LiteLoader"));
        QCOMPARE(report.loaderVersion, QStringLiteral("1.12.2-SNAPSHOT"));
        QCOMPARE(report.loaderProfile, QStringLiteral("liteloader-1.12.2-SNAPSHOT"));
        QCOMPARE(report.baseVersionDirectory, sample.gameRoot + "/versions/1.12.2");
        QVERIFY(report.notes.join(' ').contains(
            QStringLiteral("安装包含 LiteLoader 1.12.2-SNAPSHOT")));
        QVERIFY(report.notes.join(' ').contains(QStringLiteral("旧版启动参数")));

        QFile::remove(sample.gameRoot
                      + "/libraries/com/mumfrey/liteloader/1.12.2-SNAPSHOT/"
                        "liteloader-1.12.2-SNAPSHOT.jar");
        auto broken = checkLocalGame(result.versionDirectory, java);
        broken.waitForFinished();
        const auto brokenReport = broken.result();
        QVERIFY(!brokenReport.ready());
        QVERIFY2(brokenReport.issues.join(' ').contains(QStringLiteral("liteloader")),
                 qPrintable(brokenReport.issues.join('\n')));
    }

    void launchUsesLaunchwrapperMainClassTweakAndJava8()
    {
        LiteInstallSample sample;
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error));
        const auto capture = sample.temp.filePath("capture");
        const auto java = makeJava(sample.temp, capture);
        GameLauncher launcher;
        QSignalSpy phases(&launcher, &GameLauncher::phaseChanged);
        launcher.start({result.versionDirectory, java, QStringLiteral("Tester"),
                        sample.temp.filePath("instance")});
        for (int attempt = 0; attempt < 100 && phases.count() == 0; ++attempt)
            QTest::qWait(50);
        QVERIFY2(!phases.isEmpty(), "启动器没有给出阶段变化");
        const auto command = launcher.commandLine();
        QVERIFY2(command.contains(QStringLiteral("net.minecraft.launchwrapper.Launch")),
                 qPrintable(command));
        QVERIFY2(command.contains(QStringLiteral("launchwrapper-1.12.jar")), qPrintable(command));
        QVERIFY2(command.contains(QStringLiteral("asm-all-5.2.jar")), qPrintable(command));
        QVERIFY2(command.contains(QStringLiteral("liteloader-1.12.2-SNAPSHOT.jar")),
                 qPrintable(command));
        QVERIFY2(command.contains(QStringLiteral("1.12.2.jar")), qPrintable(command));
        QVERIFY2(command.contains(QStringLiteral("-Djava.library.path=")), qPrintable(command));
        QVERIFY2(command.contains(QStringLiteral("--tweakClass")), qPrintable(command));
        QVERIFY2(command.contains(kTweak), qPrintable(command));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(capture + "/args.txt").isFile(), 3000);
        QFile args(capture + "/args.txt");
        QVERIFY(args.open(QIODevice::ReadOnly));
        const auto received = QString::fromUtf8(args.readAll());
        QVERIFY2(received.contains(QStringLiteral("liteloader-1.12.2-SNAPSHOT")),
                 qPrintable(received));
        QVERIFY2(received.contains(kTweak), qPrintable(received));
        QVERIFY2(received.contains(QStringLiteral("--gameDir")), qPrintable(received));
        launcher.stop();
    }

    void previewSeparatesLiteLoaderFromModsAndBlocksWhenUnavailable()
    {
        LiteInstallSample sample;
        auto future = previewVersion(sample.vanilla.version, sample.net.catalogFetch(),
                                     CatalogCache{sample.temp.filePath("preview-cache")},
                                     sample.gameRoot, QStringLiteral("liteloader"),
                                     QStringLiteral("1.12.2-SNAPSHOT"), sample.gameRoot);
        future.waitForFinished();
        const auto preview = future.result();
        QVERIFY2(preview.loaded, qPrintable(preview.error));
        QVERIFY(preview.loaderError.isEmpty());
        QCOMPARE(preview.loaderFamily, QStringLiteral("LiteLoader"));
        QCOMPARE(preview.loaderBuild, QStringLiteral("1.12.2-SNAPSHOT"));
        QCOMPARE(preview.loaderFullId, QStringLiteral("liteloader-1.12.2-SNAPSHOT"));
        QCOMPARE(preview.loaderVersionDirectory,
                 sample.gameRoot + "/versions/liteloader-1.12.2-SNAPSHOT");
        QVERIFY(preview.category(QStringLiteral("LiteLoader 加载器")));
        QCOMPARE(preview.category(QStringLiteral("LiteLoader 加载器"))->count, 1);
        QVERIFY(preview.category(QStringLiteral("LiteLoader 依赖库")));
        QCOMPARE(preview.category(QStringLiteral("LiteLoader 依赖库"))->count, 2);
        QVERIFY(preview.category(QStringLiteral("加载器描述")));
        QVERIFY(preview.notes.join(' ').contains(QStringLiteral("LiteLoader 的模组")));
        QVERIFY(preview.notes.join(' ').contains(QStringLiteral("Java 8")));
        QCOMPARE(preview.javaMajor, 8);
        QVERIFY(preview.downloadBytes >= 0);

        // 缺少发布方清单时：说明原因并保留玩家已选构建，预览不写任何文件。
        FakeNet empty;
        empty.bodies = sample.vanilla.net.bodies;
        InstallPlan plan;
        LoaderBuild build;
        QString error;
        QVERIFY(!buildLoaderPlan(
            LoaderSelection{LoaderKind::LiteLoader, QStringLiteral("1.12.2-SNAPSHOT")},
            sample.vanilla.version, empty.catalogFetch(), {}, sample.gameRoot, {}, &plan, &build,
            &error));
        QVERIFY2(error.contains(QStringLiteral("无法获取 LiteLoader 发行清单")), qPrintable(error));
        QVERIFY(!QFileInfo::exists(sample.gameRoot + "/versions/liteloader-1.12.2-SNAPSHOT"));
    }

    void previewExplainsNoLiteLoaderForModernVersion()
    {
        // 现代版本 1.20.1 不在 LiteLoader 发布清单里：预览保留原版并说明没有匹配发行版。
        FakeNet net;
        net.bodies.insert(kMirrorManifest, fixture("versions.json"));
        const auto versionUrl = QStringLiteral("https://piston-meta.mojang.com/v1/packages/v/1.20.1.json");
        const QByteArray versionBody = QByteArrayLiteral(
            "{\"id\":\"1.20.1\",\"type\":\"release\","
            "\"mainClass\":\"net.minecraft.client.main.Main\","
            "\"javaVersion\":{\"majorVersion\":17},\"libraries\":[],"
            "\"downloads\":{},\"assetIndex\":{\"id\":\"5\"}}");
        net.bodies.insert(versionUrl, versionBody);
        CatalogVersion modern;
        modern.id = QStringLiteral("1.20.1");
        modern.type = QStringLiteral("release");
        modern.url = QUrl(versionUrl);
        modern.sha1 = QString::fromLatin1(digest(versionBody));
        QTemporaryDir game;
        auto future = previewVersion(modern, net.catalogFetch(), {}, game.path(),
                                     QStringLiteral("liteloader"), {}, game.path());
        future.waitForFinished();
        const auto preview = future.result();
        QVERIFY(preview.loaded);
        QVERIFY(!preview.loaderError.isEmpty());
        QVERIFY2(preview.loaderError.contains(QStringLiteral("没有适用于 Minecraft 1.20.1")),
                 qPrintable(preview.loaderError));
        QVERIFY(preview.notes.join(' ').contains(QStringLiteral("LiteLoader")));
    }

    // 工单 09：加载器元数据也受锁定来源约束。锁定官方源时官方清单失败不静默改用
    // BMCLAPI 镜像；只有明确授权仅为元数据换源后才请求镜像。锁定 BMCLAPI 时清单
    // 来自镜像且不请求官方源；镜像也缺项时不静默请求官方源。
    void lockedSourcePolicyCoversLiteloaderMetadata()
    {
        FakeNet officialDown;
        officialDown.failed << kOfficialManifest;
        officialDown.bodies.insert(kMirrorManifest, fixture("versions.json"));
        QTemporaryDir temp;
        const auto lockedOfficial = DownloadSourcePolicy::locked(DownloadSource::Official);
        bool gated = false;
        QString gateError;
        const auto lockedFetch =
            policyLoaderFetch(officialDown.catalogFetch(), lockedOfficial, false, &gated,
                              &gateError);
        const auto blocked = liteloaderCatalog(QStringLiteral("1.12.2"), lockedFetch, {});
        QVERIFY(!blocked.loaded);
        QVERIFY(gated);
        QVERIFY2(blocked.error.contains(QStringLiteral("锁定")), qPrintable(blocked.error));
        QVERIFY(!officialDown.requested.contains(kMirrorManifest));

        // 仅为元数据授权换源后，同一锁定下可从镜像取得清单；文件下载仍遵守锁定。
        gated = false;
        const auto authorizedFetch =
            policyLoaderFetch(officialDown.catalogFetch(), lockedOfficial, true, &gated);
        const auto recovered = liteloaderCatalog(QStringLiteral("1.12.2"), authorizedFetch, {});
        QVERIFY2(recovered.loaded, qPrintable(recovered.error));
        QVERIFY(!gated);
        QVERIFY(officialDown.requested.contains(kMirrorManifest));

        // 锁定 BMCLAPI：清单只请求镜像地址，不请求官方地址。
        const auto lockedMirror = DownloadSourcePolicy::locked(DownloadSource::BmclApi);
        FakeNet mirrorOnly;
        mirrorOnly.bodies.insert(kMirrorManifest, fixture("versions.json"));
        const auto mirrorFetch = policyLoaderFetch(mirrorOnly.catalogFetch(), lockedMirror, false);
        const auto viaMirror = liteloaderCatalog(QStringLiteral("1.12.2"), mirrorFetch, {});
        QVERIFY2(viaMirror.loaded, qPrintable(viaMirror.error));
        QVERIFY(!mirrorOnly.requested.contains(kOfficialManifest));

        // 镜像也缺项：进入缺项/可授权恢复，不向官方源静默发出请求。
        FakeNet empty;
        bool mirrorGated = false;
        const auto blockedMirror =
            policyLoaderFetch(empty.catalogFetch(), lockedMirror, false, &mirrorGated);
        const auto unavailable = liteloaderCatalog(QStringLiteral("1.12.2"), blockedMirror, {});
        QVERIFY(!unavailable.loaded);
        QVERIFY(mirrorGated);
        QVERIFY(!empty.requested.contains(kOfficialManifest));
    }
};

QTEST_MAIN(TestLiteLoader)
#include "tst_liteloader.moc"
