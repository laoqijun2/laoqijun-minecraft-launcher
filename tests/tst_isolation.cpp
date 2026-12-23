// 工单 29：同一台电脑上两套 1.20.1 实例（Forge / Fabric）互不影响的回归场景。
// 走与界面相同的应用接口：installVersion 安装两套加载器、InstanceStore 管理实例、
// Home 选择与启动、checkLocalGame 核对本地文件。测试不联网，Forge 安装器由
// 受控的实现写出与官方安装器相同结构的产物；所有文件都在临时目录中。
#include "home.h"
#include "instances.h"
#include "install.h"
#include "readiness.h"
#include "versionmeta.h"

#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMutex>
#include <QPushButton>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

namespace {

const QString manifestUrl = QStringLiteral(
    "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json");
const QString versionUrl = QStringLiteral(
    "https://piston-meta.mojang.com/v1/packages/v/1.20.1.json");
const QString indexUrl = QStringLiteral("https://piston-meta.mojang.com/v1/packages/i/5.json");
const QString clientUrl = QStringLiteral("https://piston-data.mojang.com/v1/objects/c/c.jar");
const QString assetUrl = QStringLiteral("https://resources.download.minecraft.net/a9/"
                                        "a9993e364706816aba3e25717850c26c9cd0d89d");
const QString coreUrl = QStringLiteral("https://libraries.example/core-1.0.jar");
const QString logConfigUrl = QStringLiteral(
    "https://piston-data.mojang.com/v1/objects/l/client-1.12.xml");
const QString fabricListUrl = QStringLiteral(
    "https://meta.fabricmc.net/v2/versions/loader/1.20.1");
const QString fabricSingleUrl = fabricListUrl + QStringLiteral("/0.20.1");
const QString fabricProfileUrl = fabricSingleUrl + QStringLiteral("/profile/json");
const QString forgeMetadataFixtureUrl = QStringLiteral(
    "https://maven.minecraftforge.net/net/minecraftforge/forge/maven-metadata.xml");
const QString forgePromotionsFixtureUrl = QStringLiteral(
    "https://files.minecraftforge.net/net/minecraftforge/forge/promotions_slim.json");
const QString forgeInstallerFixtureUrl = QStringLiteral(
    "https://maven.minecraftforge.net/net/minecraftforge/forge/1.20.1-47.4.32/"
    "forge-1.20.1-47.4.32-installer.jar");
const QString forgeProfileId = QStringLiteral("1.20.1-forge-47.4.32");
const QString fabricProfileId = QStringLiteral("fabric-loader-0.20.1-1.20.1");
const QString forgeLibraryPath = QStringLiteral(
    "net/minecraftforge/fmlloader/1.20.1-47.4.32/fmlloader-1.20.1-47.4.32.jar");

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

QByteArray fixture(const QString &name)
{
    static const QString anchor = QFINDTESTDATA("fixtures/forge/maven-metadata.xml");
    return readFile(QFileInfo(anchor).absolutePath() + '/' + name);
}

void copyTree(const QString &source, const QString &target)
{
    QDir().mkpath(target);
    const QDir sourceDir(source);
    for (const auto &entry : sourceDir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot
                                                     | QDir::Hidden)) {
        if (entry.fileName() == QLatin1String(".launcher")
            || entry.fileName() == QLatin1String("logs"))
            continue;
        const auto destination = target + '/' + entry.fileName();
        if (entry.isDir()) copyTree(entry.absoluteFilePath(), destination);
        else if (!QFile::copy(entry.absoluteFilePath(), destination))
            qFatal("测试目录复制失败");
    }
}

// 文件树快照：相对路径 → 内容 SHA1。用于证明修改/删除一套后另一套与共享内容未变。
QMap<QString, QString> snapshot(const QString &root, bool skipRuntime = true)
{
    QMap<QString, QString> result;
    QDirIterator it(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const auto relative = QDir(root).relativeFilePath(it.filePath());
        if (skipRuntime
            && (relative.startsWith(QStringLiteral(".launcher/"))
                || relative.startsWith(QStringLiteral("logs/"))))
            continue;
        result.insert(relative, QString::fromLatin1(digest(readFile(it.filePath()))));
    }
    return result;
}

QStringList readArgsBlocks(const QString &captureDir)
{
    return QString::fromUtf8(readFile(captureDir + "/args.txt"))
        .split(QStringLiteral("---\n"), Qt::SkipEmptyParts);
}

QString argValue(const QStringList &args, const QString &option)
{
    const int index = args.indexOf(option);
    return index < 0 || index + 1 >= args.size() ? QString() : args.at(index + 1);
}

QString labelText(QWidget &window, const char *name)
{
    auto *label = window.findChild<QLabel *>(name);
    return label ? label->text() : QString();
}

QTemporaryDir userHome;

} // namespace

class IsolationTests : public QObject {
    Q_OBJECT

private:
    // 一个可重复搭建的双加载器环境：共享游戏根、原版 1.20.1、Fabric 0.20.1、
    // Forge 47.4.32 的元数据与受控下载；安装器只在暂存目录写出官方式产物。
    class World {
    public:
        QTemporaryDir temp;
        QString gameRoot = temp.filePath("managed");
        QString cache = temp.filePath("catalog");
        QString javaRoot = temp.filePath("java-root");
        QString fakeJava = temp.filePath("jdk/bin/java");
        QString captureDir = temp.filePath("capture");
        QByteArray installerBytes = "t29 fake forge installer bytes";
        QByteArray forgeLibraryBytes = "t29 fake fmlloader jar";
        QHash<QString, QByteArray> fetchBodies;
        QHash<QString, QByteArray> downloadBodies;
        mutable QMutex counterMutex;
        QStringList fetchCalls;
        QStringList downloadCalls;
        QStringList installerJava;
        QStringList installerStaging;

