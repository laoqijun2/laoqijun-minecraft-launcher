#include "instances.h"
#include "launch.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

// 实例只读写本地文件：本测试工程不链接 Qt Network，因此这条路径不可能依赖网络。
#ifdef QT_NETWORK_LIB
#error "游戏实例的测试不应链接 Qt Network"
#endif

namespace {
const QByteArray versionJson = R"({
    "id":"1.20.1","type":"release","mainClass":"net.minecraft.client.main.Main",
    "arguments":{
      "jvm":["-Djava.library.path=${natives_directory}","-cp","${classpath}"],
      "game":["--username","${auth_player_name}","--version","${version_name}",
              "--gameDir","${game_directory}","--assetsDir","${assets_root}",
              "--assetIndex","${assets_index_name}","--uuid","${auth_uuid}",
              "--accessToken","${access_token}"]
    },
    "javaVersion":{"majorVersion":17},
    "downloads":{"client":{"size":3}},
    "assetIndex":{"id":"5","size":3},
    "libraries":[{"name":"org.lwjgl:lwjgl:3.3.1",
                  "downloads":{"artifact":{"path":"org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1.jar","size":3}}}]
})";

void putFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("fixture file could not be written");
}

QByteArray fileContents(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// 目录树中每个文件的相对路径与大小，用于核对共享内容没有被复制或删除。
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

QStringList dirEntries(const QString &path)
{
    return QDir(path).entryList(QStringList(),
                                QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
}

QString capturedArgument(const QString &capture, const QString &option)
{
    const auto args = QString::fromUtf8(fileContents(capture + "/args.txt"))
                          .split('\n', Qt::SkipEmptyParts);
    const auto index = args.indexOf(option);
    return index < 0 ? QString() : args.value(index + 1);
}

LaunchPhase waitForPhase(QSignalSpy &spy, LaunchPhase wanted, int timeout = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeout) {
        for (const auto &arguments : spy) {
            if (arguments.first().value<LaunchPhase>() == wanted) return wanted;
        }
        QTest::qWait(20);
    }
    return LaunchPhase::Preparing;
}

struct Launched {
    bool started = false;
    QString gameDir;
    QString cwd;
};

Launched launchOnce(const GameInstance &instance, const QString &capture)
{
    QDir().mkpath(capture);
    QFile::remove(capture + "/args.txt");
    QFile::remove(capture + "/cwd.txt");
    qputenv("CAPTURE", capture.toUtf8());
    GameLauncher launcher;
    QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
    launcher.start({instance.versionDirectory, instance.javaExecutable,
                    QStringLiteral("Steve"), instance.directory});
    Launched result;
    result.started = waitForPhase(spy, LaunchPhase::Running) == LaunchPhase::Running;
    launcher.stop();
    waitForPhase(spy, LaunchPhase::Exited, 2000);
    result.gameDir = capturedArgument(capture, "--gameDir");
    result.cwd = QString::fromUtf8(fileContents(capture + "/cwd.txt"));
    return result;
}

struct Fixture {
    QTemporaryDir temp;
    QString game = temp.filePath("游戏");
    QString version = game + "/versions/1.20.1";
    QString java = temp.filePath("launcher-java/bin/java");
    QString capture = temp.filePath("capture");
    QString storeFile = temp.filePath("数据/instances.json");

    Fixture()
    {
        putFile(version + "/1.20.1.json", versionJson);
        putFile(version + "/1.20.1.jar", "abc");
        putFile(game + "/libraries/org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1.jar", "lib");
        putFile(game + "/assets/indexes/5.json", "{}");
        putFile(java, "#!/bin/sh\n"
                      "printf '%s\\n' \"$@\" > \"$CAPTURE/args.txt\"\n"
                      "printf '%s' \"$PWD\" > \"$CAPTURE/cwd.txt\"\n"
                      "printf 'Setting user: Steve\\n'\n"
                      "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n");
        QFile::setPermissions(java, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                        | QFileDevice::ExeOwner);
    }

    InstanceRequest request(const QString &name = QStringLiteral("生存")) const
    {
        return {version, name, java};
    }

    QMap<QString, qint64> gameSizes() const { return treeSizes(game); }
};

QString sha256Hex(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

// 组件 JAR 的固定缓存位置：<instanceDir>/.launcher/components/blobs/<sha256>.jar。
QString putBlob(const QString &instanceDirectory, const QByteArray &bytes)
{
    const auto hash = sha256Hex(bytes);
    putFile(instanceDirectory + "/.launcher/components/blobs/" + hash + ".jar", bytes);
    return hash;
}

QByteArray forgeVersionJson(const QString &id = QStringLiteral("1.20.1-forge-47.2.0"))
{
    return QJsonDocument(QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("type"), QStringLiteral("release")},
        {QStringLiteral("mainClass"), QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher")},
        {QStringLiteral("inheritsFrom"), QStringLiteral("1.20.1")},
        {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("game"),
            QJsonArray{QStringLiteral("--fml.forgeVersion"), QStringLiteral("47.2.0")}}}},
        {QStringLiteral("libraries"), QJsonArray{QJsonObject{{QStringLiteral("name"),
            QStringLiteral("net.minecraftforge:fmlloader:1.20.1-47.2.0")}}}},
    }).toJson();
}

QByteArray optiFineVersionJson(const QString &game, const QString &build)
{
    const auto fullId = game + QStringLiteral("-OptiFine_") + build;
    return QJsonDocument(QJsonObject{
        {QStringLiteral("id"), fullId},
        {QStringLiteral("inheritsFrom"), game},
        {QStringLiteral("mainClass"), QStringLiteral("net.minecraft.launchwrapper.Launch")},
        {QStringLiteral("libraries"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("optifine:OptiFine:") + game + QLatin1Char('_') + build}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("optifine:launchwrapper-of:2.3")}}}},
        {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("game"),
            QJsonArray{QStringLiteral("--tweakClass"), QStringLiteral("optifine.OptiFineTweaker")}}}},
    }).toJson();
}

QString installForgeLayer(const Fixture &fixture)
{
    const auto directory = fixture.game + QStringLiteral("/versions/1.20.1-forge-47.2.0");
    putFile(directory + "/1.20.1-forge-47.2.0.json", forgeVersionJson());
    return directory;
}

QString installOptiFineLayer(const Fixture &fixture, const QString &build = QStringLiteral("HD_U_I6"))
{
    const auto id = QStringLiteral("1.20.1-OptiFine_") + build;
    const auto directory = fixture.game + QStringLiteral("/versions/") + id;
    putFile(directory + '/' + id + QStringLiteral(".json"), optiFineVersionJson(QStringLiteral("1.20.1"), build));
    putFile(directory + '/' + id + QStringLiteral(".jar"), "optifine client");
    return directory;
}
}

class InstanceTests : public QObject {
    Q_OBJECT

private slots:
    void listsTwoDistinctInstancesOfTheSameVersion()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        QVERIFY(store.instances().isEmpty());
        QVERIFY(!store.hasSelection());

        QString error;
        const auto survival = store.create(fixture.request(QStringLiteral("生存")), &error);
        QVERIFY2(survival.isValid(), qPrintable(error));
        const auto creative = store.create(fixture.request(QStringLiteral("创造")), &error);
        QVERIFY2(creative.isValid(), qPrintable(error));

        QCOMPARE(store.instances().size(), 2);
        QCOMPARE(survival.gameVersion, QStringLiteral("1.20.1"));
        QCOMPARE(creative.gameVersion, survival.gameVersion);
        QCOMPARE(survival.versionDirectory, QDir(fixture.version).absolutePath());
        QVERIFY(survival.id != creative.id);
        QCOMPARE(survival.name, QStringLiteral("生存"));
        QCOMPARE(creative.name, QStringLiteral("创造"));
        QVERIFY(survival.directory != creative.directory);
        QVERIFY(survival.directory.startsWith(store.instancesRoot() + '/'));
        QVERIFY(creative.directory.startsWith(store.instancesRoot() + '/'));

        // 每个实例一个目录，含可写的 saves/mods/config。
        for (const auto &instance : store.instances()) {
            QVERIFY2(QFileInfo(instance.directory).isDir(), qPrintable(instance.directory));
            QCOMPARE(dirEntries(instance.directory), QStringList({"config", "mods", "saves"}));
            QVERIFY(QFileInfo(instance.savesDirectory()).isDir());
            QVERIFY(QFileInfo(instance.modsDirectory()).isDir());
            QVERIFY(QFileInfo(instance.configDirectory()).isDir());
            QCOMPARE(instance.savesDirectory(), instance.directory + "/saves");
        }

