#include "instances.h"
#include "launch.h"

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

    void defaultStoreUsesTheApplicationDataDirectory()
    {
        const auto appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QVERIFY(!appData.isEmpty());
        QVERIFY(QFileInfo(appData).absoluteFilePath().startsWith(
            QDir(QDir::homePath()).absolutePath()));

        Fixture fixture;
        InstanceStore store;
        QCOMPARE(store.filePath(), appData + "/instances.json");
        QCOMPARE(store.instancesRoot(), appData + "/instances");
        const auto created = store.create(fixture.request(QStringLiteral("隔离样例")));
        QVERIFY(created.isValid());
        QCOMPARE(store.instances().size(), 1);
        QVERIFY(created.directory.startsWith(appData + "/instances/"));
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