        World()
        {
            QDir().mkpath(captureDir);
            // 假 Java：校验 Java 17，记录每次启动收到的参数与一个可识别的运行信号。
            writeFile(fakeJava,
                      "#!/bin/sh\n"
                      "printf '%s\\n' \"$@\" >> '" + captureDir.toUtf8() + "/args.txt'\n"
                      "printf '%s\\n' '---' >> '" + captureDir.toUtf8() + "/args.txt'\n"
                      "printf 'Setting user: Steve\\n'\n"
                      "sleep 1\n");
            QFile::setPermissions(fakeJava, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                                  | QFileDevice::ExeOwner);
            writeFile(temp.filePath("jdk/release"),
                      "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\"" + QSysInfo::currentCpuArchitecture()
                          .toUtf8() + "\"\n");

            const QByteArray clientBytes = "t29 client jar";
            const QByteArray coreBytes = "t29 core library";
            const QByteArray assetBytes = "abc";
            const QByteArray logBytes = "t29 log4j config";
            const QByteArray indexBody = QByteArrayLiteral(
                "{\"objects\":{\"a.ogg\":{\"hash\":\"a9993e364706816aba3e25717850c26c9cd0d89d\","
                "\"size\":3}}}");

            QJsonObject clientDownload{
                {"url", clientUrl}, {"sha1", QString::fromLatin1(digest(clientBytes))},
                {"size", clientBytes.size()}};
            QJsonObject coreArtifact{
                {"path", "core.jar"}, {"url", coreUrl},
                {"sha1", QString::fromLatin1(digest(coreBytes))}, {"size", coreBytes.size()}};
            QJsonObject indexDownload{
                {"id", "5"}, {"url", indexUrl},
                {"sha1", QString::fromLatin1(digest(indexBody))}, {"size", indexBody.size()}};
            QJsonObject version{
                {"id", "1.20.1"},
                {"type", "release"},
                {"mainClass", "net.minecraft.client.main.Main"},
                {"javaVersion", QJsonObject{{"majorVersion", 17}}},
                {"downloads", QJsonObject{{"client", clientDownload}}},
                {"libraries",
                 QJsonArray{QJsonObject{
                     {"name", "com.example:core:1.0"},
                     {"downloads", QJsonObject{{"artifact", coreArtifact}}}}}},
                {"assetIndex", indexDownload},
                {"logging",
                 QJsonObject{{"client",
                              QJsonObject{{"argument", "-Dlog4j.configurationFile=${path}"},
                                          {"file",
                                           QJsonObject{{"id", "client-1.12.xml"},
                                                       {"sha1", QString::fromLatin1(digest(logBytes))},
                                                       {"size", logBytes.size()},
                                                       {"url", logConfigUrl}}},
                                          {"type", "log4j2-xml"}}}}},
                {"arguments",
                 QJsonObject{
                     {"game", QJsonArray{"--username", "${auth_player_name}", "--version",
                                         "${version_name}", "--gameDir", "${game_directory}",
                                         "--assetsDir", "${assets_root}", "--assetIndex",
                                         "${assets_index_name}", "--uuid", "${auth_uuid}",
                                         "--accessToken", "${auth_access_token}", "--userType",
                                         "${user_type}", "--versionType", "${version_type}"}},
                     {"jvm", QJsonArray{"-Djava.library.path=${natives_directory}", "-cp",
                                        "${classpath}"}}}}};
            const auto versionBody = QJsonDocument(version).toJson();
            const auto manifest = QJsonDocument(QJsonObject{
                {"latest", QJsonObject{{"release", "1.20.1"}, {"snapshot", "1.20.1"}}},
                {"versions",
                 QJsonArray{QJsonObject{
                     {"id", "1.20.1"}, {"type", "release"}, {"url", versionUrl},
                     {"sha1", QString::fromLatin1(digest(versionBody))}}}}}).toJson();
            fetchBodies.insert(manifestUrl, manifest);
            fetchBodies.insert(versionUrl, versionBody);
            fetchBodies.insert(indexUrl, indexBody);
            downloadBodies.insert(clientUrl, clientBytes);
            downloadBodies.insert(coreUrl, coreBytes);
            downloadBodies.insert(assetUrl, assetBytes);
            downloadBodies.insert(logConfigUrl, logBytes);

            // Fabric 0.20.1：两个依赖库都声明 SHA1 与大小，安装与启动共用同一份 profile。
            const QByteArray loaderBytes = "t29 fabric loader jar";
            const QByteArray intermediaryBytes = "t29 intermediary jar";
            const QString loaderPath = QStringLiteral(
                "net/fabricmc/fabric-loader/0.20.1/fabric-loader-0.20.1.jar");
            const QString intermediaryPath = QStringLiteral(
                "net/fabricmc/intermediary/1.20.1/intermediary-1.20.1.jar");
            const QString fabricBase = QStringLiteral("https://maven.fabricmc.net/");
            const QJsonObject fabricProfile{
                {"id", fabricProfileId},
                {"inheritsFrom", "1.20.1"},
                {"type", "release"},
                {"mainClass", "net.fabricmc.loader.impl.launch.knot.KnotClient"},
                {"arguments", QJsonObject{{"game", QJsonArray{}}, {"jvm", QJsonArray{}}}},
                {"libraries",
                 QJsonArray{
                     QJsonObject{{"name", "net.fabricmc:fabric-loader:0.20.1"},
                                 {"url", fabricBase},
                                 {"sha1", QString::fromLatin1(digest(loaderBytes))},
                                 {"size", loaderBytes.size()}},
                     QJsonObject{{"name", "net.fabricmc:intermediary:1.20.1"},
                                 {"url", fabricBase},
                                 {"sha1", QString::fromLatin1(digest(intermediaryBytes))},
                                 {"size", intermediaryBytes.size()}}}}};
            fetchBodies.insert(
                fabricSingleUrl,
                QJsonDocument(QJsonObject{
                    {"loader", QJsonObject{{"version", "0.20.1"}, {"stable", true}}},
                    {"launcherMeta", QJsonObject{{"min_java_version", 8}}}}).toJson());
            fetchBodies.insert(fabricProfileUrl,
                               QJsonDocument(fabricProfile).toJson(QJsonDocument::Indented));
            downloadBodies.insert(fabricBase + loaderPath, loaderBytes);
            downloadBodies.insert(fabricBase + intermediaryPath, intermediaryBytes);

            // Forge 47.4.32：官方元数据与推荐构建来自录制好的真实响应样本；
            // 安装器 SHA1 与安装器字节由测试控制，安装器本身由注入的 runner 代替。
            fetchBodies.insert(forgeMetadataFixtureUrl, fixture(QStringLiteral("maven-metadata.xml")));
            fetchBodies.insert(forgePromotionsFixtureUrl,
                               fixture(QStringLiteral("promotions_slim.json")));
            fetchBodies.insert(forgeInstallerFixtureUrl + QStringLiteral(".sha1"),
                               digest(installerBytes) + '\n');
            downloadBodies.insert(forgeInstallerFixtureUrl, installerBytes);
        }