        // 新建的实例成为当前选择；元数据写入应用数据目录。
        QCOMPARE(store.selected().id, creative.id);
        QVERIFY(store.hasSelection());
        QVERIFY(QFileInfo(store.filePath()).isFile());
    }

    void eachInstanceOwnsItsWritableContent()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto first = store.create(fixture.request(QStringLiteral("生存")));
        const auto second = store.create(fixture.request(QStringLiteral("创造")));
        QVERIFY(first.isValid());
        QVERIFY(second.isValid());

        putFile(first.savesDirectory() + "/world/level.dat", "first-world");
        putFile(first.modsDirectory() + "/journey.jar", "first-mods");
        putFile(first.configDirectory() + "/options.json", "first-options");
        putFile(second.savesDirectory() + "/world/level.dat", "second-world");
        putFile(second.modsDirectory() + "/journey.jar", "second-mods");
        putFile(second.configDirectory() + "/options.json", "second-options");

        // 修改一个实例的存档、模组和配置，另一实例的对应内容不变。
        QCOMPARE(fileContents(first.savesDirectory() + "/world/level.dat"),
                 QByteArray("first-world"));
        QCOMPARE(fileContents(second.savesDirectory() + "/world/level.dat"),
                 QByteArray("second-world"));
        QCOMPARE(fileContents(first.modsDirectory() + "/journey.jar"), QByteArray("first-mods"));
        QCOMPARE(fileContents(second.modsDirectory() + "/journey.jar"), QByteArray("second-mods"));
        QCOMPARE(fileContents(first.configDirectory() + "/options.json"),
                 QByteArray("first-options"));
        QCOMPARE(fileContents(second.configDirectory() + "/options.json"),
                 QByteArray("second-options"));
    }

    void sharedResourcesAndJavaAreReusedWithoutDownload()
    {
        Fixture fixture;
        const auto sharedBefore = fixture.gameSizes();
        InstanceStore store(fixture.storeFile);
        const auto first = store.create(fixture.request(QStringLiteral("生存")));
        const auto second = store.create(fixture.request(QStringLiteral("创造")));
        QVERIFY(first.isValid());
        QVERIFY(second.isValid());

        // 创建实例不复制共享的游戏资源，也不改写原游戏目录。
        QCOMPARE(fixture.gameSizes(), sharedBefore);
        QCOMPARE(first.gameRoot, QDir(fixture.game).absolutePath());
        QCOMPARE(second.gameRoot, first.gameRoot);
        QCOMPARE(first.versionDirectory, second.versionDirectory);
        QCOMPARE(first.assetsDirectory(), first.gameRoot + "/assets");
        QCOMPARE(first.librariesDirectory(), first.gameRoot + "/libraries");
        QVERIFY(QFileInfo(first.assetsDirectory() + "/indexes/5.json").isFile());
        QVERIFY(QFileInfo(first.librariesDirectory()
                          + "/org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1.jar").isFile());
        for (const auto &instance : {first, second}) {
            QVERIFY(!QFileInfo::exists(instance.directory + "/assets"));
            QVERIFY(!QFileInfo::exists(instance.directory + "/libraries"));
            QVERIFY(!QFileInfo::exists(instance.directory + "/versions"));
        }

        // 兼容 Java 是启动器管理的同一份运行时，两个实例共享，不复制、不重复取得。
        QCOMPARE(first.javaExecutable, QFileInfo(fixture.java).absoluteFilePath());
        QCOMPARE(second.javaExecutable, first.javaExecutable);
        QVERIFY(QFileInfo(first.javaExecutable).isFile());
        QVERIFY(!QFileInfo::exists(first.directory + "/java"));
    }

    void restartRestoresBothInstancesAndLaunchesTheChosenOne()
    {
        Fixture fixture;
        QString error;
        InstanceStore store(fixture.storeFile);
        const auto first = store.create(fixture.request(QStringLiteral("生存")), &error);
        const auto second = store.create(fixture.request(QStringLiteral("创造")), &error);
        QVERIFY2(first.isValid() && second.isValid(), qPrintable(error));
        QVERIFY2(store.select(first.id, &error), qPrintable(error));
        putFile(first.savesDirectory() + "/world/level.dat", "survival-world");

        // 重启后两个实例都还在，继续用上次选择的实例启动。
        InstanceStore restarted(store.filePath());
        QCOMPARE(restarted.instances().size(), 2);
        QCOMPARE(restarted.selected().id, first.id);
        QCOMPARE(restarted.instance(first.id).savesDirectory(), first.savesDirectory());
        QCOMPARE(restarted.instance(second.id).directory, second.directory);

        auto launched = launchOnce(restarted.selected(), fixture.capture);
        QVERIFY2(launched.started, "重启后应能启动上次选择的实例");
        QCOMPARE(launched.gameDir, first.directory);
        QCOMPARE(launched.cwd, first.directory);

        // 改选另一实例并再次重启，启动命令改用它的可写目录。
        QVERIFY2(restarted.select(second.id, &error), qPrintable(error));
        InstanceStore again(restarted.filePath());
        QCOMPARE(again.selected().id, second.id);
        QCOMPARE(again.selected().name, QStringLiteral("创造"));
        launched = launchOnce(again.selected(), fixture.capture);
        QVERIFY2(launched.started, "切换实例后应能启动它");
        QCOMPARE(launched.gameDir, second.directory);
        QVERIFY(launched.gameDir != first.directory);
        QCOMPARE(launched.cwd, second.directory);
    }

    void deletingOneInstanceKeepsTheSharedContentAndTheOtherUsable()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto first = store.create(fixture.request(QStringLiteral("生存")));
        const auto second = store.create(fixture.request(QStringLiteral("创造")));
        QVERIFY(first.isValid());
        QVERIFY(second.isValid());
        putFile(first.savesDirectory() + "/world/level.dat", "to-be-deleted");
        putFile(second.savesDirectory() + "/world/level.dat", "kept");
        const auto sharedBefore = fixture.gameSizes();
        QVERIFY(store.select(first.id));

        QString error;
        QVERIFY2(store.remove(first.id, &error), qPrintable(error));
        QCOMPARE(store.instances().size(), 1);
        QVERIFY(!store.instance(first.id).isValid());
        QVERIFY(!QFileInfo::exists(first.directory));
        QVERIFY(!store.hasSelection());

        // 只删除实例自己的目录：共享资源、Java 和另一实例的存档都保留。
        QCOMPARE(fixture.gameSizes(), sharedBefore);
        QVERIFY(QFileInfo(first.versionDirectory).isDir());
        QVERIFY(QFileInfo(second.assetsDirectory()).isDir());
        QVERIFY(QFileInfo(second.librariesDirectory()).isDir());
        QVERIFY(QFileInfo(second.javaExecutable).isFile());
        QCOMPARE(fileContents(second.savesDirectory() + "/world/level.dat"),
                 QByteArray("kept"));

        // 剩余实例仍可启动，启动目录仍是它自己的可写目录。
        const auto launched = launchOnce(store.instance(second.id), fixture.capture);
        QVERIFY2(launched.started, "删除另一实例后剩余实例应仍能启动");
        QCOMPARE(launched.gameDir, second.directory);
        QCOMPARE(fixture.gameSizes(), sharedBefore);

        // 删除最后一个实例也只删它自己的目录；共享内容不因无人引用而消失。
        QVERIFY2(store.remove(second.id, &error), qPrintable(error));
        QVERIFY(store.instances().isEmpty());
        QVERIFY(!QFileInfo::exists(second.directory));
        QCOMPARE(fixture.gameSizes(), sharedBefore);
        QVERIFY(QFileInfo(second.javaExecutable).isFile());
        QVERIFY(QFileInfo(second.versionDirectory + "/1.20.1.jar").isFile());
    }

    void duplicateNamesGetDistinctIdentities()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        QString error;
        const auto first = store.create(fixture.request(QStringLiteral("生存")), &error);
        const auto second = store.create(fixture.request(QStringLiteral("生存")), &error);
        QVERIFY2(first.isValid() && second.isValid(), qPrintable(error));
        QCOMPARE(first.name, QStringLiteral("生存"));
        QCOMPARE(second.name, QStringLiteral("生存 2"));
        QVERIFY(first.id != second.id);
        QVERIFY(first.directory != second.directory);
        QCOMPARE(store.instances().size(), 2);

        const auto unnamed = store.create({fixture.version, QString(), fixture.java}, &error);
        QVERIFY2(unnamed.isValid(), qPrintable(error));
        QCOMPARE(unnamed.name, QStringLiteral("1.20.1"));
    }

    void invalidRequestsLeaveStoredStateUnchanged()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto good = store.create(fixture.request(QStringLiteral("生存")));
        QVERIFY(good.isValid());
        const auto storedCount = store.instances().size();
        const auto chosen = store.selected().id;
        QString error;

        const auto missingJava = store.create(
            {fixture.version, QStringLiteral("无 Java"), fixture.temp.filePath("nope")}, &error);
        QVERIFY(!missingJava.isValid());
        QVERIFY(!error.isEmpty());
        QCOMPARE(store.instances().size(), storedCount);

        const auto loose = store.create(
            {fixture.temp.filePath("松散目录"), QStringLiteral("松散"), fixture.java}, &error);
        QVERIFY(!loose.isValid());
        QVERIFY(!error.isEmpty());
        QCOMPARE(store.instances().size(), storedCount);

        const auto badName = store.create(
            {fixture.version, QStringLiteral("非法\n名字"), fixture.java}, &error);
        QVERIFY(!badName.isValid());
        QCOMPARE(store.instances().size(), storedCount);

        QVERIFY(!store.select(QStringLiteral("missing"), &error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(store.selected().id, chosen);
        QVERIFY(!store.remove(QStringLiteral("missing"), &error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(store.instances().size(), storedCount);
    }

    void javaDesignationAppliesToTheChosenInstanceAndSurvivesRestart()
    {
        Fixture fixture;
        // 另一个手动取得的运行时，只指定给其中一个实例。
        const auto assigned = fixture.temp.filePath("手动 JDK/bin/java");
        putFile(assigned, "#!/bin/sh\nexit 0\n");
        QFile::setPermissions(assigned, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                           | QFileDevice::ExeOwner);
        InstanceStore store(fixture.storeFile);
        const auto survival = store.create(fixture.request(QStringLiteral("生存")));
        const auto creative = store.create(fixture.request(QStringLiteral("创造")));
        QVERIFY(survival.isValid() && creative.isValid());
        QVERIFY(!survival.hasJavaChoice());
        QVERIFY(QFileInfo(fixture.java).isFile());

        QString error;
        QVERIFY2(store.designateJava(survival.id, assigned, &error), qPrintable(error));
        const auto designated = store.instance(survival.id);
        QCOMPARE(designated.javaChoice, QFileInfo(assigned).absoluteFilePath());
        QCOMPARE(designated.javaExecutable, QFileInfo(assigned).absoluteFilePath());
        // 只有目标实例改变：另一个实例仍跟随原来的运行时，检查用的 Java 文件没被改动。
        QVERIFY(!store.instance(creative.id).hasJavaChoice());
        QCOMPARE(store.instance(creative.id).javaExecutable,
                 QFileInfo(fixture.java).absoluteFilePath());
        QVERIFY(QFileInfo(fixture.java).isFile());

        // 重启后指定仍生效，另一个实例仍没有指定。
        InstanceStore restarted(store.filePath());
        QCOMPARE(restarted.instance(survival.id).javaChoice,
                 QFileInfo(assigned).absoluteFilePath());
        QVERIFY(!restarted.instance(creative.id).hasJavaChoice());
        QCOMPARE(restarted.instance(creative.id).javaExecutable,
                 QFileInfo(fixture.java).absoluteFilePath());

        // 取消指定回到跟随检查结果：最后实际使用的运行时保留，另一个实例不受影响。
        QVERIFY2(restarted.clearJavaDesignation(survival.id, &error), qPrintable(error));
        QVERIFY(!restarted.instance(survival.id).hasJavaChoice());
        QCOMPARE(restarted.instance(survival.id).javaExecutable,
                 QFileInfo(assigned).absoluteFilePath());
        QVERIFY(!restarted.instance(creative.id).hasJavaChoice());
        // 取消指定可以重复调用，结果保持「未指定」。
        QVERIFY(restarted.clearJavaDesignation(survival.id, &error));
        QVERIFY(!restarted.instance(survival.id).hasJavaChoice());
    }

    void invalidJavaDesignationLeavesStoredSettingsUnchanged()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto first = store.create(fixture.request(QStringLiteral("生存")));
        const auto second = store.create(fixture.request(QStringLiteral("创造")));
        QVERIFY(first.isValid() && second.isValid());
        const auto before = fileContents(store.filePath());
        QString error;

        // 运行时文件不存在或实例不存在时不记录指定，也不改写元数据。
        QVERIFY(!store.designateJava(first.id, fixture.temp.filePath("不存在/java"), &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!store.designateJava(QStringLiteral("missing"), fixture.java, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!store.instance(first.id).hasJavaChoice());
        QCOMPARE(store.instance(first.id).javaExecutable,
                 QFileInfo(fixture.java).absoluteFilePath());
        QCOMPARE(fileContents(store.filePath()), before);
        error.clear();
        QVERIFY(store.clearJavaDesignation(second.id, &error));
        QVERIFY(error.isEmpty());
        QCOMPARE(fileContents(store.filePath()), before);
    }

    void metadataWithoutJavaDesignationStillLoadsAndUpgrades()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto instance = store.create(fixture.request(QStringLiteral("生存")));
        QVERIFY(instance.isValid());
        // 旧版本的实例文件没有 javaChoice 字段（schema 1）：仍能读入，视为未指定。
        const QJsonObject entry{
            {"id", "1.20.1-old"}, {"name", "旧实例"}, {"version", "1.20.1"},
            {"versionDirectory", QDir(fixture.version).absolutePath()},
            {"gameRoot", QDir(fixture.game).absolutePath()},
            {"javaExecutable", QFileInfo(fixture.java).absoluteFilePath()}};
        putFile(store.filePath(), QJsonDocument(QJsonObject{
            {"schema", 1}, {"selected", "1.20.1-old"},
            {"instances", QJsonArray{entry}}}).toJson());

        InstanceStore loaded(store.filePath());
        QCOMPARE(loaded.instances().size(), 1);
        const auto old = loaded.instance(QStringLiteral("1.20.1-old"));
        QVERIFY(old.isValid());
        QVERIFY(!old.hasJavaChoice());
        QCOMPARE(old.javaExecutable, QFileInfo(fixture.java).absoluteFilePath());

        // 指定后按新格式写回：再次读入仍保留指定，旧实例的其他设置不变。
        QString error;
        QVERIFY2(loaded.designateJava(old.id, fixture.java, &error), qPrintable(error));
        InstanceStore upgraded(loaded.filePath());
        QCOMPARE(upgraded.instance(old.id).javaChoice,
                 QFileInfo(fixture.java).absoluteFilePath());
        QCOMPARE(upgraded.instance(old.id).gameVersion, QStringLiteral("1.20.1"));
    }

    void handEditedMetadataCannotReachOutsideTheInstanceRoot()
    {
        Fixture fixture;
        const auto gameBefore = fixture.gameSizes();
        InstanceStore store(fixture.storeFile);
        QVERIFY(store.create(fixture.request(QStringLiteral("生存"))).isValid());

        // 手改元数据：一个可接受的 id 附带伪造的 directory，另一个 id 试图越界。
        const QJsonObject tampered{
            {"id", "1.20.1-tampered"}, {"name", "被改过的实例"},
            {"version", "1.20.1"},
            {"directory", fixture.game},
            {"versionDirectory", fixture.version},
            {"gameRoot", fixture.game},
            {"javaExecutable", fixture.java}};
        const QJsonObject traversing{
            {"id", "../游戏"}, {"name", "越界"}, {"version", "1.20.1"},
            {"versionDirectory", fixture.version}, {"gameRoot", fixture.game},
            {"javaExecutable", fixture.java}};
        putFile(store.filePath(), QJsonDocument(QJsonObject{
            {"schema", 1}, {"selected", "1.20.1-tampered"},
            {"instances", QJsonArray{tampered, traversing}}}).toJson());

        InstanceStore loaded(store.filePath());
        QCOMPARE(loaded.instances().size(), 1);
        QCOMPARE(loaded.selected().id, QStringLiteral("1.20.1-tampered"));
        // 实例目录只由实例根目录和 id 推导，不采信元数据里的 directory。
        QCOMPARE(loaded.selected().directory,
                 loaded.instancesRoot() + "/1.20.1-tampered");
        QVERIFY(loaded.selected().directory != fixture.game);

        QString error;
        QVERIFY2(loaded.remove(QStringLiteral("1.20.1-tampered"), &error), qPrintable(error));
        QCOMPARE(fixture.gameSizes(), gameBefore);
        QVERIFY(QFileInfo(fixture.version + "/1.20.1.jar").isFile());
        QVERIFY(!QFileInfo::exists(fixture.game + "/1.20.1-tampered"));
    }

    void migrateLegacyThenMoveManagedResources()
    {
        Fixture f;
        const auto old = f.temp.filePath("数据/instances");
        const auto game = f.temp.filePath("数据/game");
        QVERIFY(QDir().mkpath(old));
        InstanceStore store(f.storeFile);
        QVERIFY(store.needsMigration());
        QCOMPARE(store.instancesRoot(), old);
        QCOMPARE(store.managedGameRoot(), game);
        const auto external = store.create(f.request());
        const auto imported = old + "/.games/other/versions/other";
        putFile(imported + "/other.jar", "mod");
        const auto local = store.create({imported, "local", f.java});
        QVERIFY(local.isValid() && external.isValid());
        putFile(local.savesDirectory() + "/world", "one");
        putFile(external.savesDirectory() + "/world", "two");
        QVERIFY(store.load());
        QVERIFY(store.needsMigration());
        QString error;
        QVERIFY2(store.relocate(game, &error), qPrintable(error));
        QVERIFY(!InstanceStore(f.storeFile).needsMigration());
        const auto version = game + "/versions/v";
        putFile(version + "/v.jar", "game");
        putFile(game + "/assets/indexes/a", "index");
        putFile(game + "/libraries/lib", "lib");
        putFile(game + "/unrelated/file", "skip");
        const auto managed = store.create({version, "managed", f.java});
        QVERIFY(managed.isValid());
        InstanceStore worker(f.storeFile);
        const auto target = f.temp.filePath("新游戏");
        QVERIFY2(worker.relocate(target, &error), qPrintable(error));
        QVERIFY(store.load());
        QCOMPARE(store.managedGameRoot(), target);
        QCOMPARE(InstanceStore(f.storeFile).instancesRoot(), target + "/instances");
        QCOMPARE(store.selected().versionDirectory, target + "/versions/v");
        QCOMPARE(store.selected().gameRoot, target);
        QCOMPARE(store.selected().javaExecutable, f.java);
        QCOMPARE(store.instance(external.id).versionDirectory, f.version);
        const auto moved = store.instance(local.id);
        QCOMPARE(moved.gameRoot, target + "/instances/.games/other");
        QCOMPARE(fileContents(moved.versionDirectory + "/other.jar"), "mod");
        QCOMPARE(fileContents(moved.savesDirectory() + "/world"), "one");
        QCOMPARE(fileContents(store.instance(external.id).savesDirectory() + "/world"), "two");
        QCOMPARE(fileContents(local.savesDirectory() + "/world"), "one");
        QCOMPARE(fileContents(target + "/assets/indexes/a"), "index");
        QCOMPARE(fileContents(target + "/libraries/lib"), "lib");
        QVERIFY(!QFileInfo::exists(target + "/unrelated"));
        QVERIFY(store.create(f.request()).directory.startsWith(target + "/instances/"));
    }

    void freshStoreRejectsExistingResourcesAndRestoresCustomRoot()
    {
        Fixture f;
        const auto target = f.temp.filePath("custom");
        InstanceStore store(f.storeFile);
        QVERIFY(!store.needsMigration());
        putFile(target + "/versions/v/file", "original");
        QVERIFY(!store.relocate(target));
        QVERIFY(!QFileInfo::exists(f.storeFile));
        const auto clean = f.temp.filePath("empty");
        QVERIFY(store.relocate(clean));
        QCOMPARE(InstanceStore(f.storeFile).managedGameRoot(), clean);
        QCOMPARE(fileContents(target + "/versions/v/file"), "original");
        putFile(f.storeFile, "{broken");
        QVERIFY(!store.load());
        QCOMPARE(store.managedGameRoot(), clean);
        QVERIFY(!store.relocate(f.temp.filePath("another")));
    }

    void legacyRedirectsNeverPointBackAtBackup()
    {
#ifdef Q_OS_WIN
        QSKIP("旧版 Windows 游戏使用真实目录");
#else
        Fixture f;
        InstanceStore store(f.storeFile);
        const auto game = store.managedGameRoot();
        const auto version = game + "/versions/v";
        putFile(version + "/v.jar", "game");
        const auto item = store.create({version, "legacy", f.java});
        QVERIFY(item.isValid());
        const auto redirect = item.directory + "/.launcher/legacy-home/.minecraft";
        QVERIFY(QDir().mkpath(QFileInfo(redirect).absolutePath()));
        QVERIFY(QFile::link(item.directory, redirect));
        const auto object = game + "/assets/objects/ab/abc";
        putFile(object, "sound");
        QVERIFY(QDir().mkpath(item.directory + "/resources"));
        QVERIFY(QFile::link(object, item.directory + "/resources/sound"));
        const auto target = f.temp.filePath("moved");
        QString error;
        QVERIFY2(store.relocate(target, &error), qPrintable(error));
        const auto moved = store.selected().directory;
        QCOMPARE(QFileInfo(moved + "/.launcher/legacy-home/.minecraft").symLinkTarget(), moved);
        QCOMPARE(QFileInfo(moved + "/resources/sound").symLinkTarget(), target + "/assets/objects/ab/abc");
        QCOMPARE(fileContents(moved + "/resources/sound"), "sound");
        QCOMPARE(QFileInfo(redirect).symLinkTarget(), item.directory);
#endif
    }

    void unavailableCustomRootIsNotRecreated()
    {
        Fixture f;
        InstanceStore store(f.storeFile);
        const auto root = f.temp.filePath("external");
        QVERIFY(store.relocate(root));
        const auto index = fileContents(f.storeFile);
        QVERIFY(QDir().rename(root, root + "-offline"));
        QString error;
        QVERIFY(!store.create(f.request(), &error).isValid());
        QVERIFY(!error.isEmpty());
        QVERIFY(!QFileInfo::exists(root));
        QVERIFY(!store.relocate(f.temp.filePath("other")));
        QCOMPARE(fileContents(f.storeFile), index);
    }

    void unsafeMovesPreserveIndexAndOriginals()
    {
        Fixture f;
        InstanceStore store(f.storeFile);
        const auto item = store.create(f.request());
        QVERIFY(item.isValid());
        const auto index = fileContents(f.storeFile);
        const auto target = f.temp.filePath("new");
        const auto game = store.managedGameRoot();
        QVERIFY(!store.relocate(game));
        QVERIFY(!store.relocate(game + "/child"));
        QVERIFY(!store.relocate(f.temp.path()));
        putFile(target + "/instances/keep", "keep");
        QVERIFY(!store.relocate(target));
        QCOMPARE(fileContents(target + "/instances/keep"), "keep");
        QVERIFY(QFile::link(f.java, item.directory + "/link"));
        QVERIFY(!store.relocate(target + "2"));
        QCOMPARE(fileContents(f.storeFile), index);
        QVERIFY(QFile::remove(item.directory + "/link"));
        putFile(f.storeFile, "{broken");
        QVERIFY(!store.load());
        QVERIFY(!store.relocate(target + "3"));
        QCOMPARE(fileContents(f.storeFile), "{broken");
        QCOMPARE(store.managedGameRoot(), game);
    }

    // schema 3：分组、图标、备注与检查开关可局部更新并持久化；旧索引按默认值兼容读取。
    void groupIconNotesAndCheckSwitchesRoundTrip()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        InstanceRequest request = fixture.request(QStringLiteral("模组"));
        request.group = QStringLiteral("冒险");
        request.icon = QStringLiteral("grass");
        const auto created = store.create(request);
        QVERIFY(created.isValid());
        QCOMPARE(created.group, QStringLiteral("冒险"));
        QCOMPARE(created.icon, QStringLiteral("grass"));
        QCOMPARE(created.notes, QString());
        QVERIFY(created.useGlobalChecks);
        QVERIFY(created.verifyGame);
        QVERIFY(created.verifyJava);

        const auto java = QFileInfo(fixture.java).absoluteFilePath();
        GameInstance values = created;
        values.name = QStringLiteral("模组生存");
        values.group = QStringLiteral(" 冒险 ");
        values.icon = QStringLiteral("pickaxe");
        values.notes = QStringLiteral("第一行\n第二行");
        values.useGlobalChecks = false;
        values.verifyGame = false;
        values.verifyJava = true;
        values.javaChoice = java;
        QString error;
        QVERIFY2(store.update(created.id, values, &error), qPrintable(error));
        InstanceStore reloaded(fixture.storeFile);
        reloaded.load();
        const auto saved = reloaded.instance(created.id);
        QCOMPARE(saved.name, QStringLiteral("模组生存"));
        QCOMPARE(saved.group, QStringLiteral("冒险")); // 去除首尾空白
        QCOMPARE(saved.icon, QStringLiteral("pickaxe"));
        QCOMPARE(saved.notes, QStringLiteral("第一行\n第二行"));
        QVERIFY(!saved.useGlobalChecks);
        QVERIFY(!saved.verifyGame);
        QVERIFY(saved.verifyJava);
        QCOMPARE(saved.javaChoice, java);
        QCOMPARE(saved.javaExecutable, java);
        const auto json = QJsonDocument::fromJson(fileContents(fixture.storeFile)).object();
        QCOMPARE(json.value("schema").toInt(), 4);
        const auto entry = json.value("instances").toArray().first().toObject();
        QCOMPARE(entry.value("group").toString(), QStringLiteral("冒险"));
        QCOMPARE(entry.value("icon").toString(), QStringLiteral("pickaxe"));
        QCOMPARE(entry.value("notes").toString(), QStringLiteral("第一行\n第二行"));
        QCOMPARE(entry.value("useGlobalChecks").toBool(true), false);
        QCOMPARE(entry.value("verifyGame").toBool(true), false);
        QCOMPARE(entry.value("verifyJava").toBool(false), true);

        // 空串取消 Java 指定：保留最后生效的运行时记录。
        values.javaChoice.clear();
        QVERIFY(store.update(created.id, values, &error));
        reloaded.load();
        QVERIFY(reloaded.instance(created.id).javaChoice.isEmpty());
        QCOMPARE(reloaded.instance(created.id).javaExecutable, java);

        // 图标也支持绝对图片路径（实例窗口按图片显示）。
        auto withImage = reloaded.instance(created.id);
        withImage.icon = QStringLiteral("/tmp/custom-icon.png");
        QVERIFY2(store.update(created.id, withImage, &error), qPrintable(error));
        reloaded.load();
        QCOMPARE(reloaded.instance(created.id).icon, QStringLiteral("/tmp/custom-icon.png"));

        // 非法值被拒绝且不改动已有记录。
        auto bad = reloaded.instance(created.id);
        bad.name = QStringLiteral("  ");
        QVERIFY(!store.update(created.id, bad, &error));
        QVERIFY(error.contains(QStringLiteral("实例名")));
        bad = reloaded.instance(created.id);
        bad.icon = QStringLiteral("a/b");
        QVERIFY(!store.update(created.id, bad, &error));
        bad = reloaded.instance(created.id);
        bad.notes = QString(10001, 'x');
        QVERIFY(!store.update(created.id, bad, &error));
        bad = reloaded.instance(created.id);
        bad.javaChoice = fixture.temp.filePath("nope/java");
        QVERIFY(!store.update(created.id, bad, &error));
        QVERIFY(!store.update(QStringLiteral("missing"), bad, &error));
        reloaded.load();
        QCOMPARE(reloaded.instance(created.id).name, QStringLiteral("模组生存"));
        QCOMPARE(reloaded.instance(created.id).notes, QStringLiteral("第一行\n第二行"));
        QCOMPARE(reloaded.instance(created.id).javaExecutable, java);
    }

    void olderIndexesLoadWithDefaultCheckSwitches()
    {
        Fixture fixture;
        const auto gameRoot = QDir(fixture.game).absolutePath();
        // 旧 schema 2 与 1 没有分组/图标/备注/检查开关：读取时用安全默认值，不丢实例。
        for (const int schema : {2, 1}) {
            const QJsonObject entry{{QStringLiteral("id"), QStringLiteral("old-one")},
                                    {QStringLiteral("name"), QStringLiteral("旧实例")},
                                    {QStringLiteral("version"), QStringLiteral("1.20.1")},
                                    {QStringLiteral("versionDirectory"), gameRoot + "/versions/1.20.1"},
                                    {QStringLiteral("gameRoot"), gameRoot},
                                    {QStringLiteral("javaExecutable"), fixture.java},
                                    {QStringLiteral("javaChoice"), QString()}};
            const QJsonObject envelope{{QStringLiteral("schema"), schema},
                                       {QStringLiteral("selected"), QStringLiteral("old-one")},
                                       {QStringLiteral("instances"), QJsonArray{entry}}};
            putFile(fixture.storeFile, QJsonDocument(envelope).toJson());
            InstanceStore store(fixture.storeFile);
            const auto loaded = store.instance(QStringLiteral("old-one"));
            QVERIFY(loaded.isValid());
            QCOMPARE(loaded.name, QStringLiteral("旧实例"));
            QCOMPARE(loaded.group, QString());
            QCOMPARE(loaded.icon, QString());
            QCOMPARE(loaded.notes, QString());
            QVERIFY(loaded.useGlobalChecks);
            QVERIFY(loaded.verifyGame);
            QVERIFY(loaded.verifyJava);
            QCOMPARE(store.selected().id, QStringLiteral("old-one"));
        }
        // 非法/超长的新字段在读取时宽容回落，不因此丢掉整个实例。
        const QJsonObject entry{{QStringLiteral("id"), QStringLiteral("dirty")},
                                {QStringLiteral("name"), QStringLiteral("脏数据")},
                                {QStringLiteral("version"), QStringLiteral("1.20.1")},
                                {QStringLiteral("versionDirectory"), gameRoot + "/versions/1.20.1"},
                                {QStringLiteral("gameRoot"), gameRoot},
                                {QStringLiteral("javaExecutable"), fixture.java},
                                {QStringLiteral("icon"), QStringLiteral("bad/icon")},
                                {QStringLiteral("notes"), QString(12000, 'n')},
                                {QStringLiteral("useGlobalChecks"), QStringLiteral("not-a-bool")}};
        const QJsonObject envelope{{QStringLiteral("schema"), 3},
                                   {QStringLiteral("selected"), QStringLiteral("dirty")},
                                   {QStringLiteral("instances"), QJsonArray{entry}}};
        putFile(fixture.storeFile, QJsonDocument(envelope).toJson());
        InstanceStore dirty(fixture.storeFile);
        const auto quirky = dirty.instance(QStringLiteral("dirty"));
        QVERIFY(quirky.isValid());
        QCOMPARE(quirky.icon, QString());
        QCOMPARE(quirky.notes.size(), 10000);
        QVERIFY(quirky.useGlobalChecks);
    }

    // 组件方案：旧索引没有 components 字段时，从版本层元数据与 mods/ 识别并补齐。
    void componentsCurrentDerivesLegacyInstances()
    {
        Fixture fixture;
        const auto gameRoot = QDir(fixture.game).absolutePath();
        const auto vanillaDirectory = QDir(fixture.version).absolutePath();
        const auto java = QFileInfo(fixture.java).absoluteFilePath();
        const auto entry = [&](const QString &id, const QString &versionDirectory) {
            return QJsonObject{{QStringLiteral("id"), id},
                               {QStringLiteral("name"), QStringLiteral("旧实例 ") + id},
                               {QStringLiteral("version"), QStringLiteral("1.20.1")},
                               {QStringLiteral("versionDirectory"), versionDirectory},
                               {QStringLiteral("gameRoot"), gameRoot},
                               {QStringLiteral("javaExecutable"), java},
                               {QStringLiteral("javaChoice"), QString()}};
        };
        const auto writeLegacy = [&](const QString &id, const QString &versionDirectory) {
            putFile(fixture.storeFile, QJsonDocument(QJsonObject{
                {QStringLiteral("schema"), 3},
                {QStringLiteral("selected"), id},
                {QStringLiteral("instances"), QJsonArray{entry(id, versionDirectory)}}}).toJson());
        };

        // 1) 旧原版实例：基础字段同步，加载器 none，无 OptiFine/补丁。
        writeLegacy(QStringLiteral("legacy-vanilla"), vanillaDirectory);
        InstanceStore store(fixture.storeFile);
        const auto vanilla = store.instance(QStringLiteral("legacy-vanilla"));
        QVERIFY(vanilla.isValid());
        QCOMPARE(vanilla.components.minecraft, QStringLiteral("1.20.1"));
        QCOMPARE(vanilla.components.loader, QStringLiteral("none"));
        QCOMPARE(vanilla.components.loaderVersion, QString());
        QCOMPARE(vanilla.components.versionDirectory, vanillaDirectory);
        QCOMPARE(vanilla.components.javaExecutable, java);
        QVERIFY(vanilla.components.optiFine.isEmpty());
        QVERIFY(vanilla.components.patches.isEmpty());
        QVERIFY(!vanilla.hasPreviousComponents);
        QVERIFY(components::current(vanilla) == vanilla.components);

        // 2) 独立 OptiFine：从版本层元数据识别构建；应用其它组件后迁移为带 components 的索引。
        const auto optifineDirectory = installOptiFineLayer(fixture);
        writeLegacy(QStringLiteral("legacy-optifine"), optifineDirectory);
        InstanceStore optifineStore(fixture.storeFile);
        const auto standalone = optifineStore.instance(QStringLiteral("legacy-optifine"));
        QVERIFY(standalone.isValid());
        QCOMPARE(standalone.components.loader, QStringLiteral("none"));
        QCOMPARE(standalone.components.optiFine, QStringLiteral("HD_U_I6"));
        QVERIFY(standalone.components.optiFineMod.isEmpty());
        QVERIFY(standalone.components.optiFineHash.isEmpty());
        QVERIFY(standalone.components.disabledOptiFine.isEmpty());
        auto plan = components::current(standalone);
        plan.lwjgl = QStringLiteral("3.3.2");
        QString error;
        QVERIFY2(optifineStore.applyComponents(standalone.id, plan, &error), qPrintable(error));
        InstanceStore upgraded(fixture.storeFile);
        const auto saved = upgraded.instance(standalone.id);
        QCOMPARE(saved.components.lwjgl, QStringLiteral("3.3.2"));
        QCOMPARE(saved.components.optiFine, QStringLiteral("HD_U_I6"));
        QCOMPARE(saved.components.optiFineMod, QString());
        QVERIFY(saved.hasPreviousComponents);
        QVERIFY(saved.previousComponents.lwjgl.isEmpty());
        QCOMPARE(QJsonDocument::fromJson(fileContents(fixture.storeFile)).object().value("schema").toInt(), 4);

        // 3) 组合 OptiFine：旧实例 mods/ 里的 OptiFine 模组保守只读识别，不删除、不伪造缓存。
        const auto forgeDirectory = installForgeLayer(fixture);
        const auto instanceDirectory = optifineStore.instancesRoot() + QStringLiteral("/legacy-combo");
        const QByteArray modBytes("legacy-combo-optifine-mod-bytes");
        const auto modName = QStringLiteral("OptiFine-1.20.1_HD_U_I6.jar");
        putFile(instanceDirectory + QStringLiteral("/mods/") + modName, modBytes);
        putFile(instanceDirectory + QStringLiteral("/saves/世界/level.dat"), "saves");
        writeLegacy(QStringLiteral("legacy-combo"), forgeDirectory);
        InstanceStore comboStore(fixture.storeFile);
        const auto combo = comboStore.instance(QStringLiteral("legacy-combo"));
        QVERIFY(combo.isValid());
        QCOMPARE(combo.components.loader, QStringLiteral("forge"));
        QCOMPARE(combo.components.loaderVersion, QStringLiteral("47.2.0"));
        QCOMPARE(combo.components.minecraft, QStringLiteral("1.20.1"));
        QCOMPARE(combo.components.optiFine, QStringLiteral("HD_U_I6"));
        QCOMPARE(combo.components.optiFineMod, modName);
        QCOMPARE(combo.components.optiFineHash, sha256Hex(modBytes));
        QVERIFY(combo.components.disabledOptiFine.isEmpty());
        // 只改其它组件：旧模组与存档保持原样，也不伪造缓存文件。
        auto keep = components::current(combo);
        keep.lwjgl = QStringLiteral("3.3.2");
        QVERIFY2(comboStore.applyComponents(combo.id, keep, &error), qPrintable(error));
        QCOMPARE(fileContents(instanceDirectory + QStringLiteral("/mods/") + modName), modBytes);
        QCOMPARE(fileContents(instanceDirectory + QStringLiteral("/saves/世界/level.dat")), QByteArray("saves"));
        QVERIFY(!QFileInfo::exists(instanceDirectory + QStringLiteral("/.launcher/components/blobs")));
        // 未经缓存管理的旧模组：删除被拒绝并保留现状。
        auto drop = components::current(comboStore.instance(combo.id));
        drop.optiFine.clear();
        drop.optiFineMod.clear();
        drop.optiFineHash.clear();
        const auto beforeDrop = fileContents(comboStore.filePath());
        error.clear();
        QVERIFY(!comboStore.applyComponents(combo.id, drop, &error));
        QVERIFY(error.contains(QStringLiteral("OptiFine")));
        QCOMPARE(fileContents(comboStore.filePath()), beforeDrop);
        QCOMPARE(fileContents(instanceDirectory + QStringLiteral("/mods/") + modName), modBytes);
        // 显式禁用/启用只做可逆改名，不删除内容。
        auto disable = components::current(comboStore.instance(combo.id));
        disable.optiFine.clear();
        disable.disabledOptiFine = QStringLiteral("HD_U_I6");
        QVERIFY2(comboStore.applyComponents(combo.id, disable, &error), qPrintable(error));
        QVERIFY(!QFileInfo::exists(instanceDirectory + QStringLiteral("/mods/") + modName));
        QCOMPARE(fileContents(instanceDirectory + QStringLiteral("/mods/") + modName + QStringLiteral(".disabled")), modBytes);
        auto enable = components::current(comboStore.instance(combo.id));
        enable.optiFine = enable.disabledOptiFine;
        enable.disabledOptiFine.clear();
        QVERIFY2(comboStore.applyComponents(combo.id, enable, &error), qPrintable(error));
        QCOMPARE(fileContents(instanceDirectory + QStringLiteral("/mods/") + modName), modBytes);
        QVERIFY(!QFileInfo::exists(instanceDirectory + QStringLiteral("/mods/") + modName + QStringLiteral(".disabled")));
        // 撤销回到禁用态并清空前态；再次撤销失败且保持禁用态。
        QVERIFY2(comboStore.rollbackComponents(combo.id, &error), qPrintable(error));
        QCOMPARE(comboStore.instance(combo.id).components.optiFine, QString());
        QCOMPARE(comboStore.instance(combo.id).components.disabledOptiFine, QStringLiteral("HD_U_I6"));
        QCOMPARE(comboStore.instance(combo.id).components.lwjgl, QStringLiteral("3.3.2"));
        QVERIFY(QFileInfo::exists(instanceDirectory + QStringLiteral("/mods/") + modName + QStringLiteral(".disabled")));
        QVERIFY(!QFileInfo::exists(instanceDirectory + QStringLiteral("/mods/") + modName));
        QVERIFY(!comboStore.instance(combo.id).hasPreviousComponents);
        error.clear();
        QVERIFY(!comboStore.rollbackComponents(combo.id, &error));
        QVERIFY(error.contains(QStringLiteral("撤销")));
        QVERIFY(QFileInfo::exists(instanceDirectory + QStringLiteral("/mods/") + modName + QStringLiteral(".disabled")));
    }

    // 组件应用：只保留一条前态、无操作不覆盖前态、回滚清空前态；只影响目标实例。
    void applyComponentsPersistsAndRollsBackOnlyOnce()
    {
        Fixture fixture;
        const auto java = QFileInfo(fixture.java).absoluteFilePath();
        const auto versionDirectory = QDir(fixture.version).absolutePath();
        InstanceStore store(fixture.storeFile);
        const auto first = store.create(fixture.request(QStringLiteral("甲")));
        const auto second = store.create(fixture.request(QStringLiteral("乙")));
        QVERIFY(first.isValid() && second.isValid());
        const auto untouched = store.instance(second.id);
        auto plan = components::current(store.instance(first.id));
        plan.versionDirectory = versionDirectory;
        plan.javaExecutable = java;
        plan.minecraft = QStringLiteral("1.20.1");
        plan.lwjgl = QStringLiteral("3.3.2");
        plan.patches = {components::Patch{sha256Hex(QByteArrayLiteral("patch-a")), QStringLiteral("alpha.jar"), true},
                        components::Patch{sha256Hex(QByteArrayLiteral("patch-b")), QStringLiteral("beta.jar"), true}};
        plan.replacement = sha256Hex(QByteArrayLiteral("client"));
        plan.replacementName = QStringLiteral("CustomClient.jar");
        QString error;
        // 与当前方案相同的一次 apply 不是修改：不产生前态、不改写索引。
        const auto beforeNoop = fileContents(store.filePath());
        QVERIFY(store.applyComponents(first.id, untouched.components, &error));
        QVERIFY(!store.instance(first.id).hasPreviousComponents);
        QCOMPARE(fileContents(store.filePath()), beforeNoop);
        QVERIFY2(store.applyComponents(first.id, plan, &error), qPrintable(error));
        QCOMPARE(store.selected().id, second.id);
        const auto afterFirst = store.instance(first.id);
        QVERIFY(afterFirst.components == plan);
        QCOMPARE(afterFirst.javaExecutable, java);
        QCOMPARE(afterFirst.versionDirectory, versionDirectory);
        QVERIFY(afterFirst.hasPreviousComponents);
        QVERIFY(afterFirst.previousComponents.lwjgl.isEmpty());
        QVERIFY(afterFirst.previousComponents.patches.isEmpty());
        QVERIFY(store.instance(second.id).components == untouched.components);
        QVERIFY(dirEntries(second.modsDirectory()).isEmpty());
        const auto json = QJsonDocument::fromJson(fileContents(store.filePath())).object();
        QCOMPARE(json.value("schema").toInt(), 4);
        const auto entries = json.value("instances").toArray();
        QCOMPARE(entries.size(), 2);
        const auto savedEntry = entries.at(0).toObject();
        QCOMPARE(savedEntry.value("id").toString(), first.id);
        QCOMPARE(savedEntry.value("components").toObject().value("lwjgl").toString(), QStringLiteral("3.3.2"));
        QCOMPARE(savedEntry.value("components").toObject().value("versionDirectory").toString(), versionDirectory);
        QCOMPARE(savedEntry.value("components").toObject().value("javaExecutable").toString(), java);
        QCOMPARE(savedEntry.value("hasPreviousComponents").toBool(), true);
        QVERIFY(savedEntry.value("previousComponents").isObject());
        QCOMPARE(savedEntry.value("components").toObject().value("patches").toArray().size(), 2);
        InstanceStore reloaded(store.filePath());
        QVERIFY(reloaded.instance(first.id).components == plan);
        // 第二次修改（重排/禁用补丁、关闭替换、改 LWJGL）：前态变成第一次的方案。
        auto next = plan;
        next.lwjgl = QStringLiteral("3.3.1");
        next.patches = {plan.patches.at(1), plan.patches.at(0)};
        next.patches[0].enabled = false;
        next.replacementEnabled = false;
        QVERIFY2(store.applyComponents(first.id, next, &error), qPrintable(error));
        QVERIFY(store.instance(first.id).components == next);
        QVERIFY(store.instance(first.id).previousComponents == plan);
        QCOMPARE(store.instance(first.id).components.patches.at(0).name, QStringLiteral("beta.jar"));
        QVERIFY(!store.instance(first.id).components.patches.at(0).enabled);
        QVERIFY(!store.instance(first.id).components.replacementEnabled);
        // 再次应用相同方案是无操作：唯一前态仍是 plan。
        const auto beforeNoop2 = fileContents(store.filePath());
        QVERIFY(store.applyComponents(first.id, next, &error));
        QCOMPARE(fileContents(store.filePath()), beforeNoop2);
        QVERIFY(store.instance(first.id).previousComponents == plan);
        // 回滚恢复 plan 并清空前态；再回滚失败且不改动任何文件。
        QVERIFY2(store.rollbackComponents(first.id, &error), qPrintable(error));
        QVERIFY(store.instance(first.id).components == plan);
        QVERIFY(!store.instance(first.id).hasPreviousComponents);
        QVERIFY(store.instance(first.id).previousComponents.lwjgl.isEmpty());
        QCOMPARE(store.selected().id, second.id);
        InstanceStore rolled(fixture.storeFile);
        QVERIFY(rolled.instance(first.id).components == plan);
        QVERIFY(!rolled.instance(first.id).hasPreviousComponents);
        const auto rolledEntry = QJsonDocument::fromJson(fileContents(fixture.storeFile)).object()
                                     .value("instances").toArray().at(0).toObject();
        QCOMPARE(rolledEntry.value("hasPreviousComponents").toBool(true), false);
        QVERIFY(!rolledEntry.contains("previousComponents"));
        const auto afterRollback = fileContents(fixture.storeFile);
        error.clear();
        QVERIFY(!rolled.rollbackComponents(first.id, &error));
        QVERIFY(error.contains(QStringLiteral("撤销")));
        QCOMPARE(fileContents(fixture.storeFile), afterRollback);
        QVERIFY(!rolled.rollbackComponents(QStringLiteral("missing"), &error));
        // 连续两次修改只保留最后一次的前态：plan -> next -> third，撤销回到 next。
        auto third = plan;
        third.lwjgl = QStringLiteral("3.3.3");
        third.patches = {plan.patches.at(0)};
        QVERIFY2(rolled.applyComponents(first.id, next, &error), qPrintable(error));
        QVERIFY2(rolled.applyComponents(first.id, third, &error), qPrintable(error));
        QVERIFY(rolled.instance(first.id).previousComponents == next);
        QVERIFY2(rolled.rollbackComponents(first.id, &error), qPrintable(error));
        QVERIFY(rolled.instance(first.id).components == next);
        QVERIFY(!rolled.instance(first.id).hasPreviousComponents);
    }

    // 校验：越界/不一致的方案、被篡改的路径不会写入索引，也不会碰共享内容或模组。
    void applyComponentsRejectsUnsafeOrInconsistentPlans()
    {
        Fixture fixture;
        const auto java = QFileInfo(fixture.java).absoluteFilePath();
        const auto versionDirectory = QDir(fixture.version).absolutePath();
        const auto forgeDirectory = installForgeLayer(fixture);
        const auto optifineDirectory = installOptiFineLayer(fixture);
        // 另一个游戏根目录下的版本：能被 mcmeta 读取，但不属于该实例的共享游戏目录。
        const auto externalDirectory = fixture.temp.filePath("外部/versions/1.20.1");
        putFile(externalDirectory + QStringLiteral("/1.20.1.json"), versionJson);
        putFile(externalDirectory + QStringLiteral("/1.20.1.jar"), "external");
        const auto gameBefore = fixture.gameSizes();
        InstanceStore store(fixture.storeFile);
        const auto instance = store.create(fixture.request(QStringLiteral("校验")));
        QVERIFY(instance.isValid());
        QCOMPARE(instance.components.javaExecutable, java);
        const auto snapshot = store.instance(instance.id).components;
        const auto beforeFile = fileContents(store.filePath());
        const auto expectRejected = [&](components::Plan plan, const QString &fragment) {
            QString error;
            QVERIFY2(!store.applyComponents(instance.id, plan, &error), qPrintable(fragment));
            QVERIFY(!error.isEmpty());
            QVERIFY2(error.contains(fragment), qPrintable(error));
            QCOMPARE(fileContents(store.filePath()), beforeFile);
            QVERIFY(store.instance(instance.id).components == snapshot);
            QCOMPARE(store.selected().id, instance.id);
        };
        const auto changed = [&]() {
            auto plan = snapshot;
            plan.lwjgl = QStringLiteral("3.3.2");
            return plan;
        };
        const auto optiFineModName = QStringLiteral("OptiFine-1.20.1_HD_U_I6.jar");
        const auto optiFineHash = sha256Hex(QByteArrayLiteral("optifine-mod"));
        auto plan = changed();
        plan.versionDirectory.clear();
        expectRejected(plan, QStringLiteral("缺少游戏版本目录"));
        plan = changed();
        plan.versionDirectory = externalDirectory;
        expectRejected(plan, QStringLiteral("不在该实例的游戏根目录中"));
        plan = changed();
        plan.versionDirectory = fixture.game + QStringLiteral("/versions/9.9.9");
        expectRejected(plan, QStringLiteral("找不到游戏版本目录"));
        plan = changed();
        plan.versionDirectory = versionDirectory + QStringLiteral("/../1.20.1");
        expectRejected(plan, QStringLiteral("规范化的绝对路径"));
        plan = changed();
        plan.minecraft = QStringLiteral("1.20.2");
        expectRejected(plan, QStringLiteral("不一致"));
        plan = changed();
        plan.javaExecutable = fixture.temp.filePath("nope/java");
        expectRejected(plan, QStringLiteral("找不到 Java 运行时"));
        plan = changed();
        plan.javaExecutable = QStringLiteral("bin/java");
        expectRejected(plan, QStringLiteral("规范化的绝对路径"));
        plan = changed();
        plan.loader = QStringLiteral("optifine");
        expectRejected(plan, QStringLiteral("未知的模组加载器"));
        plan = changed();
        plan.loaderVersion = QStringLiteral("47.2.0");
        expectRejected(plan, QStringLiteral("不能带加载器版本"));
        plan = changed();
        plan.loader = QStringLiteral("fabric");
        plan.loaderVersion = QStringLiteral("0.15.11");
        plan.disabledLoader = QStringLiteral("forge");
        plan.disabledLoaderVersion = QStringLiteral("47.2.0");
        expectRejected(plan, QStringLiteral("不能同时保留被禁用的加载器"));
        plan = changed();
        plan.disabledLoaderVersion = QStringLiteral("47.2.0");
        expectRejected(plan, QStringLiteral("缺少对应的加载器"));
        plan = changed();
        plan.optiFine = QStringLiteral("HD_U_I6");
        plan.optiFineMod = optiFineModName;
        plan.optiFineHash = optiFineHash;
        plan.disabledOptiFine = QStringLiteral("HD_U_I5");
        expectRejected(plan, QStringLiteral("不能同时保留被禁用的 OptiFine"));
        plan = changed();
        plan.optiFine = QStringLiteral("HD_U_I6");
        expectRejected(plan, QStringLiteral("独立版本目录"));
        plan = changed();
        plan.optiFine = QStringLiteral("HD_U_I6");
        plan.optiFineMod = QStringLiteral("../evil.jar");
        plan.optiFineHash = optiFineHash;
        expectRejected(plan, QStringLiteral("纯文件名"));
        QVERIFY(!QFileInfo::exists(fixture.temp.filePath("evil.jar")));
        plan = changed();
        plan.optiFine = QStringLiteral("HD_U_I6");
        plan.optiFineMod = optiFineModName;
        plan.optiFineHash = optiFineHash.toUpper();
        expectRejected(plan, QStringLiteral("小写 SHA256"));
        plan = changed();
        plan.optiFineMod = optiFineModName;
        plan.optiFineHash = optiFineHash;
        expectRejected(plan, QStringLiteral("缺少对应的 OptiFine 构建"));
        plan = changed();
        plan.patches = {components::Patch{QStringLiteral("XYZ"), QStringLiteral("a.jar"), true}};
        expectRejected(plan, QStringLiteral("补丁哈希"));
        plan = changed();
        plan.patches = {components::Patch{sha256Hex(QByteArrayLiteral("p")), QStringLiteral("../evil.jar"), true}};
        expectRejected(plan, QStringLiteral("纯文件名"));
        plan = changed();
        plan.patches = {components::Patch{sha256Hex(QByteArrayLiteral("p")), QStringLiteral("a.jar"), true},
                        components::Patch{sha256Hex(QByteArrayLiteral("p")), QStringLiteral("b.jar"), true}};
        expectRejected(plan, QStringLiteral("重复的哈希"));
        plan = changed();
        plan.replacement = sha256Hex(QByteArrayLiteral("r"));
        expectRejected(plan, QStringLiteral("替换组件的名称"));
        plan = changed();
        plan.replacement = sha256Hex(QByteArrayLiteral("r"));
        plan.replacementName = QStringLiteral("../evil.jar");
        expectRejected(plan, QStringLiteral("替换组件的名称"));
        plan = changed();
        plan.replacement = QStringLiteral("not-a-hash");
        plan.replacementName = QStringLiteral("Client.jar");
        expectRejected(plan, QStringLiteral("替换组件的哈希"));
        plan = changed();
        plan.replacementName = QStringLiteral("Client.jar");
        expectRejected(plan, QStringLiteral("替换组件缺少哈希"));
        plan = changed();
        plan.lwjgl = QStringLiteral("../3.3.2");
        expectRejected(plan, QStringLiteral("LWJGL"));
        plan = changed();
        plan.optiFine = QStringLiteral("../HD");
        expectRejected(plan, QStringLiteral("OptiFine 构建标识"));
        // 版本目录与方案里的加载器/OptiFine 不一致。
        plan = changed();
        plan.versionDirectory = forgeDirectory;
        plan.loader = QStringLiteral("fabric");
        plan.loaderVersion = QStringLiteral("0.15.11");
        expectRejected(plan, QStringLiteral("加载器是 forge"));
        plan = changed();
        plan.versionDirectory = optifineDirectory;
        expectRejected(plan, QStringLiteral("自带 OptiFine"));
        plan = changed();
        plan.versionDirectory = optifineDirectory;
        plan.optiFine = QStringLiteral("HD_U_I6");
        plan.loader = QStringLiteral("forge");
        plan.loaderVersion = QStringLiteral("47.2.0");
        expectRejected(plan, QStringLiteral("不能与模组加载器同时启用"));
        // 共享内容、模组目录与实例选择都没被改动。
        QCOMPARE(fixture.gameSizes(), gameBefore);
        QVERIFY(dirEntries(instance.modsDirectory()).isEmpty());
        QString error;
        QVERIFY(!store.applyComponents(QStringLiteral("missing"), changed(), &error));
        QVERIFY(!error.isEmpty());

        // 手改索引里的越界路径/文件名在读取时被丢弃，不采信也不执行。
        auto entry = QJsonDocument::fromJson(fileContents(fixture.storeFile)).object()
                         .value("instances").toArray().at(0).toObject();
        auto componentsObject = entry.value("components").toObject();
        componentsObject.insert(QStringLiteral("versionDirectory"), externalDirectory);
        componentsObject.insert(QStringLiteral("optiFine"), QStringLiteral("HD_U_I6"));
        componentsObject.insert(QStringLiteral("optiFineMod"), QStringLiteral("../evil.jar"));
        componentsObject.insert(QStringLiteral("optiFineHash"), optiFineHash);
        componentsObject.insert(QStringLiteral("patches"), QJsonArray{
            QJsonObject{{QStringLiteral("hash"), sha256Hex(QByteArrayLiteral("p"))},
                        {QStringLiteral("name"), QStringLiteral("../evil.jar")},
                        {QStringLiteral("enabled"), true}},
            QJsonObject{{QStringLiteral("hash"), QStringLiteral("bad")},
                        {QStringLiteral("name"), QStringLiteral("ok.jar")}}});
        componentsObject.insert(QStringLiteral("replacement"), sha256Hex(QByteArrayLiteral("r")));
        componentsObject.insert(QStringLiteral("replacementName"), QStringLiteral("../evil.jar"));
        entry.insert(QStringLiteral("components"), componentsObject);
        putFile(fixture.storeFile, QJsonDocument(QJsonObject{
            {QStringLiteral("schema"), 4},
            {QStringLiteral("selected"), instance.id},
            {QStringLiteral("instances"), QJsonArray{entry}}}).toJson());
        InstanceStore tampered(fixture.storeFile);
        const auto loaded = tampered.instance(instance.id);
        QVERIFY(loaded.isValid());
        QCOMPARE(loaded.components.versionDirectory, loaded.versionDirectory);
        QCOMPARE(loaded.components.minecraft, QStringLiteral("1.20.1"));
        QVERIFY(loaded.components.optiFineMod.isEmpty());
        QVERIFY(loaded.components.optiFineHash.isEmpty());
        QVERIFY(loaded.components.patches.isEmpty());
        QVERIFY(loaded.components.replacement.isEmpty());
        QVERIFY(loaded.components.replacementName.isEmpty());
    }

    // 创建/导入时携带 request.components：合法方案落盘，越界或与实例不一致的方案不建目录。
    void createHonorsRequestComponentsAndRejectsTampering()
    {
        Fixture fixture;
        const auto versionDirectory = QDir(fixture.version).absolutePath();
        InstanceStore store(fixture.storeFile);
        const auto instancesRoot = store.instancesRoot();
        auto plan = components::Plan{};
        plan.minecraft = QStringLiteral("1.20.1");
        plan.loader = QStringLiteral("none");
        plan.lwjgl = QStringLiteral("3.3.2");
        plan.patches = {components::Patch{sha256Hex(QByteArrayLiteral("patch")), QStringLiteral("patch.jar"), true}};
        plan.replacement = sha256Hex(QByteArrayLiteral("client"));
        plan.replacementName = QStringLiteral("Client.jar");
        plan.replacementEnabled = false;
        InstanceRequest request = fixture.request(QStringLiteral("组件创建"));
        request.components = plan;
        QString error;
        const auto created = store.create(request, &error);
        QVERIFY2(created.isValid(), qPrintable(error));
        QCOMPARE(created.components.lwjgl, QStringLiteral("3.3.2"));
        QCOMPARE(created.components.versionDirectory, created.versionDirectory);
        QCOMPARE(created.components.javaExecutable, created.javaExecutable);
        QCOMPARE(created.components.minecraft, QStringLiteral("1.20.1"));
        QCOMPARE(created.components.loader, QStringLiteral("none"));
        QCOMPARE(created.components.patches.size(), 1);
        QCOMPARE(created.components.replacementName, QStringLiteral("Client.jar"));
        QVERIFY(!created.components.replacementEnabled);
        QVERIFY(!created.hasPreviousComponents);
        InstanceStore reloadedStore(store.filePath());
        QVERIFY(reloadedStore.instance(created.id).components == created.components);
        QString rollbackError;
        QVERIFY(!reloadedStore.rollbackComponents(created.id, &rollbackError));
        QVERIFY(rollbackError.contains(QStringLiteral("撤销")));
        // 独立 OptiFine 版本目录：自动补齐层元数据对应的 OptiFine 构建，不含组合模组。
        const auto optifineDirectory = installOptiFineLayer(fixture);
        InstanceRequest optifineRequest{optifineDirectory, QStringLiteral("独立 OptiFine"), fixture.java};
        const auto optifine = store.create(optifineRequest, &error);
        QVERIFY2(optifine.isValid(), qPrintable(error));
        QCOMPARE(optifine.components.loader, QStringLiteral("none"));
        QCOMPARE(optifine.components.optiFine, QStringLiteral("HD_U_I6"));
        QVERIFY(optifine.components.optiFineMod.isEmpty());
        QVERIFY(optifine.components.optiFineHash.isEmpty());
        // Forge 层目录且未显式给加载器：从层元数据补齐。
        const auto forgeDirectory = installForgeLayer(fixture);
        InstanceRequest forgeRequest{forgeDirectory, QStringLiteral("Forge 层"), fixture.java};
        const auto forge = store.create(forgeRequest, &error);
        QVERIFY2(forge.isValid(), qPrintable(error));
        QCOMPARE(forge.components.loader, QStringLiteral("forge"));
        QCOMPARE(forge.components.loaderVersion, QStringLiteral("47.2.0"));
        QCOMPARE(forge.components.minecraft, QStringLiteral("1.20.1"));
        // 篡改/越界的组件方案在创建目录前被拒绝：不新增实例目录，也不改索引。
        const auto entriesBefore = dirEntries(instancesRoot);
        const auto indexBefore = fileContents(store.filePath());
        const auto expectCreateRejected = [&](const components::Plan &bad, const QString &fragment) {
            InstanceRequest badRequest = fixture.request(QStringLiteral("坏方案"));
            badRequest.components = bad;
            QString createError;
            QVERIFY2(!store.create(badRequest, &createError).isValid(), qPrintable(fragment));
            QVERIFY2(createError.contains(fragment), qPrintable(createError));
            QCOMPARE(fileContents(store.filePath()), indexBefore);
            QCOMPARE(dirEntries(instancesRoot), entriesBefore);
            QCOMPARE(store.instances().size(), 3);
        };
        auto bad = plan;
        bad.versionDirectory = fixture.temp.filePath("外部/versions/1.20.1");
        expectCreateRejected(bad, QStringLiteral("不一致"));
        bad = plan;
        bad.javaExecutable = QStringLiteral("/no/such/java");
        expectCreateRejected(bad, QStringLiteral("Java"));
        bad = plan;
        bad.minecraft = QStringLiteral("1.20.2");
        expectCreateRejected(bad, QStringLiteral("Minecraft"));
        bad = plan;
        bad.loader = QStringLiteral("optifine");
        expectCreateRejected(bad, QStringLiteral("加载器"));
        bad = plan;
        bad.lwjgl = QStringLiteral("../3.3.2");
        expectCreateRejected(bad, QStringLiteral("LWJGL"));
        bad = plan;
        bad.patches = {components::Patch{sha256Hex(QByteArrayLiteral("evil")), QStringLiteral("../evil.jar"), true}};
        expectCreateRejected(bad, QStringLiteral("纯文件名"));
        QVERIFY(!QFileInfo::exists(fixture.game + QStringLiteral("/evil.jar")));
        QVERIFY(!QFileInfo::exists(fixture.temp.filePath("evil.jar")));
        bad = plan;
        bad.replacement = sha256Hex(QByteArrayLiteral("evil"));
        bad.replacementName = QStringLiteral("../evil.jar");
        expectCreateRejected(bad, QStringLiteral("替换组件的名称"));
        bad = plan;
        bad.optiFine = QStringLiteral("HD_U_I6");
        bad.optiFineMod = QStringLiteral("../evil.jar");
        bad.optiFineHash = sha256Hex(QByteArrayLiteral("evil"));
        expectCreateRejected(bad, QStringLiteral("纯文件名"));
    }

    // 受管组合 OptiFine 模组：从固定缓存复制到 mods/、禁用/删除、冲突拒绝与写入失败回滚。
    void managedOptiFineModLifecycle()
    {
        Fixture fixture;
        const auto versionDirectory = QDir(fixture.version).absolutePath();
        const auto java = QFileInfo(fixture.java).absoluteFilePath();
        const auto gameBefore = fixture.gameSizes();
        InstanceStore store(fixture.storeFile);
        const auto first = store.create(fixture.request(QStringLiteral("模组甲")));
        const auto second = store.create(fixture.request(QStringLiteral("模组乙")));
        QVERIFY(first.isValid() && second.isValid());
        const auto instanceDir = first.directory;
        const auto modsDir = first.modsDirectory();
        const QByteArray modV1("optifine-managed-v1-bytes");
        const QByteArray modV2("optifine-managed-v2-bytes");
        const auto hash1 = putBlob(instanceDir, modV1);
        const auto hash2 = putBlob(instanceDir, modV2);
        const auto blob1 = instanceDir + QStringLiteral("/.launcher/components/blobs/") + hash1 + QStringLiteral(".jar");
        const auto blob2 = instanceDir + QStringLiteral("/.launcher/components/blobs/") + hash2 + QStringLiteral(".jar");
        const auto name1 = QStringLiteral("OptiFine-1.20.1_HD_U_I6.jar");
        const auto name2 = QStringLiteral("OptiFine-1.20.1_HD_U_I5.jar");
        const auto url1 = modsDir + QStringLiteral("/") + name1;
        const auto url2 = modsDir + QStringLiteral("/") + name2;
        const auto comboPlan = [&](const QString &name, const QString &hash, const QString &build) {
            auto plan = components::current(store.instance(first.id));
            plan.versionDirectory = versionDirectory;
            plan.javaExecutable = java;
            plan.minecraft = QStringLiteral("1.20.1");
            plan.loader = QStringLiteral("none");
            plan.optiFine = build;
            plan.optiFineMod = name;
            plan.optiFineHash = hash;
            return plan;
        };
        const auto undoDirs = [&]() {
            return QDir(instanceDir + QStringLiteral("/.launcher/components"))
                .entryList(QStringList{QStringLiteral(".mods-undo-*")},
                           QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
        };
        QString error;
        // 首次启用组合 OptiFine：只从缓存复制，不改共享游戏目录与其他实例。
        QVERIFY2(store.applyComponents(first.id, comboPlan(name1, hash1, QStringLiteral("HD_U_I6")), &error), qPrintable(error));
        QCOMPARE(fileContents(url1), modV1);
        QVERIFY(!QFileInfo::exists(url2));
        QVERIFY(dirEntries(second.modsDirectory()).isEmpty());
        QCOMPARE(fixture.gameSizes(), gameBefore);
        QVERIFY(store.instance(first.id).hasPreviousComponents);
        QCOMPARE(store.instance(first.id).components.optiFineHash, hash1);
        // 缓存内容与哈希不符时不放置，保留现状。
        putFile(blob2, "corrupted-cache-bytes");
        const auto beforeTampered = fileContents(store.filePath());
        error.clear();
        QVERIFY(!store.applyComponents(first.id, comboPlan(name2, hash2, QStringLiteral("HD_U_I5")), &error));
        QVERIFY(error.contains(QStringLiteral("缓存")));
        QCOMPARE(fileContents(store.filePath()), beforeTampered);
        QCOMPARE(fileContents(url1), modV1);
        QVERIFY(!QFileInfo::exists(url2));
        putFile(blob2, modV2);
        // 切换 OptiFine 版本：旧受管文件被替换，前态保留旧方案。
        QVERIFY2(store.applyComponents(first.id, comboPlan(name2, hash2, QStringLiteral("HD_U_I5")), &error), qPrintable(error));
        QVERIFY(!QFileInfo::exists(url1));
        QCOMPARE(fileContents(url2), modV2);
        QCOMPARE(store.instance(first.id).previousComponents.optiFineMod, name1);
        QCOMPARE(store.instance(first.id).previousComponents.optiFineHash, hash1);
        // 撤销恢复旧模组，并清空前态。
        QVERIFY2(store.rollbackComponents(first.id, &error), qPrintable(error));
        QCOMPARE(fileContents(url1), modV1);
        QVERIFY(!QFileInfo::exists(url2));
        QCOMPARE(store.instance(first.id).components.optiFineHash, hash1);
        QVERIFY(!store.instance(first.id).hasPreviousComponents);
        // 禁用 -> 启用的可逆改名。
        auto disabled = components::current(store.instance(first.id));
        disabled.optiFine.clear();
        disabled.disabledOptiFine = QStringLiteral("HD_U_I6");
        QVERIFY2(store.applyComponents(first.id, disabled, &error), qPrintable(error));
        QVERIFY(!QFileInfo::exists(url1));
        QCOMPARE(fileContents(url1 + QStringLiteral(".disabled")), modV1);
        auto enabled = components::current(store.instance(first.id));
        enabled.optiFine = enabled.disabledOptiFine;
        enabled.disabledOptiFine.clear();
        QVERIFY2(store.applyComponents(first.id, enabled, &error), qPrintable(error));
        QCOMPARE(fileContents(url1), modV1);
        QVERIFY(!QFileInfo::exists(url1 + QStringLiteral(".disabled")));
        // 删除受管 OptiFine：文件被移除；撤销从缓存恢复。
        auto removed = components::current(store.instance(first.id));
        removed.optiFine.clear();
        removed.disabledOptiFine.clear();
        removed.optiFineMod.clear();
        removed.optiFineHash.clear();
        QVERIFY2(store.applyComponents(first.id, removed, &error), qPrintable(error));
        QVERIFY(!QFileInfo::exists(url1));
        QVERIFY(!QFileInfo::exists(url1 + QStringLiteral(".disabled")));
        QVERIFY2(store.rollbackComponents(first.id, &error), qPrintable(error));
        QCOMPARE(fileContents(url1), modV1);
        QVERIFY(!store.instance(first.id).hasPreviousComponents);
        // 索引写入失败：模组文件改动被完整回滚，状态与索引保持原样。
        // 故障注入只作用于 QTemporaryDir 的临时索引：先把原索引文件改名为备份，再在原位置
        // 放一个同名空目录，让 QSaveFile 的打开或提交确定性失败。只读目录在 unshare -rn 的
        // root 映射下仍可写，不能用来触发失败。
        const auto indexDirectory = QFileInfo(store.filePath()).absolutePath();
        const auto indexBackup = store.filePath() + QStringLiteral(".index-backup");
        const auto beforeFailure = fileContents(store.filePath());
        const auto beforeFailureInstance = store.instance(first.id);
        QVERIFY(store.filePath().startsWith(QDir::tempPath() + QLatin1Char('/')));
        QVERIFY(QFileInfo(indexDirectory).isDir());
        QVERIFY(QFileInfo(store.filePath()).isFile());
        QVERIFY(!beforeFailureInstance.hasPreviousComponents);
        QVERIFY(beforeFailureInstance.previousComponents == components::Plan{});
        QVERIFY(!beforeFailure.isEmpty());
        QVERIFY(!QFileInfo::exists(indexBackup));
        QVERIFY2(QFile::rename(store.filePath(), indexBackup), qPrintable(store.filePath()));
        QVERIFY(QDir().mkdir(store.filePath()));
        QVERIFY(QFileInfo(store.filePath()).isDir());
        QVERIFY(QFileInfo(indexBackup).isFile());
        QCOMPARE(fileContents(indexBackup), beforeFailure);
        error.clear();
        const bool failedAtIndex = store.applyComponents(first.id, comboPlan(name2, hash2, QStringLiteral("HD_U_I5")), &error);
        const auto afterFailureInstance = store.instance(first.id);
        // 失败位置必须是索引写入：错误明确指向临时实例数据文件，且备份索引仍完好。
        QVERIFY2(!failedAtIndex, qPrintable(error));
        QVERIFY(!error.isEmpty());
        QVERIFY2(error.contains(QStringLiteral("数据文件")), qPrintable(error));
        QVERIFY2(error.startsWith(QStringLiteral("无法写入实例数据文件"))
                     || error.startsWith(QStringLiteral("无法保存实例数据文件")),
                 qPrintable(error));
        QVERIFY2(error.contains(store.filePath()), qPrintable(error));
        QCOMPARE(fileContents(indexBackup), beforeFailure);
        QCOMPARE(afterFailureInstance.hasPreviousComponents, beforeFailureInstance.hasPreviousComponents);
        QVERIFY(afterFailureInstance.previousComponents == beforeFailureInstance.previousComponents);
        QVERIFY(afterFailureInstance.components == beforeFailureInstance.components);
        // 故障注入仍生效时，模组文件、内存状态与撤销目录均已回滚。
        QCOMPARE(fileContents(url1), modV1);
        QVERIFY(!QFileInfo::exists(url2));
        QVERIFY(!QFileInfo::exists(url1 + QStringLiteral(".disabled")));
        QVERIFY(undoDirs().isEmpty());
        // 原样恢复临时索引：移除注入目录，把备份改回原名；不留下备份、临时文件或撤销目录。
        QVERIFY(QDir().rmdir(store.filePath()));
        QVERIFY2(QFile::rename(indexBackup, store.filePath()), qPrintable(store.filePath()));
        QVERIFY(QFileInfo(store.filePath()).isFile());
        QVERIFY(!QFileInfo::exists(indexBackup));
        QCOMPARE(fileContents(store.filePath()), beforeFailure);
        const QStringList restoredEntries =
            QDir(indexDirectory).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name);
        const QStringList expectedEntries{QStringLiteral("game"), QStringLiteral("instances.json")};
        QCOMPARE(restoredEntries, expectedEntries);
        // 恢复后保留原有断言：既有索引内容、模组文件、内存状态与无残留撤销目录。
        QCOMPARE(fileContents(store.filePath()), beforeFailure);
        QCOMPARE(fileContents(url1), modV1);
        QVERIFY(!QFileInfo::exists(url2));
        QVERIFY(!QFileInfo::exists(url1 + QStringLiteral(".disabled")));
        QCOMPARE(fileContents(blob1), modV1);
        QCOMPARE(fileContents(blob2), modV2);
        QVERIFY(!QFileInfo::exists(indexBackup));
        QVERIFY(!store.instance(first.id).hasPreviousComponents);
        QVERIFY(store.instance(first.id).previousComponents == beforeFailureInstance.previousComponents);
        QVERIFY(store.instance(first.id).components == beforeFailureInstance.components);
        QCOMPARE(store.instance(first.id).components.optiFineHash, hash1);
        QVERIFY(undoDirs().isEmpty());
        // 同名但内容不同的无关文件不会被覆盖。
        putFile(url1, "unrelated-user-file");
        const auto beforeConflict = fileContents(store.filePath());
        error.clear();
        QVERIFY(!store.applyComponents(first.id, comboPlan(name1, hash2, QStringLiteral("HD_U_I5")), &error));
        QVERIFY(error.contains(QStringLiteral("同名文件")));
        QCOMPARE(fileContents(url1), QByteArray("unrelated-user-file"));
        QCOMPARE(fileContents(store.filePath()), beforeConflict);
        QCOMPARE(fileContents(blob1), modV1);
        QCOMPARE(fileContents(blob2), modV2);
        QCOMPARE(fixture.gameSizes(), gameBefore);
    }

    // 路径迁移同时改写当前方案与唯一前态快照里的版本目录，并保留受管模组与缓存。
    void relocateRewritesComponentPlansAndRestoresMods()
    {
        Fixture fixture;
        const auto data = fixture.temp.filePath(QStringLiteral("数据"));
        const auto game = data + QStringLiteral("/game");
        const auto version = game + QStringLiteral("/versions/1.20.1");
        putFile(version + QStringLiteral("/1.20.1.json"), versionJson);
        putFile(version + QStringLiteral("/1.20.1.jar"), "abc");
        putFile(game + QStringLiteral("/libraries/org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1.jar"), "lib");
        const auto storeFile = data + QStringLiteral("/instances.json");
        const auto oldRoot = data + QStringLiteral("/instances");
        QVERIFY(QDir().mkpath(oldRoot));
        InstanceStore store(storeFile);
        QVERIFY(store.needsMigration());
        const auto created = store.create({version, QStringLiteral("迁移组件"), fixture.java});
        QVERIFY(created.isValid());
        QCOMPARE(created.components.versionDirectory, version);
        const QByteArray modV1("optifine-old-bytes");
        const QByteArray modV2("optifine-new-bytes");
        const auto name1 = QStringLiteral("OptiFine-1.20.1_HD_U_I6.jar");
        const auto name2 = QStringLiteral("OptiFine-1.20.1_HD_U_I5.jar");
        const auto hash1 = putBlob(created.directory, modV1);
        const auto hash2 = putBlob(created.directory, modV2);
        auto first = components::current(store.instance(created.id));
        first.optiFine = QStringLiteral("HD_U_I6");
        first.optiFineMod = name1;
        first.optiFineHash = hash1;
        QString error;
        QVERIFY2(store.applyComponents(created.id, first, &error), qPrintable(error));
        auto second = first;
        second.optiFine = QStringLiteral("HD_U_I5");
        second.optiFineMod = name2;
        second.optiFineHash = hash2;
        second.lwjgl = QStringLiteral("3.3.2");
        QVERIFY2(store.applyComponents(created.id, second, &error), qPrintable(error));
        QCOMPARE(fileContents(created.directory + QStringLiteral("/mods/") + name2), modV2);
        const auto target = fixture.temp.filePath(QStringLiteral("新游戏"));
        QVERIFY2(store.relocate(target, &error), qPrintable(error));
        QVERIFY(store.load());
        const auto moved = store.instance(created.id);
        QVERIFY(moved.isValid());
        QCOMPARE(moved.versionDirectory, target + QStringLiteral("/versions/1.20.1"));
        QCOMPARE(moved.components.versionDirectory, target + QStringLiteral("/versions/1.20.1"));
        QCOMPARE(moved.previousComponents.versionDirectory, target + QStringLiteral("/versions/1.20.1"));
        QCOMPARE(moved.previousComponents.optiFine, QStringLiteral("HD_U_I6"));
        QCOMPARE(moved.previousComponents.optiFineMod, name1);
        QCOMPARE(moved.previousComponents.lwjgl, QString());
        QCOMPARE(moved.components.optiFine, QStringLiteral("HD_U_I5"));
        QCOMPARE(moved.components.optiFineHash, hash2);
        QCOMPARE(moved.components.lwjgl, QStringLiteral("3.3.2"));
        QCOMPARE(moved.components.javaExecutable, QFileInfo(fixture.java).absoluteFilePath());
        QCOMPARE(fileContents(moved.modsDirectory() + QStringLiteral("/") + name2), modV2);
        QVERIFY(QFileInfo::exists(moved.directory + QStringLiteral("/.launcher/components/blobs/") + hash1 + QStringLiteral(".jar")));
        QVERIFY(QFileInfo::exists(moved.directory + QStringLiteral("/.launcher/components/blobs/") + hash2 + QStringLiteral(".jar")));
        QVERIFY2(store.rollbackComponents(created.id, &error), qPrintable(error));
        const auto restored = store.instance(created.id);
        QCOMPARE(restored.versionDirectory, target + QStringLiteral("/versions/1.20.1"));
        QCOMPARE(restored.components.versionDirectory, target + QStringLiteral("/versions/1.20.1"));
        QCOMPARE(restored.components.optiFine, QStringLiteral("HD_U_I6"));
        QCOMPARE(restored.components.optiFineMod, name1);
        QCOMPARE(restored.components.lwjgl, QString());
        QCOMPARE(fileContents(restored.modsDirectory() + QStringLiteral("/") + name1), modV1);
        QVERIFY(!QFileInfo::exists(restored.modsDirectory() + QStringLiteral("/") + name2));
        QVERIFY(!restored.hasPreviousComponents);
    }

    // 组件方案的 JSON 读写与整合包导出：本机绝对路径不进入包。
    void componentPlanJsonRoundTripAndPackStripsHostPaths()
    {
        for (const auto &key : components::loaderKeys()) QVERIFY(components::validLoaderKey(key));
        QVERIFY(components::loaderKeys().contains(QStringLiteral("legacyfabric")));
        QVERIFY(components::loaderKeys().contains(QStringLiteral("liteloader")));
        QVERIFY(components::loaderKeys().contains(QStringLiteral("neoforge")));
        QVERIFY(!components::validLoaderKey(QStringLiteral("optifine")));
        QCOMPARE(components::blobRelativePath(QStringLiteral("abc")), QStringLiteral(".launcher/components/blobs/abc.jar"));
        components::Plan plan;
        plan.versionDirectory = QStringLiteral("/游戏/versions/1.20.1");
        plan.javaExecutable = QStringLiteral("/java/bin/java");
        plan.minecraft = QStringLiteral("1.20.1");
        plan.loader = QStringLiteral("forge");
        plan.loaderVersion = QStringLiteral("47.2.0");
        plan.optiFine = QStringLiteral("HD_U_I6");
        plan.lwjgl = QStringLiteral("3.3.2");
        plan.patches = {components::Patch{sha256Hex(QByteArrayLiteral("a")), QStringLiteral("a.jar"), true},
                        components::Patch{sha256Hex(QByteArrayLiteral("b")), QStringLiteral("b.jar"), false}};
        plan.replacement = sha256Hex(QByteArrayLiteral("c"));
        plan.replacementName = QStringLiteral("Client.jar");
        plan.replacementEnabled = false;
        plan.optiFineMod = QStringLiteral("OptiFine-1.20.1_HD_U_I6.jar");
        plan.optiFineHash = sha256Hex(QByteArrayLiteral("d"));
        const auto json = components::toJson(plan);
        QVERIFY(components::fromJson(json) == plan);
        QCOMPARE(json.value("versionDirectory").toString(), plan.versionDirectory);
        QCOMPARE(json.value("javaExecutable").toString(), plan.javaExecutable);
        QCOMPARE(json.value("patches").toArray().size(), 2);
        QCOMPARE(json.value("patches").toArray().at(1).toObject().value("enabled").toBool(true), false);
        QCOMPARE(json.value("patches").toArray().at(0).toObject().value("name").toString(), QStringLiteral("a.jar"));
        const auto packed = components::toPackJson(plan);
        QVERIFY(!packed.contains("versionDirectory") || packed.value("versionDirectory").toString().isEmpty());
        QVERIFY(!packed.contains("javaExecutable") || packed.value("javaExecutable").toString().isEmpty());
        QCOMPARE(packed.value("minecraft").toString(), QStringLiteral("1.20.1"));
        QCOMPARE(packed.value("loader").toString(), QStringLiteral("forge"));
        QCOMPARE(packed.value("optiFine").toString(), QStringLiteral("HD_U_I6"));
        QCOMPARE(packed.value("optiFineMod").toString(), plan.optiFineMod);
        QCOMPARE(packed.value("patches").toArray().size(), 2);
        const auto withoutHost = components::withoutHostPaths(plan);
        QVERIFY(withoutHost.versionDirectory.isEmpty());
        QVERIFY(withoutHost.javaExecutable.isEmpty());
        QVERIFY(withoutHost.patches == plan.patches);
        QCOMPARE(withoutHost.minecraft, plan.minecraft);
        // 宽容读取：类型不符的字段回落默认，不抛出错误。
        const auto tolerant = components::fromJson(QJsonObject{{QStringLiteral("minecraft"), 5},
                                                              {QStringLiteral("patches"), QStringLiteral("bad")},
                                                              {QStringLiteral("optiFineMod"), QStringLiteral("../x.jar")},
                                                              {QStringLiteral("replacementEnabled"), QStringLiteral("no")}});
        QVERIFY(tolerant.minecraft.isEmpty());
        QVERIFY(tolerant.patches.isEmpty());
        QVERIFY(tolerant.replacementEnabled);
        QVERIFY(tolerant.versionDirectory.isEmpty());
    }
    void defaultStoreUsesTheApplicationDataDirectory()
    {
        const auto appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QVERIFY(!appData.isEmpty());
        QVERIFY(QFileInfo(appData).absoluteFilePath().startsWith(
            QDir(QDir::homePath()).absolutePath()));

        Fixture fixture;
        InstanceStore store;
        QCOMPARE(store.filePath(), appData + "/instances.json");
        QCOMPARE(store.instancesRoot(), appData + "/game/instances");
        const auto created = store.create(fixture.request(QStringLiteral("隔离样例")));
        QVERIFY(created.isValid());
        QCOMPARE(store.instances().size(), 1);
        QVERIFY(created.directory.startsWith(appData + "/game/instances/"));
        QVERIFY(QFileInfo(appData + "/instances.json").isFile());
    }
};

int main(int argc, char **argv)
{
    // 把应用数据目录限制在沙箱临时空间，测试之间互不影响。
    static QTemporaryDir userHome;
    qputenv("HOME", userHome.path().toUtf8());
    qputenv("XDG_DATA_HOME", (userHome.path() + "/share").toUtf8());
    QCoreApplication app(argc, argv);
    InstanceTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_instances.moc"
