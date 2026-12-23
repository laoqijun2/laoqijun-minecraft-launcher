#include "launch.h"
#include "readiness.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QtTest>

namespace {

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

QString makeJava(const QTemporaryDir &temp)
{
    const auto root = temp.filePath("jdk");
    writeFile(root + "/bin/java",
              "#!/bin/sh\nprintf 'Setting user: Tester\\n'\nsleep 5\n");
    QFile::setPermissions(root + "/bin/java",
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner
                              | QFileDevice::ExeOwner);
    writeFile(root + "/release", "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\""
                                     + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
    return root + "/bin/java";
}

// 一套最小的原版版本树，外加一个 inheritsFrom 加载器层（依赖库只给 Maven 坐标）。
struct LayersSample {
    QTemporaryDir temp;
    QString gameRoot = temp.filePath("game");
    QString baseId = QStringLiteral("1.20.1");
    QString profileId = QStringLiteral("fabric-loader-0.20.1-1.20.1");
    QString baseDirectory = gameRoot + "/versions/1.20.1";
    QString profileDirectory = gameRoot + "/versions/fabric-loader-0.20.1-1.20.1";
    QByteArray client = "vanilla client";
    QByteArray library = "vanilla library";
    QByteArray loaderJar = "fabric-loader-jar";
    QByteArray asset = "vanilla asset";
    QByteArray profileBody;

    LayersSample()
    {
        const auto assetSha = QString::fromLatin1(digest(asset));
        QJsonObject objects;
        objects.insert(QStringLiteral("a.txt"),
                       QJsonObject{{QStringLiteral("hash"), assetSha},
                                   {QStringLiteral("size"), asset.size()}});
        const auto indexBody = QJsonDocument(QJsonObject{
            {QStringLiteral("objects"), objects}}).toJson();
        QJsonObject clientMeta{{QStringLiteral("url"), QStringLiteral("https://example/client")},
                               {QStringLiteral("sha1"), QString::fromLatin1(digest(client))},
                               {QStringLiteral("size"), client.size()}};
        QJsonObject artifact{
            {QStringLiteral("path"), QStringLiteral("a/b/1/b-1.jar")},
            {QStringLiteral("url"), QStringLiteral("https://example/lib")},
            {QStringLiteral("sha1"), QString::fromLatin1(digest(library))},
            {QStringLiteral("size"), library.size()}};
        QJsonObject vanilla{
            {QStringLiteral("id"), baseId},
            {QStringLiteral("type"), QStringLiteral("release")},
            {QStringLiteral("mainClass"), QStringLiteral("net.minecraft.client.main.Main")},
            {QStringLiteral("javaVersion"), QJsonObject{{QStringLiteral("majorVersion"), 17}}},
            {QStringLiteral("arguments"),
             QJsonObject{
                 {QStringLiteral("game"),
                  QJsonArray{QStringLiteral("--version"), QStringLiteral("${version_name}"),
                             QStringLiteral("--gameDir"),
                             QStringLiteral("${game_directory}")}},
                 {QStringLiteral("jvm"),
                  QJsonArray{QStringLiteral("-cp"), QStringLiteral("${classpath}"),
                             QStringLiteral("-Dlib=${library_directory}")}}}},
            {QStringLiteral("downloads"),
             QJsonObject{{QStringLiteral("client"), clientMeta}}},
            {QStringLiteral("libraries"),
             QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("a:b:1")},
                                    {QStringLiteral("downloads"),
                                     QJsonObject{{QStringLiteral("artifact"), artifact}}}}}},
            {QStringLiteral("assetIndex"),
             QJsonObject{{QStringLiteral("id"), QStringLiteral("5")},
                         {QStringLiteral("sha1"), QString::fromLatin1(digest(indexBody))},
                         {QStringLiteral("size"), indexBody.size()}}}};
        QJsonObject profile{
            {QStringLiteral("id"), profileId},
            {QStringLiteral("inheritsFrom"), baseId},
            {QStringLiteral("mainClass"),
             QStringLiteral("net.fabricmc.loader.impl.launch.knot.KnotClient")},
            {QStringLiteral("arguments"),
             QJsonObject{{QStringLiteral("game"), QJsonArray{}},
                         {QStringLiteral("jvm"),
                          QJsonArray{QStringLiteral("-DFabricMcEmu=x")}}}},
            {QStringLiteral("libraries"),
             QJsonArray{QJsonObject{
                 {QStringLiteral("name"), QStringLiteral("net.fabricmc:fabric-loader:0.20.1")},
                 {QStringLiteral("url"), QStringLiteral("https://maven.fabricmc.net/")},
                 {QStringLiteral("sha1"), QString::fromLatin1(digest(loaderJar))},
                 {QStringLiteral("size"), loaderJar.size()}}}}};
        writeFile(baseDirectory + "/1.20.1.json", QJsonDocument(vanilla).toJson());
        writeFile(baseDirectory + "/1.20.1.jar", client);
        writeFile(gameRoot + "/libraries/a/b/1/b-1.jar", library);
        writeFile(gameRoot + "/libraries/net/fabricmc/fabric-loader/0.20.1/"
                             "fabric-loader-0.20.1.jar",
                  loaderJar);
        writeFile(gameRoot + "/assets/indexes/5.json", indexBody);
        writeFile(gameRoot + "/assets/objects/" + assetSha.left(2) + '/' + assetSha, asset);
        profileBody = QJsonDocument(profile).toJson();
        writeFile(profileDirectory + '/' + profileId + ".json", profileBody);
    }
};

} // namespace