        CatalogFetch fetch()
        {
            return [this](const QUrl &url, QByteArray *body, QString *error) {
                {
                    const QMutexLocker lock(&counterMutex);
                    fetchCalls << url.toString();
                }
                if (!fetchBodies.contains(url.toString())) {
                    *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                    return false;
                }
                *body = fetchBodies.value(url.toString());
                return true;
            };
        }

        DownloadFetch download()
        {
            return [this](const QUrl &url, const DownloadResume &resume,
                          DownloadResponse *response, QString *error) {
                {
                    const QMutexLocker lock(&counterMutex);
                    downloadCalls << url.toString();
                }
                if (!downloadBodies.contains(url.toString())) {
                    *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                    return false;
                }
                const auto content = downloadBodies.value(url.toString());
                response->body = resume.offset > 0 ? content.mid(resume.offset) : content;
                response->partial = resume.offset > 0;
                response->totalSize = content.size();
                return true;
            };
        }

        // 受控 Forge 安装器：与官方安装器一样在暂存目录写出版本描述和依赖库。
        ForgeInstallerRunner forgeInstaller()
        {
            return [this](const QString &javaExecutable, const QString &,
                          const QString &staging, const QStringList &,
                          const std::function<void(const QString &)> &phase) -> ForgeInstallerRun {
                installerJava << javaExecutable;
                installerStaging << staging;
                if (phase) phase(QStringLiteral("正在运行官方安装器…"));
                const QJsonObject artifact{
                    {"path", forgeLibraryPath},
                    {"sha1", QString::fromLatin1(digest(forgeLibraryBytes))},
                    {"size", forgeLibraryBytes.size()},
                    {"url", QStringLiteral("https://maven.minecraftforge.net/")
                                + forgeLibraryPath}};
                const QJsonObject profile{
                    {"id", forgeProfileId},
                    {"inheritsFrom", "1.20.1"},
                    {"type", "release"},
                    {"mainClass", "cpw.mods.bootstraplauncher.BootstrapLauncher"},
                    // 新版 Forge 的真实配置会写出空 logging 对象：不能覆盖原版日志配置。
                    {"logging", QJsonObject{}},
                    {"arguments",
                     QJsonObject{
                         {"game", QJsonArray{"--launchTarget", "forgeclient"}},
                         {"jvm", QJsonArray{"-DlibraryDirectory=${library_directory}"}}}},
                    {"libraries", QJsonArray{QJsonObject{
                                      {"name", "net.minecraftforge:fmlloader:1.20.1-47.4.32"},
                                      {"downloads", QJsonObject{{"artifact", artifact}}}}}}};
                writeFile(QDir(staging).filePath(QStringLiteral("libraries/") + forgeLibraryPath),
                          forgeLibraryBytes);
                writeFile(QDir(staging).filePath(QStringLiteral("versions/") + forgeProfileId
                                                 + '/' + forgeProfileId + QStringLiteral(".json")),
                          QJsonDocument(profile).toJson(QJsonDocument::Indented));
                ForgeInstallerRun run;
                run.arguments = QStringList{QStringLiteral("--installClient"), staging};
                run.workingDirectory = staging;
                run.output = "fake official installer finished";
                run.exitCode = 0;
                return run;
            };
        }

