#include "readiness.h"
#include "versionmeta.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>
#include <QSysInfo>

namespace {
struct Sample {
    QTemporaryDir temp;
    QString game = temp.filePath("本地 游戏");
    QString version = game + "/versions/1.20.1";
    QString java = temp.filePath("jdk-17");
#ifdef Q_OS_WIN
    QString executable = java + "/bin/java.exe";
#else
    QString executable = java + "/bin/java";
#endif
    QString asset = game + "/assets/objects/a9/a9993e364706816aba3e25717850c26c9cd0d89d";

    void put(const QString &path, const QByteArray &bytes)
    {
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), bytes.size());
    }

    QByteArray metadata = R"({
            "id":"1.20.1", "mainClass":"net.minecraft.client.main.Main",
            "arguments":{"game":["--version","${version_name}"],"jvm":["-cp","${classpath}"]},
            "javaVersion":{"majorVersion":17}, "downloads":{"client":{"size":3}},
            "libraries":[{"downloads":{"artifact":{"path":"demo/core.jar","size":3}}}],
            "assetIndex":{"id":"5"}
        })";

    Sample() { put(version + "/1.20.1.json", metadata); }

    void complete(const QString &omit = {})
    {
        put(version + "/1.20.1.jar", "abc");
        if (omit != "library") put(game + "/libraries/demo/core.jar", "lib");
        if (omit != "index")
            put(game + "/assets/indexes/5.json", R"({"objects":{"sound.ogg":{
                "hash":"a9993e364706816aba3e25717850c26c9cd0d89d","size":3}}})");
        if (omit != "asset") put(asset, "abc");
        put(executable, "inert sample, never run");
        QVERIFY(QFile::setPermissions(executable, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        put(java + "/release", "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\""
            + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
    }
};

// 1.13 之前的官方版本：minecraftArguments、classifiers 原生库，部分 2013 年
// 版本还没有 javaVersion 声明。
struct LegacySample {
    QTemporaryDir temp;
    QString game = temp.filePath("旧版 游戏");
    QString version = game + "/versions/1.12.2";
    QString java = temp.filePath("jre-legacy");
#ifdef Q_OS_WIN
    QString executable = java + "/bin/java.exe";
#else
    QString executable = java + "/bin/java";
#endif
    QString libraryPath = QStringLiteral("com/example/lwjgl/2.9.4/lwjgl-2.9.4.jar");
    QString nativePath = QStringLiteral("com/example/lwjgl-platform/2.9.4/"
                                        "lwjgl-platform-2.9.4-natives-")
        + mcmeta::platformName() + QStringLiteral(".jar");
    QString assetHash = QStringLiteral("a9993e364706816aba3e25717850c26c9cd0d89d");
    QString indexId = QStringLiteral("1.12");
    bool virtualIndex = false;

    QByteArray metadata = QByteArray(R"({
        "id":"1.12.2", "type":"release", "mainClass":"net.minecraft.client.main.Main",
        "minecraftArguments":"--username ${auth_player_name} --gameDir ${game_directory} --assetsDir ${assets_root} --assetIndex ${assets_index_name}",
        "javaVersion":{"component":"jre-legacy","majorVersion":8},
        "downloads":{"client":{"size":3}},
        "libraries":[
          {"name":"com.example:lwjgl:2.9.4",
           "downloads":{"artifact":{"path":"com/example/lwjgl/2.9.4/lwjgl-2.9.4.jar","size":3}}},
          {"name":"com.example:lwjgl-platform:2.9.4",
           "natives":{"@@PLATFORM@@":"natives-@@PLATFORM@@"},
           "downloads":{"classifiers":{"natives-@@PLATFORM@@":{"path":"@@NATIVE@@","size":3}}}}
        ],
        "assetIndex":{"id":"1.12"}
    })");

    LegacySample()
    {
        metadata.replace("@@PLATFORM@@", mcmeta::platformName().toUtf8());
        metadata.replace("@@NATIVE@@", nativePath.toUtf8());
        put(version + "/1.12.2.json", metadata);
    }

    void put(const QString &path, const QByteArray &bytes)
    {
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), bytes.size());
    }

    QByteArray indexBody() const
    {
        QJsonObject objects{
            {"sound.ogg", QJsonObject{{"hash", assetHash}, {"size", 3}}}};
        QJsonObject index{{"objects", objects}};
        if (virtualIndex) index.insert("virtual", true);
        return QJsonDocument(index).toJson();
    }

    void complete(const QString &omit = {})
    {
        put(version + "/1.12.2.jar", "abc");
        if (omit != "library") put(game + "/libraries/" + libraryPath, "lib");
        if (omit != "native") put(game + "/libraries/" + nativePath, "abc");
        if (omit != "index")
            put(game + "/assets/indexes/" + indexId + ".json", indexBody());
        if (omit != "asset")
            put(game + "/assets/objects/" + assetHash.left(2) + '/' + assetHash, "abc");
        put(executable, "inert sample, never run");
        QVERIFY(QFile::setPermissions(executable, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        put(java + "/release", "JAVA_VERSION=\"1.8.0_202\"\nOS_ARCH=\""
            + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
    }

    QByteArray metadataWithoutJava() const
    {
        QByteArray copy = metadata;
        copy.replace("\"javaVersion\":{\"component\":\"jre-legacy\",\"majorVersion\":8},",
                     QByteArray());
        return copy;
    }
};

// 远古 Alpha / Beta：launchwrapper 主类、精简 minecraftArguments、pre-1.6
// 映射资源与重复的旧式 classifier 原生库条目；两个版本都声明需要 Java 8。
struct AlphaBetaSample {
    QTemporaryDir temp;
    QString id;
    QString game = temp.filePath("远古 游戏");
    QString version;
    QString java = temp.filePath("jre-legacy");
#ifdef Q_OS_WIN
    QString executable = java + "/bin/java.exe";
#else
    QString executable = java + "/bin/java";
#endif
    QString libraryPath = QStringLiteral("net/minecraft/launchwrapper/1.5/launchwrapper-1.5.jar");
    QString nativePath = QStringLiteral("org/lwjgl/lwjgl/lwjgl-platform/2.9.0/"
                                        "lwjgl-platform-2.9.0-natives-")
        + mcmeta::platformName() + QStringLiteral(".jar");
    QString assetHash = QStringLiteral("a9993e364706816aba3e25717850c26c9cd0d89d");

    explicit AlphaBetaSample(const QString &versionId) : id(versionId)
    {
        version = game + "/versions/" + id;
        put(version + '/' + id + ".json", metadata());
    }

    void put(const QString &path, const QByteArray &bytes)
    {
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), bytes.size());
    }

    QByteArray metadata() const
    {
        QByteArray value = QByteArray(R"({
            "id":"@@ID@@", "type":"@@TYPE@@", "assets":"pre-1.6",
            "mainClass":"net.minecraft.launchwrapper.Launch",
            "minecraftArguments":"${auth_player_name} ${auth_session} --gameDir ${game_directory} --assetsDir ${game_assets}",
            "javaVersion":{"component":"jre-legacy","majorVersion":8},
            "downloads":{"client":{"size":3}},
            "libraries":[
              {"name":"net.minecraft:launchwrapper:1.5",
               "downloads":{"artifact":{"path":"@@LIB@@","size":3}}},
              {"name":"org.lwjgl.lwjgl:lwjgl-platform:2.9.0",
               "natives":{"@@PLATFORM@@":"natives-@@PLATFORM@@"},
               "downloads":{"classifiers":{"natives-@@PLATFORM@@":{"path":"@@NATIVE@@","size":3}}}},
              {"name":"org.lwjgl.lwjgl:lwjgl-platform:2.9.0",
               "natives":{"@@PLATFORM@@":"natives-@@PLATFORM@@"},
               "downloads":{"classifiers":{"natives-@@PLATFORM@@":{"path":"@@NATIVE@@","size":3}}}}
            ],
            "assetIndex":{"id":"pre-1.6"}
        })");
        value.replace("@@ID@@", id.toUtf8());
        value.replace("@@TYPE@@", id.startsWith(QLatin1Char('a')) ? QByteArray("old_alpha")
                                                                   : QByteArray("old_beta"));
        value.replace("@@PLATFORM@@", mcmeta::platformName().toUtf8());
        value.replace("@@LIB@@", libraryPath.toUtf8());
        value.replace("@@NATIVE@@", nativePath.toUtf8());
        return value;
    }

    void complete(const QString &omit = {})
    {
        put(version + '/' + id + ".jar", "abc");
        if (omit != "library") put(game + "/libraries/" + libraryPath, "lib");
        if (omit != "native") put(game + "/libraries/" + nativePath, "abc");
        if (omit != "index") {
            const QJsonObject object{{"hash", assetHash}, {"size", 3}};
            const QJsonObject objects{{"icons/icon_16x16.png", object}};
            const QJsonObject index{{"map_to_resources", true}, {"objects", objects}};
            put(game + "/assets/indexes/pre-1.6.json", QJsonDocument(index).toJson());
        }
        if (omit != "asset")
            put(game + "/assets/objects/" + assetHash.left(2) + '/' + assetHash, "abc");
        put(executable, "inert sample, never run");
        QVERIFY(QFile::setPermissions(executable, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        put(java + "/release", "JAVA_VERSION=\"1.8.0_202\"\nOS_ARCH=\""
            + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
    }
};
}

class ReadinessTests : public QObject {
    Q_OBJECT

private slots:
    void missingClientIdentifiesTheSelectedGame()
    {
        Sample s;
        const auto result = checkLocalGame(s.version, s.java).result();
        QCOMPARE(result.version, "1.20.1");
        QVERIFY(!result.ready());
        QVERIFY(result.issues.join('\n').contains("1.20.1.jar"));
    }

    void completeLocalGameAndMatchingJavaAreReady()
    {
        Sample s;
        s.complete();
        const auto result = checkLocalGame(s.version, s.executable).result();
        QVERIFY2(result.ready(), qPrintable(result.issues.join('\n')));
        QCOMPARE(result.version, "1.20.1");
        QCOMPARE(result.javaVersion, "17.0.9");
        // 首页同时展示实际生效的 Java 版本与架构。
        QCOMPARE(result.javaArchitecture,
                 mcmeta::architecture(QSysInfo::currentCpuArchitecture()));
    }

    void mismatchIsActionableAndReselectingWorks()
    {
        Sample s;
        s.complete();
        const auto arch = QSysInfo::currentCpuArchitecture();
        const QByteArray other = arch == "arm64" ? "x86_64" : "aarch64";
        s.put(s.java + "/release", "JAVA_VERSION=\"8.0.2\"\nOS_ARCH=\"" + other + "\"");
        const auto bad = checkLocalGame(s.version, s.java).result();
        QVERIFY(!bad.ready());
        QVERIFY(bad.issues.join('\n').contains("Java 17"));
        QVERIFY(bad.notes.join('\n').contains(arch));
        s.put(s.java + "/release", "JAVA_VERSION=\"17\"\nOS_ARCH=\"" + arch.toUtf8() + "\"");
        QVERIFY(checkLocalGame(s.version, s.java).result().ready());
    }

    void reportsIncompleteFiles_data()
    {
        QTest::addColumn<QString>("scenario");
        QTest::addColumn<QString>("detail");
        QTest::newRow("library") << QString("library") << QString("core.jar");
        QTest::newRow("asset index") << QString("index") << QString("5.json");
        QTest::newRow("asset") << QString("asset") << QString("sound.ogg");
        QTest::newRow("wrong content") << QString("bad asset") << QString("sound.ogg");
        QTest::newRow("truncated client") << QString("partial client") << QString("1.20.1.jar");
    }

    void reportsIncompleteFiles()
    {
        QFETCH(QString, scenario);
        QFETCH(QString, detail);
        Sample s;
        s.complete(scenario);
        if (scenario == "bad asset") s.put(s.asset, "bad");
        if (scenario == "partial client") s.put(s.version + "/1.20.1.jar", "a");
        const auto result = checkLocalGame(s.version, s.java).result();
        QVERIFY(!result.ready());
        QVERIFY2(result.issues.join('\n').contains(detail), qPrintable(result.issues.join('\n')));
    }

    void requiresOnlyApplicableLibrariesAndLoggingConfig()
    {
        Sample s;
        s.complete();
        s.metadata.replace("\"libraries\":[", R"(
            "logging":{"client":{"file":{"id":"client-1.12.xml","size":3}}},
            "libraries":[
              {"rules":[{"action":"allow","os":{"name":"other"}}],
               "downloads":{"artifact":{"path":"other.jar"}}},
              {"rules":[{"action":"allow"},{"action":"disallow"}],
               "downloads":{"artifact":{"path":"blocked.jar"}}},
              {"rules":[{"action":"allow"}],"downloads":{"artifact":{"path":"native.jar"}}},
        )");
        s.put(s.version + "/1.20.1.json", s.metadata);
        const auto missing = checkLocalGame(s.version, s.java).result().issues.join('\n');
        QVERIFY(missing.contains("native.jar"));
        QVERIFY(missing.contains("client-1.12.xml"));
        s.put(s.game + "/libraries/native.jar", "lib");
        s.put(s.game + "/assets/log_configs/client-1.12.xml", "cfg");
        QVERIFY(checkLocalGame(s.version, s.java).result().ready());
    }

    void selectionResolvesAnUnambiguousVersionOnly()
    {
        Sample s;
        s.complete();
        QVERIFY(checkLocalGame(s.game, s.java).result().ready());
        s.put(s.game + "/versions/1.21/1.21.json", "{}");
        const auto ambiguous = checkLocalGame(s.game, s.java).result();
        QVERIFY(!ambiguous.ready());
        QVERIFY(ambiguous.issues.join('\n').contains("1.20.1"));
        QVERIFY(checkLocalGame(s.version + "/1.20.1.json", s.java).result().ready());
        QVERIFY(!checkLocalGame({}, s.java).result().ready());
    }

    void invalidMetadataNeverReportsReady_data()
    {
        QTest::addColumn<QString>("problem");
        for (const char *name : {"missing main", "no Java declaration", "invalid index", "escaped library",
                                 "mistaken executable", "inherited version", "invalid version id"})
            QTest::newRow(name) << QString::fromLatin1(name);
    }

    void invalidMetadataNeverReportsReady()
    {
        QFETCH(QString, problem);
        Sample s;
        s.complete();
        QString java = s.java;
        if (problem == "missing main") s.metadata.replace("mainClass", "other");
        if (problem == "no Java declaration") s.metadata.replace("majorVersion", "other");
        if (problem == "invalid index") s.put(s.game + "/assets/indexes/5.json", "{}");
        if (problem == "escaped library") {
            s.put(s.game + "/outside.jar", "abc");
            s.metadata.replace("demo/core.jar", "../outside.jar");
        }
        if (problem == "mistaken executable") {
            java = s.executable + ".exe";
            QVERIFY(QFile::copy(s.executable, java));
        }
        if (problem == "inherited version") s.metadata.replace("\"id\":\"1.20.1\"", "\"inheritsFrom\":\"1.20\",\"id\":\"1.20.1\"");
        if (problem == "invalid version id") s.metadata.replace("1.20.1", "");
        s.put(s.version + "/1.20.1.json", s.metadata);
        const auto result = checkLocalGame(s.version, java).result();
        QVERIFY(!result.ready());
        QVERIFY(!result.issues.isEmpty());
    }

    void cancellingAndCheckingLeaveOriginalsUntouched()
    {
        Sample s;
        s.complete();
        s.put(s.game + "/saves/测试世界/level.dat", "untouched world");
        const auto contents = [&s] {
            QMap<QString, QByteArray> original;
            QDirIterator files(s.temp.path(), QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
            while (files.hasNext()) {
                const auto path = files.next();
                QFile file(path);
                if (file.open(QIODevice::ReadOnly))
                    original.insert(QDir(s.temp.path()).relativeFilePath(path), file.readAll());
            }
            return original;
        };
        const auto before = contents();
        auto pending = checkLocalGame(s.game, s.java);
        pending.cancel();
        pending.waitForFinished();
        QVERIFY(checkLocalGame(s.game, s.java).result().ready());
        QCOMPARE(contents(), before);
    }

    void javaVersionTextIsInterpretedLikeRealRuntimes_data()
    {
        QTest::addColumn<QString>("reported");
        QTest::addColumn<int>("required");
        QTest::addColumn<bool>("accepted");
        // Recorded from Mojang java-runtime manifests and the jre-legacy release file.
        QTest::newRow("legacy 1.8.0_202 for a Java 8 game") << "1.8.0_202" << 8 << true;
        QTest::newRow("1.8.0_202 for a Java 17 game") << "1.8.0_202" << 17 << false;
        QTest::newRow("gamma 17.0.21.1 for a Java 17 game") << "17.0.21.1" << 17 << true;
        QTest::newRow("delta 21.0.13.1 for a Java 17 game") << "21.0.13.1" << 17 << true;
        QTest::newRow("beta 17.0.8.1 for a Java 21 game") << "17.0.8.1" << 21 << false;
        QTest::newRow("epsilon 25.0.5.1 for a Java 25 game") << "25.0.5.1" << 25 << true;
    }

    void javaVersionTextIsInterpretedLikeRealRuntimes()
    {
        QFETCH(QString, reported);
        QFETCH(int, required);
        QFETCH(bool, accepted);
        Sample s;
        s.complete();
        const auto arch = QSysInfo::currentCpuArchitecture();
        s.metadata.replace("\"majorVersion\":17",
                           QByteArray("\"majorVersion\":") + QByteArray::number(required));
        s.put(s.version + "/1.20.1.json", s.metadata);
        s.put(s.java + "/release", "JAVA_VERSION=\"" + reported.toUtf8() + "\"\nOS_ARCH=\""
            + arch.toUtf8() + "\"\n");
        const auto result = checkLocalGame(s.version, s.java).result();
        QCOMPARE(result.ready(), accepted);
        if (!accepted) QVERIFY(result.issues.join('\n').contains("Java"));
    }

    void unknownJavaArchitectureIsReportedButForeignArchitectureBlocks()
    {
        Sample s;
        s.complete();
        // Mojang's java-runtime-gamma release file has no OS_ARCH line: unknown, not a failure.
        s.put(s.java + "/release", "JAVA_VERSION=\"17.0.21.1\"\n");
        const auto noArch = checkLocalGame(s.version, s.java).result();
        QVERIFY2(noArch.ready(), qPrintable(noArch.issues.join('\n')));
        // 工单 07 的架构展示与工单 19 的架构核对共同保留：未知架构不阻止，但如实标注。
        QVERIFY(noArch.javaArchitecture.isEmpty());
        QVERIFY(noArch.notes.join('\n').contains("架构未核验"));

        // ADR 0002：启动前核对 Java 与原生库的架构；明确不符时不能报告就绪。
        const auto other = QSysInfo::currentCpuArchitecture() == "arm64" ? "x86_64" : "aarch64";
        s.put(s.java + "/release", "JAVA_VERSION=\"17.0.21.1\"\nOS_ARCH=\"" + QByteArray(other) + "\"\n");
        const auto foreign = checkLocalGame(s.version, s.java).result();
        // 工单 19 起：明确架构不符在检查阶段就失败（07 文档原本把这条交给 19）。
        QVERIFY(!foreign.ready());
        QVERIFY2(foreign.issues.join('\n').contains("架构"),
                 qPrintable(foreign.issues.join('\n')));
        QCOMPARE(foreign.gameArchitecture, QSysInfo::currentCpuArchitecture().toLower()
                                               .replace("amd64", "x86_64"));
        QVERIFY(!foreign.translated);
        // 工单 07 的能力保留：即使不通过，也报告识别到的实际 Java 架构。
        QCOMPARE(foreign.javaArchitecture, mcmeta::architecture(other));

        s.put(s.java + "/release", "JAVA_VERSION=\"17.0.21.1\"\nOS_ARCH=\""
            + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
        QVERIFY2(checkLocalGame(s.version, s.java).result().ready(), "matching Java must be ready");
    }

    void executableMetadataIdentifiesArchitectureWhenReleaseOmitsIt()
    {
        Sample s;
        s.complete();
        // 官方 Java 17 Linux release 没有 OS_ARCH：用可执行文件的 ELF 机器标识补足。
        s.put(s.java + "/release", "JAVA_VERSION=\"17.0.21.1\"\n");
        QByteArray header(64, '\0');
        header[0] = static_cast<char>(0x7f);
        header[1] = 'E';
        header[2] = 'L';
        header[3] = 'F';
        header[4] = 2;  // 64 位
        header[5] = 1;  // 小端
        const quint16 machine = QSysInfo::currentCpuArchitecture() == "arm64" ? 0xb7 : 0x3e;
        header[18] = static_cast<char>(machine & 0xff);
        header[19] = static_cast<char>((machine >> 8) & 0xff);
        // complete() 把样例设为只读：先恢复写权限再改写可执行文件内容。
        QVERIFY(QFile::setPermissions(s.executable, QFileDevice::ReadOwner
                                                       | QFileDevice::WriteOwner
                                                       | QFileDevice::ExeOwner));
        s.put(s.executable, header);
        QVERIFY(QFile::setPermissions(s.executable, QFileDevice::ReadOwner
                                                       | QFileDevice::ExeOwner));
        const auto result = checkLocalGame(s.version, s.java).result();
        QVERIFY2(result.ready(), qPrintable(result.issues.join('\n')));
        QCOMPARE(result.javaArchitecture,
                 mcmeta::architecture(QSysInfo::currentCpuArchitecture()));
        QVERIFY(!result.notes.join('\n').contains("架构未核验"));
    }

    void architectureSpecificLibraryVariantsAreCheckedForThisMachine()
    {
#ifndef Q_OS_LINUX
        QSKIP("The recorded variant names are Linux ones.");
#endif
        Sample s;
        s.complete();
        const bool arm = QSysInfo::currentCpuArchitecture() == "arm64";
        const QString own = arm ? "linux-aarch_64" : "linux-x86_64";
        const QString other = arm ? "linux-x86_64" : "linux-aarch_64";
        const auto variant = [](const QString &name) {
            const auto bytes = name.toUtf8();
            return QByteArray("{\"rules\":[{\"action\":\"allow\",\"os\":{\"name\":\"linux\"}}],"
                              "\"name\":\"io.netty:netty-transport-native-epoll:4.1.82.Final:")
                + bytes + "\",\"downloads\":{\"artifact\":{\"path\":\"" + bytes
                + ".jar\",\"size\":3}}}";
        };
        const QByteArray plain = "{\"downloads\":{\"artifact\":{\"path\":\"demo/core.jar\",\"size\":3}}}";
        s.metadata.replace(plain, variant(own) + ',' + variant(other));
        s.put(s.version + "/1.20.1.json", s.metadata);
        s.put(s.game + "/libraries/" + own + ".jar", "lib");
        const auto result = checkLocalGame(s.version, s.java).result();
        QVERIFY2(result.ready(), qPrintable(result.issues.join('\n')));
        QVERIFY(!result.issues.join('\n').contains(other));
    }

    void versionFolderOutsideVersionsCannotSilentlyLookElsewhere()
    {
        Sample s;
        s.complete();
        const auto stray = s.temp.filePath("stray/1.20.1");
        QVERIFY(QDir().mkpath(stray));
        QVERIFY(QFile::copy(s.version + "/1.20.1.json", stray + "/1.20.1.json"));
        const auto result = checkLocalGame(stray, s.java).result();
        QVERIFY(!result.ready());
        QVERIFY(result.issues.join('\n').contains("根目录"));
    }

    void recordedOneTwentyOneManifestIsJudgedForThisMachine()
    {
#ifndef Q_OS_LINUX
        QSKIP("The recorded 1.20.1 libraries are the Linux subset.");
#endif
        // Name, path and size recorded from the 1.20.1 manifest published by Mojang.
        struct Recorded { const char *name; const char *path; qint64 size; const char *os; };
        const Recorded libraries[] = {
            {"org.lwjgl:lwjgl:3.3.1", "org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1.jar", 724243, nullptr},
            {"org.lwjgl:lwjgl:3.3.1:natives-linux",
             "org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1-natives-linux.jar", 110704, "linux"},
            {"org.lwjgl:lwjgl:3.3.1:natives-macos-arm64",
             "org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1-natives-macos-arm64.jar", 42693, "osx"},
            {"io.netty:netty-transport-native-epoll:4.1.82.Final:linux-aarch_64",
             "io/netty/netty-transport-native-epoll/4.1.82.Final/"
             "netty-transport-native-epoll-4.1.82.Final-linux-aarch_64.jar", 39489, "linux"},
            {"io.netty:netty-transport-native-epoll:4.1.82.Final:linux-x86_64",
             "io/netty/netty-transport-native-epoll/4.1.82.Final/"
             "netty-transport-native-epoll-4.1.82.Final-linux-x86_64.jar", 37922, "linux"},
            {"org.slf4j:slf4j-api:2.0.1", "org/slf4j/slf4j-api/2.0.1/slf4j-api-2.0.1.jar", 61388, nullptr},
        };
        QTemporaryDir temp;
        const auto game = temp.filePath("游戏");
        const auto version = game + "/versions/1.20.1";
        const auto java = temp.filePath("jdk");
        auto writeSized = [](const QString &path, qint64 size) {
            QDir().mkpath(QFileInfo(path).absolutePath());
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly) || !file.resize(size)) return false;
            return true;
        };
        QStringList entries;
        for (const auto &library : libraries) {
            entries << QStringLiteral("{\"name\":\"%1\",%2\"downloads\":{\"artifact\":"
                                      "{\"path\":\"%3\",\"size\":%4}}}")
                           .arg(QString::fromLatin1(library.name),
                                library.os ? QStringLiteral("\"rules\":[{\"action\":\"allow\","
                                                             "\"os\":{\"name\":\"%1\"}}],")
                                                 .arg(QString::fromLatin1(library.os))
                                           : QString(),
                                QString::fromLatin1(library.path))
                           .arg(library.size);
            if (QString::fromLatin1(library.os) == "osx") continue;
            const bool foreignArch = QString::fromLatin1(library.name).endsWith("linux-aarch_64")
                && QSysInfo::currentCpuArchitecture() != "arm64";
            if (!foreignArch && !writeSized(game + "/libraries/" + QLatin1String(library.path), library.size))
                QFAIL("sample library could not be created");
        }
        const auto metadata = QStringLiteral(
            "{\"id\":\"1.20.1\",\"mainClass\":\"net.minecraft.client.main.Main\","
            "\"arguments\":{\"game\":[\"--version\"],\"jvm\":[\"-cp\"]},"
            "\"javaVersion\":{\"majorVersion\":17},"
            "\"downloads\":{\"client\":{\"size\":23028853}},"
            "\"libraries\":[%1],"
            "\"assetIndex\":{\"id\":\"5\"}}").arg(entries.join(','));
        QFile manifest(version + "/1.20.1.json");
        QVERIFY(QDir().mkpath(version));
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        QVERIFY(manifest.write(metadata.toUtf8()) > 0);
        manifest.close();
        QVERIFY(writeSized(version + "/1.20.1.jar", 23028853));
        const QString objectHash = QStringLiteral("a9993e364706816aba3e25717850c26c9cd0d89d");
        const auto index = QStringLiteral("{\"objects\":{\"minecraft/sounds/a.ogg\":"
                                          "{\"hash\":\"%1\",\"size\":3}}}").arg(objectHash);
        QVERIFY(writeSized(game + "/assets/indexes/5.json", 0));
        QVERIFY(writeSized(game + "/assets/objects/" + objectHash.left(2) + '/' + objectHash, 3));
        QFile object(game + "/assets/objects/" + objectHash.left(2) + '/' + objectHash);
        QVERIFY(object.open(QIODevice::WriteOnly));
        QVERIFY(object.write("abc") == 3);
        object.close();
        QFile indexFile(game + "/assets/indexes/5.json");
        QVERIFY(indexFile.open(QIODevice::WriteOnly));
        QVERIFY(indexFile.write(index.toUtf8()) > 0);
        indexFile.close();
        QVERIFY(writeSized(java + "/bin/java", 0));
        QVERIFY(QFile::setPermissions(java + "/bin/java",
                                      QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        QFile release(java + "/release");
        QVERIFY(release.open(QIODevice::WriteOnly));
        QVERIFY(release.write("JAVA_VERSION=\"17.0.21.1\"\n") > 0);
        release.close();

        const auto result = checkLocalGame(version, java).result();
        QVERIFY2(result.ready(), qPrintable(result.issues.join('\n')));
        QCOMPARE(result.version, QStringLiteral("1.20.1"));
        QCOMPARE(result.javaVersion, QStringLiteral("17.0.21.1"));
        QVERIFY(result.notes.join('\n').contains("架构"));

        QVERIFY(QFile::remove(game + "/libraries/org/lwjgl/lwjgl/3.3.1/"
                                     "lwjgl-3.3.1-natives-linux.jar"));
        const auto missing = checkLocalGame(version, java).result();
        QVERIFY(!missing.ready());
        QVERIFY2(missing.issues.join('\n').contains("org.lwjgl:lwjgl:3.3.1"),
                 qPrintable(missing.issues.join('\n')));
    }

    // 1.12.2 这类旧版正式版：minecraftArguments + classifiers 原生库，检查应与现代
    // 版本一样核对客户端、依赖库、原生库、资源索引与资源对象，并核对 Java 8。
    void legacyVersionWithMinecraftArgumentsIsReady()
    {
        LegacySample s;
        s.complete();
        const auto result = checkLocalGame(s.version, s.executable).result();
        QVERIFY2(result.ready(), qPrintable(result.issues.join('\n')));
        QCOMPARE(result.version, QStringLiteral("1.12.2"));
        QCOMPARE(result.javaVersion, QStringLiteral("1.8.0_202"));
        QVERIFY(result.notes.join('\n').contains(QStringLiteral("旧版启动参数")));
    }

    // 2013 年的 18 个版本没有 javaVersion 声明。官方清单里它们都是旧格式版本，
    // 按官方启动器默认的 Java 8 处理，但必须标成“未声明、兼容兜底”，不能当作已知。
    void legacyVersionWithoutJavaDeclarationUsesDocumentedFallback()
    {
        LegacySample s;
        s.put(s.version + "/1.12.2.json", s.metadataWithoutJava());
        s.complete();
        const auto result = checkLocalGame(s.version, s.executable).result();
        QVERIFY2(result.ready(), qPrintable(result.issues.join('\n')));
        const auto notes = result.notes.join('\n');
        QVERIFY2(notes.contains(QStringLiteral("未声明")), qPrintable(notes));
        QVERIFY2(notes.contains(QStringLiteral("jre-legacy")), qPrintable(notes));
        QVERIFY2(notes.contains(QStringLiteral("兼容兜底")), qPrintable(notes));
    }

    void legacyVersionWithoutJavaDeclarationStillChecksTheFallbackRuntime()
    {
        LegacySample s;
        s.put(s.version + "/1.12.2.json", s.metadataWithoutJava());
        s.complete();
        s.put(s.java + "/release", "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\""
            + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
        const auto result = checkLocalGame(s.version, s.executable).result();
        QVERIFY(!result.ready());
        QVERIFY2(result.issues.join('\n').contains(QStringLiteral("Java 8")),
                 qPrintable(result.issues.join('\n')));
    }

    void legacyClassifierNativesAreChecked()
    {
        LegacySample s;
        s.complete(QStringLiteral("native"));
        const auto result = checkLocalGame(s.version, s.executable).result();
        QVERIFY(!result.ready());
        QVERIFY2(result.issues.join('\n').contains(QStringLiteral("natives-")
                                                   + mcmeta::platformName()),
                 qPrintable(result.issues.join('\n')));
    }

    // 旧快照的 virtual 资源索引：对象仍按哈希校验，启动器负责建立按名字的目录，
    // 检查结果要把这一点说明白，不能把“对象齐备”误报成“资源已可用”。
    void legacyVirtualAssetLayoutIsReported()
    {
        LegacySample s;
        s.virtualIndex = true;
        s.complete();
        const auto result = checkLocalGame(s.version, s.executable).result();
        QVERIFY2(result.ready(), qPrintable(result.issues.join('\n')));
        const auto notes = result.notes.join('\n');
        QVERIFY2(notes.contains(QStringLiteral("virtual")), qPrintable(notes));
    }

    // 官方远古 Alpha / Beta：两者都声明 Java 8、使用旧启动参数与 pre-1.6
    // map_to_resources 资源布局；检查应报告这两条历史准备事项。
    void alphaAndBetaVersionsAreReadyWithJava8AndMappedResources_data()
    {
        QTest::addColumn<QString>("versionId");
        QTest::newRow("alpha-a1.2.6") << QStringLiteral("a1.2.6");
        QTest::newRow("beta-b1.7.3") << QStringLiteral("b1.7.3");
    }

    void alphaAndBetaVersionsAreReadyWithJava8AndMappedResources()
    {
        QFETCH(QString, versionId);
        AlphaBetaSample s(versionId);
        s.complete();
        const auto result = checkLocalGame(s.version, s.executable).result();
        QVERIFY2(result.ready(), qPrintable(result.issues.join('\n')));
        QCOMPARE(result.version, versionId);
        QCOMPARE(result.javaVersion, QStringLiteral("1.8.0_202"));
        QCOMPARE(result.gameArchitecture, QStringLiteral("x86_64"));
        const auto notes = result.notes.join('\n');
        QVERIFY2(notes.contains(QStringLiteral("旧版启动参数")), qPrintable(notes));
        QVERIFY2(notes.contains(QStringLiteral("map_to_resources")), qPrintable(notes));
    }

    // 必要文件或 Java 8 不可用时指出具体缺项；检查不删除已取得的有效文件。
    void alphaBetaMissingFilesAndRuntimeAreDiagnosedWithValidContentKept()
    {
        {
            AlphaBetaSample s(QStringLiteral("a1.2.6"));
            s.complete(QStringLiteral("native"));
            const auto result = checkLocalGame(s.version, s.executable).result();
            QVERIFY(!result.ready());
            QVERIFY2(result.issues.join('\n').contains("natives-" + mcmeta::platformName()),
                     qPrintable(result.issues.join('\n')));
            QVERIFY(QFileInfo(s.version + "/a1.2.6.jar").isFile());
        }
        {
            AlphaBetaSample s(QStringLiteral("b1.7.3"));
            s.complete(QStringLiteral("asset"));
            const auto result = checkLocalGame(s.version, s.executable).result();
            QVERIFY(!result.ready());
            QVERIFY2(result.issues.join('\n').contains(QStringLiteral("icons/icon_16x16.png")),
                     qPrintable(result.issues.join('\n')));
            QVERIFY(QFileInfo(s.version + "/b1.7.3.jar").isFile());
        }
        {
            AlphaBetaSample s(QStringLiteral("a1.2.6"));
            s.complete();
            s.put(s.java + "/release", "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\""
                + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
            const auto result = checkLocalGame(s.version, s.executable).result();
            QVERIFY(!result.ready());
            QVERIFY2(result.issues.join('\n').contains(QStringLiteral("Java 8")),
                     qPrintable(result.issues.join('\n')));
            QVERIFY(QFileInfo(s.version + "/a1.2.6.jar").isFile());
            QVERIFY(QFileInfo(s.game + "/assets/objects/" + s.assetHash.left(2) + '/'
                              + s.assetHash).isFile());
        }
        // 元数据缺失或被截断：不报就绪，已下载的客户端与资源仍保留。
        {
            AlphaBetaSample s(QStringLiteral("b1.7.3"));
            s.complete();
            QVERIFY(QFile::remove(s.version + "/b1.7.3.json"));
            const auto result = checkLocalGame(s.version, s.executable).result();
            QVERIFY(!result.ready());
            QVERIFY(!result.issues.isEmpty());
            QVERIFY(QFileInfo(s.version + "/b1.7.3.jar").isFile());
            s.put(s.version + "/b1.7.3.json", "{\"id\":\"b1.7.3\",");
            const auto truncated = checkLocalGame(s.version, s.executable).result();
            QVERIFY(!truncated.ready());
            QVERIFY(!truncated.issues.isEmpty());
            QVERIFY(QFileInfo(s.version + "/b1.7.3.jar").isFile());
        }
    }

    void injectedArm64CapabilitiesCoverTheFourRuntimePaths()
    {
        // 四条路径通过同一检查入口验证；ARM64 硬件不可用时用注入的平台能力模拟。
        const auto arm64 = [](TranslationSupport translation) {
            auto caps = platformCapabilities(QStringLiteral("linux"), QStringLiteral("arm64"));
            caps.translation = translation;
            caps.translationDetail = translation == TranslationSupport::Supported
                ? QStringLiteral("测试注入：系统支持 x64 转译")
                : QStringLiteral("Linux ARM64 没有系统级 x64 转译");
            RuntimeEnvironment environment;
            environment.capabilities = caps;
            return environment;
        };
        const auto x64OnlyLibraries = R"([
            {"name":"org.lwjgl:lwjgl:3.3.1",
             "downloads":{"artifact":{"path":"demo/core.jar","size":3}}},
            {"name":"org.lwjgl:lwjgl:3.3.1:natives-linux",
             "rules":[{"action":"allow","os":{"name":"linux"}}],
             "downloads":{"artifact":{"path":"demo/core-natives-linux.jar","size":3}}}
        ])";
        const auto arm64Natives = R"([
            {"name":"org.lwjgl:lwjgl:3.3.1",
             "downloads":{"artifact":{"path":"demo/core.jar","size":3}}},
            {"name":"org.lwjgl:lwjgl:3.3.1:natives-linux",
             "rules":[{"action":"allow","os":{"name":"linux"}}],
             "downloads":{"artifact":{"path":"demo/core-natives-linux.jar","size":3}}},
            {"name":"org.lwjgl:lwjgl:3.3.1:natives-linux-arm64",
             "rules":[{"action":"allow","os":{"name":"linux"}}],
             "downloads":{"artifact":{"path":"demo/core-natives-linux-arm64.jar","size":3}}}
        ])";

        // 1) 原生：本机 arm64 的 Java 与原生库齐备。
        {
            Sample s;
            s.complete();
            s.metadata.replace(
                R"("libraries":[{"downloads":{"artifact":{"path":"demo/core.jar","size":3}}}])",
                QByteArray("\"libraries\":") + arm64Natives);
            s.put(s.version + "/1.20.1.json", s.metadata);
            s.put(s.game + "/libraries/demo/core-natives-linux-arm64.jar", "arm");
            s.put(s.java + "/release", "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\"aarch64\"\n");
            const auto result = checkLocalGame(s.version, s.java, arm64(TranslationSupport::Unsupported)).result();
            QVERIFY2(result.ready(), qPrintable(result.issues.join('\n')));
            QCOMPARE(result.gameArchitecture, QStringLiteral("arm64"));
            QCOMPARE(result.runtimeChoice, QStringLiteral("原生"));
            QVERIFY(!result.translated);
        }

        // 2) 兼容库：官方缺 arm64 包，但存在已核实的原生兼容库时仍原生运行。
        {
            Sample s;
            s.complete();
            s.metadata.replace(
                R"("libraries":[{"downloads":{"artifact":{"path":"demo/core.jar","size":3}}}])",
                QByteArray("\"libraries\":") + x64OnlyLibraries);
            s.put(s.version + "/1.20.1.json", s.metadata);
            s.put(s.java + "/release", "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\"aarch64\"\n");
            const QByteArray compat = "compat-native";
            s.put(s.game + "/libraries/demo/core-natives-linux-arm64.jar", compat);
            NativeFallbackArtifact fallback;
            fallback.family = QStringLiteral("org.lwjgl:lwjgl:3.3.1");
            fallback.classifier = QStringLiteral("natives-linux-arm64");
            fallback.relativePath = QStringLiteral("demo/core-natives-linux-arm64.jar");
            fallback.sha1 = QString::fromLatin1(
                QCryptographicHash::hash(compat, QCryptographicHash::Sha1).toHex());
            fallback.size = compat.size();
            fallback.source = QStringLiteral("test");
            auto environment = arm64(TranslationSupport::Unsupported);
            environment.fallbacks = {fallback};
            const auto result = checkLocalGame(s.version, s.java, environment).result();
            QVERIFY2(result.ready(), qPrintable(result.issues.join('\n')));
            QCOMPARE(result.gameArchitecture, QStringLiteral("arm64"));
            QCOMPARE(result.runtimeChoice, QStringLiteral("兼容库"));
            QVERIFY2(result.notes.join('\n').contains(QStringLiteral("兼容库")),
                     qPrintable(result.notes.join('\n')));
        }

        // 3) 仅可转译：本机 arm64 缺原生库，系统支持时整套使用 x86_64。
        {
            Sample s;
            s.complete();
            s.metadata.replace(
                R"("libraries":[{"downloads":{"artifact":{"path":"demo/core.jar","size":3}}}])",
                QByteArray("\"libraries\":") + x64OnlyLibraries);
            s.put(s.version + "/1.20.1.json", s.metadata);
            s.put(s.game + "/libraries/demo/core-natives-linux.jar", "x64");
            s.put(s.java + "/release", "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\"x86_64\"\n");
            const auto result = checkLocalGame(s.version, s.java, arm64(TranslationSupport::Supported)).result();
            QVERIFY2(result.ready(), qPrintable(result.issues.join('\n')));
            QCOMPARE(result.gameArchitecture, QStringLiteral("x86_64"));
            QCOMPARE(result.runtimeChoice, QStringLiteral("转译"));
            QVERIFY(result.translated);
            QVERIFY2(result.notes.join('\n').contains(QStringLiteral("转译")),
                     qPrintable(result.notes.join('\n')));
        }

        // 4) 无可行组合：说明缺少的原生库与转译能力，实例与文件原样保留。
        {
            Sample s;
            s.complete();
            s.metadata.replace(
                R"("libraries":[{"downloads":{"artifact":{"path":"demo/core.jar","size":3}}}])",
                QByteArray("\"libraries\":") + x64OnlyLibraries);
            s.put(s.version + "/1.20.1.json", s.metadata);
            s.put(s.java + "/release", "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\"aarch64\"\n");
            const auto result = checkLocalGame(s.version, s.java, arm64(TranslationSupport::Unsupported)).result();
            QVERIFY(!result.ready());
            QCOMPARE(result.runtimeChoice, QStringLiteral("不可用"));
            QVERIFY(result.gameArchitecture.isEmpty());
            const auto issues = result.issues.join('\n');
            QVERIFY2(issues.contains(QStringLiteral("org.lwjgl:lwjgl:3.3.1")), qPrintable(issues));
            QVERIFY2(issues.contains(QStringLiteral("转译")), qPrintable(issues));
        }
    }
    // 关闭游戏完整性验证：真实跳过大小/校验值核对（损坏内容不再阻止），但保留最低启动条件（缺文件仍阻止）。
    void skippingGameIntegrityStillKeepsMinimumLaunchConditions()
    {
        Sample s;
        s.complete();
        // 资源内容损坏（同大小、哈希不符）：默认开启验证时阻止，关闭后跳过。
        s.put(s.asset, "bad");
        const auto strict = checkLocalGame(s.version, s.java, ReadinessOptions{true, true}).result();
        QVERIFY(!strict.ready());
        QVERIFY2(strict.issues.join('\n').contains(QStringLiteral("内容校验未通过")),
                 qPrintable(strict.issues.join('\n')));
        const auto skipped = checkLocalGame(s.version, s.java, ReadinessOptions{false, true}).result();
        QVERIFY2(skipped.ready(), qPrintable(skipped.issues.join('\n')));
        QVERIFY2(skipped.notes.join('\n').contains(QStringLiteral("跳过游戏文件完整性校验")),
                 qPrintable(skipped.notes.join('\n')));
        // 文件大小不符同样属于完整性：关闭后跳过。
        s.put(s.asset, "abc");
        s.put(s.version + "/1.20.1.jar", "a");
        QVERIFY(!checkLocalGame(s.version, s.java).result().ready());
        QVERIFY(checkLocalGame(s.version, s.java, ReadinessOptions{false, true}).result().ready());
        // 但最低启动条件仍在：缺库文件仍报告，不因关闭验证而误报就绪。
        QVERIFY(QFile::remove(s.executable));
        s.complete();
        s.put(s.asset, "bad");
        QVERIFY(QFile::remove(s.game + "/libraries/demo/core.jar"));
        const auto missing = checkLocalGame(s.version, s.java, ReadinessOptions{false, true}).result();
        QVERIFY(!missing.ready());
        QVERIFY2(missing.issues.join('\n').contains(QStringLiteral("core.jar")),
                 qPrintable(missing.issues.join('\n')));
        // 缺 Java 可执行文件仍是最低条件。
        s.put(s.game + "/libraries/demo/core.jar", "lib");
        s.put(s.asset, "bad");
        QVERIFY(QFile::remove(s.executable));
        const auto noJava = checkLocalGame(s.version, s.java, ReadinessOptions{false, false}).result();
        QVERIFY(!noJava.ready());
        QVERIFY2(noJava.issues.join('\n').contains(QStringLiteral("Java")),
                 qPrintable(noJava.issues.join('\n')));
    }

    // 关闭 Java 版本兼容性验证：跳过版本不符；可执行文件有效性与运行架构核对仍保留。
    void skippingJavaVersionStillKeepsExecutableAndArchitectureSafety()
    {
        Sample s;
        s.complete();
        const auto arch = QSysInfo::currentCpuArchitecture();
        // 游戏要求 Java 17，实际为 Java 8：默认阻止，关闭版本验证后放行。
        s.put(s.java + "/release", "JAVA_VERSION=\"1.8.0_202\"\nOS_ARCH=\"" + arch.toUtf8() + "\"\n");
        const auto strict = checkLocalGame(s.version, s.java, ReadinessOptions{true, true}).result();
        QVERIFY(!strict.ready());
        QVERIFY2(strict.issues.join('\n').contains(QStringLiteral("游戏需要 Java 17")),
                 qPrintable(strict.issues.join('\n')));
        const auto skipped = checkLocalGame(s.version, s.java, ReadinessOptions{true, false}).result();
        QVERIFY2(skipped.ready(), qPrintable(skipped.issues.join('\n')));
        QVERIFY2(skipped.notes.join('\n').contains(QStringLiteral("跳过 Java 版本兼容性校验")),
                 qPrintable(skipped.notes.join('\n')));
        QCOMPARE(skipped.javaVersion, QStringLiteral("1.8.0_202"));
        // 进程安全：架构不符即使关闭版本验证也阻止。
        const QString foreign = arch == QStringLiteral("x86_64") ? QStringLiteral("aarch64")
                                                                  : QStringLiteral("x86_64");
        s.put(s.java + "/release", "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\"" + foreign.toUtf8() + "\"\n");
        const auto wrongArch = checkLocalGame(s.version, s.java, ReadinessOptions{true, false}).result();
        QVERIFY(!wrongArch.ready());
        QVERIFY2(wrongArch.issues.join('\n').contains(QStringLiteral("架构")),
                 qPrintable(wrongArch.issues.join('\n')));
        // 版本验证关闭不影响可执行文件缺失检查。
        QVERIFY(QFile::remove(s.executable));
        const auto missing = checkLocalGame(s.version, s.java, ReadinessOptions{true, false}).result();
        QVERIFY(!missing.ready());
    }
};

QTEST_GUILESS_MAIN(ReadinessTests)
#include "tst_readiness.moc"