class TestLayers : public QObject {
    Q_OBJECT
private slots:
    void mergesInheritedMetadataAndDetectsLoader()
    {
        LayersSample sample;
        mcmeta::LayeredVersion layered;
        QString error;
        QVERIFY2(mcmeta::resolveVersion(sample.profileDirectory, &layered, &error),
                 qPrintable(error));
        QVERIFY(layered.valid());
        QVERIFY(layered.layered);
        QCOMPARE(layered.baseDirectory, sample.baseDirectory);
        QCOMPARE(layered.baseId, QStringLiteral("1.20.1"));
        QCOMPARE(layered.loaderName, QStringLiteral("Fabric Loader"));
        QCOMPARE(layered.loaderVersion, QStringLiteral("0.20.1"));
        QCOMPARE(layered.data.value("id").toString(), sample.profileId);
        QCOMPARE(layered.data.value("mainClass").toString(),
                 QStringLiteral("net.fabricmc.loader.impl.launch.knot.KnotClient"));
        QCOMPARE(layered.data.value("libraries").toArray().size(), 2);
        QCOMPARE(layered.data.value("arguments").toObject()
                     .value("jvm").toArray().size(), 4);
        // 加载器层排在前、原版依赖在后；层只给 Maven 坐标时仍能推导出启动类路径。
        QCOMPARE(layered.data.value("libraries").toArray().at(0).toObject()
                     .value("name").toString(),
                 QStringLiteral("net.fabricmc:fabric-loader:0.20.1"));
        QCOMPARE(mcmeta::libraryPath(layered.data.value("libraries").toArray()
                                         .at(0).toObject()),
                 QStringLiteral("net/fabricmc/fabric-loader/0.20.1/"
                                "fabric-loader-0.20.1.jar"));
        QCOMPARE(layered.data.value("libraries").toArray().at(1).toObject()
                     .value("name").toString(),
                 QStringLiteral("a:b:1"));
    }

    void reportsMissingParentAndCycle()
    {
        LayersSample sample;
        auto profile = QJsonDocument::fromJson(sample.profileBody).object();
        profile.insert(QStringLiteral("inheritsFrom"), QStringLiteral("9.9"));
        writeFile(sample.profileDirectory + '/' + sample.profileId + ".json",
                  QJsonDocument(profile).toJson());
        mcmeta::LayeredVersion layered;
        QString error;
        QVERIFY(!mcmeta::resolveVersion(sample.profileDirectory, &layered, &error));
        QVERIFY2(error.contains(QStringLiteral("找不到继承的原版版本")), qPrintable(error));

        writeFile(sample.gameRoot + "/versions/a/a.json",
                  R"({"id":"a","inheritsFrom":"b"})");
        writeFile(sample.gameRoot + "/versions/b/b.json",
                  R"({"id":"b","inheritsFrom":"a"})");
        QVERIFY(!mcmeta::resolveVersion(sample.gameRoot + "/versions/a", &layered, &error));
        QVERIFY2(error.contains(QStringLiteral("循环")), qPrintable(error));
    }

    void rejectsEmptyOrUnsafeDeclaredId()
    {
        LayersSample sample;
        auto vanilla = QJsonDocument::fromJson(
            QByteArray("{\"id\":\"\",\"type\":\"release\"}")).object();
        // 保留其余可读字段，只把声明的 id 清空：就绪检查必须拒绝，而不是拿目录名顶上。
        QFile file(sample.baseDirectory + "/1.20.1.json");
        QVERIFY(file.open(QIODevice::ReadOnly));
        vanilla = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        vanilla.insert(QStringLiteral("id"), QString());
        writeFile(sample.baseDirectory + "/1.20.1.json", QJsonDocument(vanilla).toJson());
        mcmeta::LayeredVersion layered;
        QString error;
        QVERIFY(!mcmeta::resolveVersion(sample.profileDirectory, &layered, &error));
        QVERIFY2(error.contains(QStringLiteral("版本标识无效")), qPrintable(error));
        auto future = checkLocalGame(sample.profileDirectory, makeJava(sample.temp));
        future.waitForFinished();
        QVERIFY(!future.result().ready());

        // 越界或带路径分隔符的 id 同样拒绝。
        vanilla.insert(QStringLiteral("id"), QStringLiteral("../outside"));
        writeFile(sample.baseDirectory + "/1.20.1.json", QJsonDocument(vanilla).toJson());
        QVERIFY(!mcmeta::resolveVersion(sample.profileDirectory, &layered, &error));
    }