        InstallResult install(LoaderKind kind, const QString &build, QString *error = nullptr)
        {
            CatalogVersion version;
            version.id = QStringLiteral("1.20.1");
            version.type = QStringLiteral("release");
            version.url = QUrl(versionUrl);
            version.sha1 = QString::fromLatin1(digest(fetchBodies.value(versionUrl)));
            InstallRequest request;
            request.version = version;
            request.cache = CatalogCache{cache};
            request.fetch = fetch();
            request.download = download();
            request.source = DownloadSource::Official;
            request.gameRoot = gameRoot;
            request.javaRoot = javaRoot;
            request.systemJava = fakeJava;
            request.installJava = true;
            request.allowJavaDownload = false;
            request.loader = LoaderSelection{kind, build};
            request.forgeInstaller = forgeInstaller();
            auto future = installVersion(request);
            future.waitForFinished();
            const auto result = future.result();
            if (error) *error = result.error;
            return result;
        }
    };

    static QString resultDump(const InstallResult &result)
    {
        return result.error + "\n" + result.notes.join('\n');
    }

    static void clearInstances()
    {
        InstanceStore store;
        for (const auto &item : store.instances()) store.remove(item.id);
    }

    // 两套实例共用一个游戏根与一个兼容 Java；各自只写自己的 mods/config/saves。
    struct Pair {
        GameInstance forge;
        GameInstance fabric;
    };

    static Pair createPair(InstanceStore &store, const World &world)
    {
        Pair pair;
        pair.forge = store.create({world.gameRoot + "/versions/" + forgeProfileId,
                                   QStringLiteral("Forge 创造"), world.fakeJava});
        pair.fabric = store.create({world.gameRoot + "/versions/" + fabricProfileId,
                                    QStringLiteral("Fabric 生存"), world.fakeJava});
        if (!pair.forge.isValid() || !pair.fabric.isValid())
            qFatal("测试实例创建失败");
        // 两套实例专属的可写内容：互不相同的模组、配置与测试世界。
        writeFile(pair.forge.modsDirectory() + "/t29forgemarker-1.0.0.jar",
                  "forge-marker-mod");
        writeFile(pair.forge.modsDirectory() + "/forge-extra.txt", "forge-only-mod");
        writeFile(pair.forge.configDirectory() + "/t29forge.toml",
                  "instance=forge\nmarker=FORGE-ONLY-CONFIG-29\n");
        writeFile(pair.forge.savesDirectory() + "/T29ForgeWorld/level.dat",
                  "T29 FORGE WORLD MARKER\n");
        writeFile(pair.fabric.modsDirectory() + "/t29fabricmarker-1.0.0.jar",
                  "fabric-marker-mod");
        writeFile(pair.fabric.modsDirectory() + "/fabric-extra.txt", "fabric-only-mod");
        writeFile(pair.fabric.configDirectory() + "/t29fabric.toml",
                  "instance=fabric\nmarker=FABRIC-ONLY-CONFIG-29\n");
        writeFile(pair.fabric.savesDirectory() + "/T29FabricWorld/level.dat",
                  "T29 FABRIC WORLD MARKER\n");
        return pair;
    }

    static void verifyPairIsolation(const Pair &pair, const World &world)
    {
        // 共享：同一游戏根、各自版本目录、同一兼容 Java；实例目录不含资源/库/版本副本。
        QCOMPARE(pair.forge.gameRoot, world.gameRoot);
        QCOMPARE(pair.fabric.gameRoot, world.gameRoot);
        QCOMPARE(pair.forge.versionDirectory, world.gameRoot + "/versions/" + forgeProfileId);
        QCOMPARE(pair.fabric.versionDirectory, world.gameRoot + "/versions/" + fabricProfileId);
        QCOMPARE(pair.forge.javaExecutable, world.fakeJava);
        QCOMPARE(pair.fabric.javaExecutable, world.fakeJava);
        for (const auto &item : {pair.forge, pair.fabric}) {
            for (const auto &shared : {QStringLiteral("assets"), QStringLiteral("libraries"),
                                       QStringLiteral("versions")})
                QVERIFY2(!QFileInfo::exists(item.directory + '/' + shared),
                         qPrintable(item.directory + '/' + shared + " 不应复制进实例目录"));
        }
        // 专属内容：各自可见，另一套看不到。
        QVERIFY(QFileInfo::exists(pair.forge.modsDirectory() + "/t29forgemarker-1.0.0.jar"));
        QVERIFY(!QFileInfo::exists(pair.forge.modsDirectory() + "/t29fabricmarker-1.0.0.jar"));
        QVERIFY(QFileInfo::exists(pair.forge.configDirectory() + "/t29forge.toml"));
        QVERIFY(!QFileInfo::exists(pair.forge.configDirectory() + "/t29fabric.toml"));
        QVERIFY(QFileInfo::exists(pair.forge.savesDirectory() + "/T29ForgeWorld/level.dat"));
        QVERIFY(!QFileInfo::exists(pair.forge.savesDirectory() + "/T29FabricWorld"));
        QVERIFY(QFileInfo::exists(pair.fabric.modsDirectory() + "/t29fabricmarker-1.0.0.jar"));
        QVERIFY(!QFileInfo::exists(pair.fabric.modsDirectory() + "/t29forgemarkermarker-1.0.0.jar"));
        QVERIFY(QFileInfo::exists(pair.fabric.configDirectory() + "/t29fabric.toml"));
        QVERIFY(!QFileInfo::exists(pair.fabric.configDirectory() + "/t29forge.toml"));
        QVERIFY(QFileInfo::exists(pair.fabric.savesDirectory() + "/T29FabricWorld/level.dat"));
        QVERIFY(!QFileInfo::exists(pair.fabric.savesDirectory() + "/T29ForgeWorld"));
    }

private slots:
    void initTestCase()
    {
        QVERIFY(userHome.isValid());
    }

    // 从公共安装接口建立两套加载器：原版文件只在第一次安装时取得，第二次只取得
    // Forge 安装器并复用原版与 Java；两个实例各自读写自己的 mods/config/saves。
    void installsForgeAndFabricIntoOneSharedGameRoot()
    {
        clearInstances();
        World world;
        InstallResult fabric = world.install(LoaderKind::Fabric, QStringLiteral("0.20.1"));
        QVERIFY2(fabric.ok, qPrintable(resultDump(fabric)));
        QVERIFY(fabric.loaderInstalled);
        QCOMPARE(fabric.versionDirectory, world.gameRoot + "/versions/" + fabricProfileId);
        const auto firstDownloads = world.downloadCalls;
        QVERIFY2(firstDownloads.contains(clientUrl), qPrintable(firstDownloads.join('\n')));
        QVERIFY2(firstDownloads.contains(coreUrl), qPrintable(firstDownloads.join('\n')));

        {
            const QMutexLocker lock(&world.counterMutex);
            world.downloadCalls.clear();
        }
        InstallResult forge = world.install(LoaderKind::Forge, QStringLiteral("47.4.32"));
        QVERIFY2(forge.ok, qPrintable(resultDump(forge)));
        QVERIFY(forge.loaderInstalled);
        QCOMPARE(forge.versionDirectory, world.gameRoot + "/versions/" + forgeProfileId);
        // 原版客户端、依赖库与资源已经在共享游戏根里：第二次安装只取 Forge 安装器。
        {
            const QMutexLocker lock(&world.counterMutex);
            QCOMPARE(world.downloadCalls, QStringList{forgeInstallerFixtureUrl});
        }
        QVERIFY(forge.reused > fabric.reused);
        // Forge 安装器使用的 Java 是检查通过的运行时，不是空路径。
        QCOMPARE(world.installerJava.size(), 1);
        QCOMPARE(world.installerJava.first(), world.fakeJava);
        QVERIFY(world.installerStaging.first().startsWith(world.gameRoot + "/.launcher/forge"));
        // 两个加载器层都识别正确，Forge 的空 logging 不再覆盖原版日志配置。
        for (const auto &version : {forgeProfileId, fabricProfileId}) {
            mcmeta::LayeredVersion layered;
            QString error;
            QVERIFY2(mcmeta::resolveVersion(world.gameRoot + "/versions/" + version, &layered,
                                            &error),
                     qPrintable(error));
            QCOMPARE(layered.baseId, QStringLiteral("1.20.1"));
            QVERIFY2(layered.data.contains(QStringLiteral("logging")),
                     qPrintable(version + " 应继承原版 logging"));
            QCOMPARE(layered.data.value(QStringLiteral("logging")).toObject()
                         .value(QStringLiteral("client")).toObject()
                         .value(QStringLiteral("file")).toObject()
                         .value(QStringLiteral("id")).toString(),
                     QStringLiteral("client-1.12.xml"));
        }
        mcmeta::LayeredVersion forgeLayered;
        QVERIFY(mcmeta::resolveVersion(world.gameRoot + "/versions/" + forgeProfileId,
                                       &forgeLayered));
        QCOMPARE(forgeLayered.loaderName, QStringLiteral("Forge"));
        QCOMPARE(forgeLayered.loaderVersion, QStringLiteral("47.4.32"));
        mcmeta::LayeredVersion fabricLayered;
        QVERIFY(mcmeta::resolveVersion(world.gameRoot + "/versions/" + fabricProfileId,
                                       &fabricLayered));
        QCOMPARE(fabricLayered.loaderName, QStringLiteral("Fabric Loader"));
        QCOMPARE(fabricLayered.loaderVersion, QStringLiteral("0.20.1"));

        // 检查通过：两套加载器都能在不联网的本地文件上就绪，并报告各自的加载器。
        const auto forgeReady = checkLocalGame(world.gameRoot + "/versions/" + forgeProfileId,
                                               world.fakeJava).result();
        QVERIFY2(forgeReady.ready(), qPrintable(forgeReady.issues.join('\n')));
        QCOMPARE(forgeReady.loaderName, QStringLiteral("Forge"));
        QCOMPARE(forgeReady.loaderVersion, QStringLiteral("47.4.32"));
        const auto fabricReady = checkLocalGame(world.gameRoot + "/versions/" + fabricProfileId,
                                                world.fakeJava).result();
        QVERIFY2(fabricReady.ready(), qPrintable(fabricReady.issues.join('\n')));
        QCOMPARE(fabricReady.loaderName, QStringLiteral("Fabric Loader"));
        QCOMPARE(fabricReady.loaderVersion, QStringLiteral("0.20.1"));

        InstanceStore store;
        const auto pair = createPair(store, world);
        verifyPairIsolation(pair, world);
    }