    void readinessChecksInheritedClientAndLoaderLibraries()
    {
        LayersSample sample;
        const auto java = makeJava(sample.temp);
        auto future = checkLocalGame(sample.profileDirectory, java);
        future.waitForFinished();
        auto report = future.result();
        QVERIFY2(report.ready(), qPrintable(report.issues.join('\n')));
        QCOMPARE(report.version, QStringLiteral("1.20.1"));
        QCOMPARE(report.loaderName, QStringLiteral("Fabric Loader"));
        QCOMPARE(report.loaderVersion, QStringLiteral("0.20.1"));
        QCOMPARE(report.baseVersionDirectory, sample.baseDirectory);
        QVERIFY(report.notes.join(' ').contains(QStringLiteral("安装包含 Fabric Loader")));

        QFile::remove(sample.gameRoot + "/libraries/net/fabricmc/fabric-loader/0.20.1/"
                                          "fabric-loader-0.20.1.jar");
        auto broken = checkLocalGame(sample.profileDirectory, java);
        broken.waitForFinished();
        QVERIFY(!broken.result().ready());
    }

    void forgeBootstrapProfileDoesNotPutVanillaJarOnClasspath()
    {
        LayersSample sample;
        auto profile = QJsonDocument::fromJson(sample.profileBody).object();
        profile.insert(QStringLiteral("mainClass"),
                       QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher"));
        auto libraries = profile.value(QStringLiteral("libraries")).toArray();
        libraries.append(QJsonObject{
            {QStringLiteral("name"),
             QStringLiteral("net.minecraftforge:forge:1.20.1-47.4.32:universal")},
            {QStringLiteral("url"), QStringLiteral("https://maven.minecraftforge.net/")},
            {QStringLiteral("sha1"), QString::fromLatin1(digest("forge-universal"))},
            {QStringLiteral("size"), 15}});
        profile.insert(QStringLiteral("libraries"), libraries);
        writeFile(sample.profileDirectory + '/' + sample.profileId + ".json",
                  QJsonDocument(profile).toJson());
        writeFile(sample.gameRoot + "/libraries/net/minecraftforge/forge/1.20.1-47.4.32/"
                                      "forge-1.20.1-47.4.32-universal.jar",
                  "forge-universal");
        const auto java = makeJava(sample.temp);
        GameLauncher launcher;
        QSignalSpy phases(&launcher, &GameLauncher::phaseChanged);
        launcher.start({sample.profileDirectory, java, QStringLiteral("Tester"),
                        sample.temp.filePath("instance-forge")});
        for (int attempt = 0; attempt < 100 && phases.isEmpty(); ++attempt) QTest::qWait(50);
        QVERIFY(!phases.isEmpty());
        const auto command = launcher.commandLine();
        QVERIFY2(command.contains(QStringLiteral("BootstrapLauncher")), qPrintable(command));
        QVERIFY2(!command.contains(QStringLiteral("versions/1.20.1/1.20.1.jar")),
                 qPrintable(command));
        QVERIFY(command.contains(QStringLiteral("forge-1.20.1-47.4.32-universal.jar")));
        launcher.stop();
    }

    void launchUsesInheritedMainClassAndLibraries()
    {
        LayersSample sample;
        const auto java = makeJava(sample.temp);
        GameLauncher launcher;
        QSignalSpy phases(&launcher, &GameLauncher::phaseChanged);
        launcher.start({sample.profileDirectory, java, QStringLiteral("Tester"),
                        sample.temp.filePath("instance")});
        for (int attempt = 0; attempt < 100 && phases.isEmpty(); ++attempt) QTest::qWait(50);
        QVERIFY(!phases.isEmpty());
        const auto command = launcher.commandLine();
        QVERIFY2(command.contains(QStringLiteral(
                     "net.fabricmc.loader.impl.launch.knot.KnotClient")),
                 qPrintable(command));
        QVERIFY(command.contains(QStringLiteral("fabric-loader-0.20.1.jar")));
        QVERIFY(command.contains(QStringLiteral("1.20.1.jar")));
        // 加载器 profile 的 ${library_directory} 由合并后的启动上下文提供。
        QVERIFY2(command.contains(QStringLiteral("-Dlib=")
                                  + QDir::toNativeSeparators(sample.gameRoot + "/libraries")),
                 qPrintable(command));
        launcher.stop();

        QFile::remove(sample.gameRoot + "/libraries/net/fabricmc/fabric-loader/0.20.1/"
                                          "fabric-loader-0.20.1.jar");
        GameLauncher missing;
        QSignalSpy failures(&missing, &GameLauncher::phaseChanged);
        missing.start({sample.profileDirectory, java, QStringLiteral("Tester"),
                       sample.temp.filePath("instance2")});
        QVERIFY(!missing.running());
        QVERIFY(!failures.isEmpty());
        const auto detail = failures.last().at(1).toString();
        QVERIFY2(detail.contains(QStringLiteral("启动所需文件缺失")), qPrintable(detail));
        QVERIFY2(detail.contains(QStringLiteral("fabric-loader")), qPrintable(detail));
    }
};

QTEST_MAIN(TestLayers)
#include "tst_layers.moc"