    // 修改一套后比对另一套；在两套可丢弃副本上分别删除 Forge / Fabric，保留的
    // 原实例、共享游戏文件与 Java 保持可用。
    void modifyOneAndDeleteDuplicatesInBothDirections()
    {
        clearInstances();
        World world;
        QVERIFY2(world.install(LoaderKind::Fabric, QStringLiteral("0.20.1")).ok, "Fabric 安装失败");
        QVERIFY2(world.install(LoaderKind::Forge, QStringLiteral("47.4.32")).ok, "Forge 安装失败");
        InstanceStore store;
        const auto pair = createPair(store, world);
        verifyPairIsolation(pair, world);

        // 修改 Forge 一套：新增模组、改配置、改测试世界。
        const auto fabricBefore = snapshot(pair.fabric.directory);
        const auto sharedBefore = snapshot(world.gameRoot);
        writeFile(pair.forge.modsDirectory() + "/forge-modified.txt", "forge-modified-mod");
        writeFile(pair.forge.configDirectory() + "/t29forge.toml",
                  "instance=forge\nmarker=FORGE-MODIFIED-29\n");
        writeFile(pair.forge.savesDirectory() + "/T29ForgeWorld/level.dat",
                  "T29 FORGE WORLD MODIFIED\n");
        // 另一套的存档、模组与配置逐字节不变，共享游戏文件与 Java 不变。
        QCOMPARE(snapshot(pair.fabric.directory), fabricBefore);
        QCOMPARE(snapshot(world.gameRoot), sharedBefore);
        QVERIFY(QFileInfo::exists(pair.fabric.modsDirectory() + "/t29fabricmarker-1.0.0.jar"));
        QVERIFY(!QFileInfo::exists(pair.fabric.modsDirectory() + "/forge-modified.txt"));

        // 可丢弃副本：从公共实例接口创建并复制各自内容，原实例不动。
        const auto forgeCopy = store.create({pair.forge.versionDirectory,
                                             QStringLiteral("Forge 副本"), world.fakeJava});
        const auto fabricCopy = store.create({pair.fabric.versionDirectory,
                                              QStringLiteral("Fabric 副本"), world.fakeJava});
        QVERIFY(forgeCopy.isValid() && fabricCopy.isValid());
        copyTree(pair.forge.directory, forgeCopy.directory);
        copyTree(pair.fabric.directory, fabricCopy.directory);
        QVERIFY(QFileInfo::exists(forgeCopy.modsDirectory() + "/forge-modified.txt"));
        QVERIFY(QFileInfo::exists(fabricCopy.modsDirectory() + "/t29fabricmarker-1.0.0.jar"));
        const auto sharedWithCopies = snapshot(world.gameRoot);
        const auto forgeOriginal = snapshot(pair.forge.directory);
        const auto fabricOriginal = snapshot(pair.fabric.directory);

        // 方向一：删除 Forge 副本，Fabric 副本与原实例仍可用，共享内容与 Java 仍在。
        QString error;
        QVERIFY2(store.remove(forgeCopy.id, &error), qPrintable(error));
        QVERIFY(!QFileInfo::exists(forgeCopy.directory));
        QVERIFY(QFileInfo::exists(pair.forge.directory));
        QVERIFY(QFileInfo::exists(fabricCopy.directory));
        QVERIFY(QFileInfo::exists(pair.fabric.directory));
        QCOMPARE(snapshot(world.gameRoot), sharedWithCopies);
        QVERIFY(QFileInfo::exists(world.fakeJava));
        QVERIFY(checkLocalGame(fabricCopy.versionDirectory, world.fakeJava).result().ready());
        QVERIFY(QFileInfo::exists(fabricCopy.configDirectory() + "/t29fabric.toml"));

        // 方向二：删除 Fabric 副本，Forge 副本与原实例仍可用，共享内容与 Java 仍在。
        QVERIFY2(store.remove(fabricCopy.id, &error), qPrintable(error));
        QVERIFY(!QFileInfo::exists(fabricCopy.directory));
        QVERIFY(QFileInfo::exists(pair.forge.directory));
        QVERIFY(!QFileInfo::exists(forgeCopy.directory));
        QVERIFY(QFileInfo::exists(pair.fabric.directory));
        QCOMPARE(snapshot(world.gameRoot), sharedWithCopies);
        QVERIFY(QFileInfo::exists(world.fakeJava));
        QVERIFY(checkLocalGame(pair.forge.versionDirectory, world.fakeJava).result().ready());
        QVERIFY(QFileInfo::exists(pair.forge.modsDirectory() + "/forge-modified.txt"));
        // 保留的原实例内容在两次删除后保持原样。
        QCOMPARE(snapshot(pair.forge.directory), forgeOriginal);
        QCOMPARE(snapshot(pair.fabric.directory), fabricOriginal);
        QCOMPARE(snapshot(world.gameRoot), sharedWithCopies);
    }

    // 真实首页选择与本地启动路径：首页恢复上次实例、切换两套实例，各自以正确加载器
    // 与实例目录启动；删除副本后，保留的实例仍能在没有网络请求的情况下从首页启动。
    void homeSelectsAndLaunchesEachInstanceWithItsOwnLoader()
    {
        clearInstances();
        World world;
        QVERIFY2(world.install(LoaderKind::Fabric, QStringLiteral("0.20.1")).ok, "Fabric 安装失败");
        QVERIFY2(world.install(LoaderKind::Forge, QStringLiteral("47.4.32")).ok, "Forge 安装失败");
        InstanceStore store;
        const auto pair = createPair(store, world);

        auto launchFromHome = [&](Home &home, const QString &instanceName,
                                  const QString &expectedLoader, const QString &expectedVersion,
                                  const QString &expectedMainClass, const QString &expectedDir,
                                  const QString &expectedGameDir) {
            auto *combo = home.findChild<QComboBox *>("instance");
            QVERIFY(combo);
            int index = -1;
            for (int i = 0; i < combo->count(); ++i) {
                if (combo->itemText(i).contains(instanceName)) {
                    index = i;
                    break;
                }
            }
            QVERIFY2(index >= 0, qPrintable(instanceName + " 不在首页实例列表中"));
            combo->setCurrentIndex(index);
            QTRY_COMPARE_WITH_TIMEOUT(labelText(home, "badge"), QStringLiteral("文件检查通过"),
                                      10000);
            QTRY_VERIFY_WITH_TIMEOUT(
                labelText(home, "description").contains(expectedLoader), 5000);
            auto *launch = home.findChild<QPushButton *>("launch");
            QVERIFY(launch);
            QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
            const int before = readArgsBlocks(world.captureDir).size();
            QTest::mouseClick(launch, Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(readArgsBlocks(world.captureDir).size() > before, 10000);
            QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 10000);
            const auto args = readArgsBlocks(world.captureDir).last().split('\n', Qt::SkipEmptyParts);
            QCOMPARE(argValue(args, QStringLiteral("--gameDir")), expectedGameDir);
            QCOMPARE(argValue(args, QStringLiteral("--version")), expectedVersion);
            QVERIFY2(args.contains(expectedMainClass), qPrintable(args.join(' ')));
            const auto classpath = argValue(args, QStringLiteral("-cp"));
            QVERIFY2(!classpath.isEmpty(), qPrintable(args.join(' ')));
            const auto entries = classpath.split(QDir::listSeparator());
            if (expectedDir == forgeProfileId) {
                // Forge 的 patched 客户端由 BootstrapLauncher 读取；原版 jar 不进 classpath。
                QVERIFY(args.contains(QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher")));
                QVERIFY2(entries.contains(expectedGameDir + "/" + forgeProfileId + ".jar")
                             || args.join(' ').contains("fmlloader-1.20.1-47.4.32.jar"),
                         qPrintable(classpath));
                QVERIFY2(!entries.contains(world.gameRoot + "/versions/1.20.1/1.20.1.jar"),
                         qPrintable(classpath));
                QCOMPARE(argValue(args, QStringLiteral("--launchTarget")),
                         QStringLiteral("forgeclient"));
            } else {
                QVERIFY(args.contains(QStringLiteral("net.fabricmc.loader.impl.launch.knot.KnotClient")));
                QVERIFY2(entries.contains(world.gameRoot + "/versions/1.20.1/1.20.1.jar"),
                         qPrintable(classpath));
                QVERIFY2(entries.contains(world.gameRoot + "/libraries/net/fabricmc/fabric-loader/"
                                          "0.20.1/fabric-loader-0.20.1.jar"),
                         qPrintable(classpath));
            }
        };

        // 首次首页：恢复上次选择的 Fabric 实例，核对加载器、实例与 Java。
        {
            Home home;
            home.show();
            QVERIFY(QTest::qWaitForWindowExposed(&home));
            home.setCatalogSetup({CatalogFetch{}, CatalogCache{world.cache}, {}});
            home.setInstallSetup({CatalogFetch{}, DownloadFetch{}, DownloadSource::Official,
                                  world.gameRoot, world.javaRoot, world.fakeJava});
            QTRY_COMPARE_WITH_TIMEOUT(labelText(home, "badge"), QStringLiteral("文件检查通过"),
                                      10000);
            QVERIFY2(labelText(home, "description").contains(QStringLiteral("Fabric Loader 0.20.1")),
                     qPrintable(labelText(home, "description")));
            auto *combo = home.findChild<QComboBox *>("instance");
            QVERIFY(combo);
            QCOMPARE(combo->count(), 2);
            QVERIFY(combo->currentText().contains(QStringLiteral("Fabric 生存")));

            // 切换回 Forge 实例：首页检查应识别 Forge 47.4.32 并启动 Forge 主类。
            launchFromHome(home, QStringLiteral("Forge 创造"), QStringLiteral("Forge 47.4.32"),
                           forgeProfileId,
                           QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher"),
                           forgeProfileId, pair.forge.directory);
            // Fabric 实例在 Forge 之后启动，使用自己的版本目录与实例目录。
            launchFromHome(home, QStringLiteral("Fabric 生存"),
                           QStringLiteral("Fabric Loader 0.20.1"), fabricProfileId,
                           QStringLiteral("net.fabricmc.loader.impl.launch.knot.KnotClient"),
                           fabricProfileId, pair.fabric.directory);
        }

        // 修改 Forge 一套后重新打开 Fabric：另一套的存档、模组、配置与启动不受影响。
        writeFile(pair.forge.modsDirectory() + "/forge-modified.txt", "forge-modified-mod");
        writeFile(pair.forge.savesDirectory() + "/T29ForgeWorld/level.dat",
                  "T29 FORGE WORLD MODIFIED\n");
        const auto fabricBefore = snapshot(pair.fabric.directory);
        const auto sharedBefore = snapshot(world.gameRoot);
        {
            Home home;
            home.show();
            QVERIFY(QTest::qWaitForWindowExposed(&home));
            home.setCatalogSetup({CatalogFetch{}, CatalogCache{world.cache}, {}});
            home.setInstallSetup({CatalogFetch{}, DownloadFetch{}, DownloadSource::Official,
                                  world.gameRoot, world.javaRoot, world.fakeJava});
            launchFromHome(home, QStringLiteral("Fabric 生存"),
                           QStringLiteral("Fabric Loader 0.20.1"), fabricProfileId,
                           QStringLiteral("net.fabricmc.loader.impl.launch.knot.KnotClient"),
                           fabricProfileId, pair.fabric.directory);
        }
        QCOMPARE(snapshot(pair.fabric.directory), fabricBefore);
        QCOMPARE(snapshot(world.gameRoot), sharedBefore);

        // 可丢弃副本；删除 Forge 副本后，保留的 Fabric 实例在无网络请求的首页路径启动。
        const auto forgeCopy = store.create({pair.forge.versionDirectory,
                                             QStringLiteral("Forge 副本"), world.fakeJava});
        const auto fabricCopy = store.create({pair.fabric.versionDirectory,
                                              QStringLiteral("Fabric 副本"), world.fakeJava});
        copyTree(pair.forge.directory, forgeCopy.directory);
        copyTree(pair.fabric.directory, fabricCopy.directory);
        QVERIFY(store.select(pair.fabric.id));
        QString error;
        QVERIFY2(store.remove(forgeCopy.id, &error), qPrintable(error));
        const auto sharedAfterDelete = snapshot(world.gameRoot);
        const auto fetchBefore = world.fetchCalls.size();
        const auto downloadBefore = world.downloadCalls.size();
        {
            Home home;
            home.show();
            QVERIFY(QTest::qWaitForWindowExposed(&home));
            // 没有取数/下载实现：首页仍能恢复实例、核对本地文件并启动，证明不依赖网络。
            home.setCatalogSetup({CatalogFetch{}, CatalogCache{world.cache}, {}});
            home.setInstallSetup({CatalogFetch{}, DownloadFetch{}, DownloadSource::Official,
                                  world.gameRoot, world.javaRoot, world.fakeJava});
            QTRY_COMPARE_WITH_TIMEOUT(labelText(home, "badge"), QStringLiteral("文件检查通过"),
                                      10000);
            QVERIFY(labelText(home, "description").contains(
                QStringLiteral("Fabric Loader 0.20.1")));
            launchFromHome(home, QStringLiteral("Fabric 生存"),
                           QStringLiteral("Fabric Loader 0.20.1"), fabricProfileId,
                           QStringLiteral("net.fabricmc.loader.impl.launch.knot.KnotClient"),
                           fabricProfileId, pair.fabric.directory);
        }
        QCOMPARE(world.fetchCalls.size(), fetchBefore);
        QCOMPARE(world.downloadCalls.size(), downloadBefore);
        QCOMPARE(snapshot(world.gameRoot), sharedAfterDelete);

        // 删除 Fabric 副本后，保留的 Forge 实例仍从首页启动（反向验证）。
        QVERIFY2(store.remove(fabricCopy.id, &error), qPrintable(error));
        QVERIFY(store.select(pair.forge.id));
        QVERIFY(QFileInfo::exists(pair.fabric.directory));
        {
            Home home;
            home.show();
            QVERIFY(QTest::qWaitForWindowExposed(&home));
            home.setCatalogSetup({CatalogFetch{}, CatalogCache{world.cache}, {}});
            home.setInstallSetup({CatalogFetch{}, DownloadFetch{}, DownloadSource::Official,
                                  world.gameRoot, world.javaRoot, world.fakeJava});
            QTRY_COMPARE_WITH_TIMEOUT(labelText(home, "badge"), QStringLiteral("文件检查通过"),
                                      10000);
            QVERIFY(labelText(home, "description").contains(QStringLiteral("Forge 47.4.32")));
            launchFromHome(home, QStringLiteral("Forge 创造"), QStringLiteral("Forge 47.4.32"),
                           forgeProfileId,
                           QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher"),
                           forgeProfileId, pair.forge.directory);
        }
        QCOMPARE(world.fetchCalls.size(), fetchBefore);
        QCOMPARE(world.downloadCalls.size(), downloadBefore);
        QCOMPARE(snapshot(world.gameRoot), sharedAfterDelete);
        QVERIFY(QFileInfo::exists(pair.forge.modsDirectory() + "/forge-modified.txt"));
        QVERIFY(QFileInfo::exists(pair.fabric.directory));
    }

};

int main(int argc, char **argv)
{
    // 实例与启动器设置都放进沙箱临时目录，不接触玩家真实实例。
    qputenv("HOME", userHome.path().toUtf8());
    qputenv("XDG_DATA_HOME", (userHome.path() + "/share").toUtf8());
    qputenv("XDG_CONFIG_HOME", (userHome.path() + "/config").toUtf8());
    qputenv("XDG_CACHE_HOME", (userHome.path() + "/cache").toUtf8());
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    IsolationTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_isolation.moc"
