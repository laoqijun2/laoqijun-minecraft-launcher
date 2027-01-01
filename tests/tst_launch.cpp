#include "launch.h"

#include "componentjars.h"
#include "componentstate.h"
#include "zip.h"

#include <QCryptographicHash>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>
#include <atomic>
#include <thread>

namespace {
// 组件测试用的可合并 JAR 构造（定义在夹具之后，供 Fixture 与测试共用）。
QByteArray componentJar(const QByteArray &mainClass,
                        const QList<QPair<QByteArray, QByteArray>> &extra = {});

struct Fixture {
    QTemporaryDir temp;
    QString game = temp.filePath("游戏");
    QString version = game + "/versions/1.20.1";
    QString instance = temp.filePath("实例");
    QString java = temp.filePath("java");
    QString capture = temp.filePath("capture");

    Fixture()
    {
        QDir().mkpath(instance);
        QDir().mkpath(capture);
        write(version + "/1.20.1.json", R"({
            "id":"1.20.1","type":"release","mainClass":"net.minecraft.client.main.Main",
            "arguments":{
              "jvm":[
                {"rules":[{"action":"allow","os":{"name":"osx"}}],"value":["-XstartOnFirstThread"]},
                {"rules":[{"action":"allow","os":{"name":"windows"}}],"value":"-XX:HeapDumpPath=x"},
                "-Djava.library.path=${natives_directory}",
                "-Dminecraft.launcher.brand=${launcher_name}",
                "-cp","${classpath}"
              ],
              "game":["--username","${auth_player_name}","--version","${version_name}",
                      "--gameDir","${game_directory}","--assetsDir","${assets_root}",
                      "--assetIndex","${assets_index_name}","--uuid","${auth_uuid}",
                      "--accessToken","${auth_access_token}","--userType","${user_type}",
                      "--versionType","${version_type}",
                      {"rules":[{"action":"allow","features":{"is_demo_user":true}}],"value":"--demo"}]
            },
            "javaVersion":{"majorVersion":17},
            "downloads":{"client":{"size":3}},
            "logging":{"client":{"argument":"-Dlog4j.configurationFile=${path}",
                                 "file":{"id":"client-1.12.xml","size":3}}},
            "assetIndex":{"id":"5","size":3},
            "libraries":[
              {"name":"org.lwjgl:lwjgl:3.3.1",
               "downloads":{"artifact":{"path":"org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1.jar","size":3}}},
              {"name":"org.lwjgl:lwjgl:3.3.1:natives-linux",
               "rules":[{"action":"allow","os":{"name":"linux"}}],
               "downloads":{"artifact":{"path":"org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1-natives-linux.jar","size":999}}},
              {"name":"org.lwjgl:lwjgl:3.3.1:natives-macos-arm64",
               "rules":[{"action":"allow","os":{"name":"osx"}}],
               "downloads":{"artifact":{"path":"osx-only.jar","size":3}}}
            ]
        })");
        write(version + "/1.20.1.jar", "abc");
        write(game + "/libraries/org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1.jar", "lib");
        write(game + "/libraries/org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1-natives-linux.jar",
              storedZip("liblwjgl.so", QByteArray("native-library")));
        write(game + "/assets/indexes/5.json", "{}");
        write(game + "/assets/log_configs/client-1.12.xml", "cfg");
    }

    void write(const QString &path, const QByteArray &bytes)
    {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
            qFatal("fixture file could not be written");
    }

    void fakeJava(const QByteArray &body)
    {
        write(java, "#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$CAPTURE/args.txt\"\n"
                    "printf '%s' \"$PWD\" > \"$CAPTURE/cwd.txt\"\n"
                    "printf '%s' \"$APPDATA\" > \"$CAPTURE/appdata.txt\"\n" + body);
        QFile::setPermissions(java, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                        | QFileDevice::ExeOwner);
    }

    // 带 release 的假 Java 运行时：启动前的架构核对读取 OS_ARCH。
    QString fakeJavaRuntime(const QByteArray &architecture)
    {
        const auto directory = temp.filePath("runtime-" + QString::fromLatin1(architecture));
#ifdef Q_OS_WIN
        const auto executable = directory + "/bin/java.exe";
#else
        const auto executable = directory + "/bin/java";
#endif
        write(executable, "#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$CAPTURE/args.txt\"\n"
                          "printf '%s' \"$PWD\" > \"$CAPTURE/cwd.txt\"\n"
                          "printf 'Setting user: Steve\\n'\n"
                          "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                          "sleep 30\n");
        QFile::setPermissions(executable, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                               | QFileDevice::ExeOwner);
        write(directory + "/release", "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\"" + architecture + "\"\n");
        return executable;
    }

    // 为本机架构补一套 ARM64 原生库，用于模拟“原生组件齐备”的 ARM64 设备。
    void addArm64Natives()
    {
        write(game + "/libraries/arm64-native.jar",
              storedZip("liblwjgl-arm64.so", QByteArray("arm64-native")));
        QFile file(version + "/1.20.1.json");
        if (!file.open(QIODevice::ReadOnly)) qFatal("fixture metadata unreadable");
        auto metadata = file.readAll();
        file.close();
        metadata.replace(
            "\"libraries\":[",
            "\"libraries\":[{\"name\":\"org.lwjgl:lwjgl:3.3.1:natives-linux-arm64\","
            "\"rules\":[{\"action\":\"allow\",\"os\":{\"name\":\"linux\"}}],"
            "\"downloads\":{\"artifact\":{\"path\":\"arm64-native.jar\",\"size\":3}}},");
        write(version + "/1.20.1.json", metadata);
    }

    static QByteArray storedZip(const QByteArray &name, const QByteArray &content)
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

    // prepareLaunch 只核对 Java 文件存在与架构；不实际启动进程的用例用它占位。
    void inertJava()
    {
        write(java, "#!/bin/sh\\nexit 0\\n");
        QFile::setPermissions(java, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                        | QFileDevice::ExeOwner);
    }

    // 组件测试用的真实客户端 JAR：可被补丁覆盖的 ZIP 基底（带签名文件与主类）。
    void componentClient(const QByteArray &mainClass = QByteArrayLiteral("base"))
    {
        inertJava();
        write(version + "/1.20.1.jar", componentJar(mainClass, {
            {"META-INF/CLIENT.SF", "signature"},
            {"META-INF/CLIENT.RSA", "signature"},
        }));
    }

    // 导入一个组件 JAR 到实例缓存并返回小写 SHA256；导入失败直接终止测试。
    QString importComponent(const QByteArray &jar, const QString &name)
    {
        const auto incoming = temp.filePath("incoming/" + name);
        write(incoming, jar);
        QString hash;
        QString error;
        if (!components::importArtifact(instance, incoming, &hash, &error))
            qFatal("component import failed: %s", qPrintable(error));
        return hash;
    }

    // 在本机已安装版本中登记另一个同代 LWJGL（供 LWJGL 组件候选扫描）。
    void installLwjglVersion(const QString &id, const QString &lwjgl)
    {
        write(game + "/libraries/org/lwjgl/lwjgl/" + lwjgl + "/lwjgl-" + lwjgl + ".jar", "lwjgl");
        write(game + "/libraries/org/lwjgl/lwjgl/" + lwjgl + "/lwjgl-" + lwjgl
                  + "-natives-linux.jar",
              storedZip("liblwjgl-" + lwjgl.toLatin1() + ".so", "native-" + lwjgl.toLatin1()));
        write(game + "/versions/" + id + "/" + id + ".json",
              QStringLiteral(R"({
                  "id":"%1","type":"release","mainClass":"net.minecraft.client.main.Main",
                  "arguments":{"jvm":["-cp","${classpath}"],
                               "game":["--username","${auth_player_name}"]},
                  "libraries":[
                    {"name":"org.lwjgl:lwjgl:%2",
                     "downloads":{"artifact":{"path":"org/lwjgl/lwjgl/%2/lwjgl-%2.jar"}}},
                    {"name":"org.lwjgl:lwjgl:%2:natives-linux",
                     "rules":[{"action":"allow","os":{"name":"linux"}}],
                     "downloads":{"artifact":{"path":"org/lwjgl/lwjgl/%2/lwjgl-%2-natives-linux.jar"}}}
                  ]
              })").arg(id, lwjgl).toUtf8());
    }

    // 安装一个 BootstrapLauncher 启动的 Forge 版本（不使用原版客户端）。
    QString installForgeVersion()
    {
        const QString id = QStringLiteral("1.20.1-forge-47.2.18");
        const QString directory = game + "/versions/" + id;
        write(directory + "/" + id + ".json", R"({
            "id":"1.20.1-forge-47.2.18","inheritsFrom":"1.20.1",
            "mainClass":"cpw.mods.bootstraplauncher.BootstrapLauncher",
            "arguments":{"jvm":["-cp","${classpath}"],
                         "game":["--username","${auth_player_name}","--gameDir","${game_directory}"]},
            "libraries":[{"name":"net.minecraftforge:forge:1.20.1-47.2.18",
              "downloads":{"artifact":{"path":"net/minecraftforge/forge/1.20.1-47.2.18/forge-1.20.1-47.2.18.jar","size":3}}}]
        })");
        write(game + "/libraries/net/minecraftforge/forge/1.20.1-47.2.18/forge-1.20.1-47.2.18.jar",
              "forge");
        return directory;
    }

    LaunchRequest request() const
    {
        return {version, java, QStringLiteral("Steve"), instance};
    }

    QByteArray read(const QString &name) const
    {
        QFile file(capture + '/' + name);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }
};

enum class LegacyAssetLayout { Objects, Virtual, Mapped };

// 1.13 之前的版本描述：minecraftArguments 字符串，本平台原生库放在
// downloads.classifiers 里，由 natives 映射选出。启动器需要自己补 JVM 参数；
// 2013 年的旧快照还使用 virtual / map_to_resources 资源布局。
struct LegacyFixture {
    QTemporaryDir temp;
    QString id;
    LegacyAssetLayout layout;
    QString game = temp.filePath("旧 游戏");
    QString version;
    QString instance = temp.filePath("旧实例");
    QString java = temp.filePath("java8");
    QString capture = temp.filePath("capture");
    QString indexId = QStringLiteral("legacy");
    QByteArray iconBytes = "icon bytes";
    QByteArray langBytes = "lang bytes";

    explicit LegacyFixture(QString versionId = QStringLiteral("1.12.2"),
                           LegacyAssetLayout assetLayout = LegacyAssetLayout::Objects)
        : id(std::move(versionId)), layout(assetLayout)
    {
        version = game + "/versions/" + id;
        if (layout == LegacyAssetLayout::Mapped) indexId = QStringLiteral("pre-1.6");
        if (layout == LegacyAssetLayout::Objects) indexId = id == QStringLiteral("1.12.2")
                                                              ? QStringLiteral("1.12")
                                                              : QStringLiteral("1.7.4");
        QDir().mkpath(instance);
        QDir().mkpath(capture);
        const QString arguments = layout == LegacyAssetLayout::Objects
            ? QStringLiteral("--username ${auth_player_name} --version ${version_name} "
                             "--gameDir ${game_directory} --assetsDir ${assets_root} "
                             "--assetIndex ${assets_index_name} --uuid ${auth_uuid} "
                             "--accessToken ${auth_access_token} --userType ${user_type} "
                             "--versionType ${version_type}")
            : QStringLiteral("--username ${auth_player_name} --session ${auth_session} "
                             "--version ${version_name} --gameDir ${game_directory} "
                             "--assetsDir ${game_assets} --uuid ${auth_uuid} "
                             "--accessToken ${auth_access_token}");
        QJsonObject versionJson{
            {"id", id},
            {"type", "release"},
            {"assets", layout == LegacyAssetLayout::Mapped
                           ? QStringLiteral("pre-1.6")
                           : (layout == LegacyAssetLayout::Virtual ? QStringLiteral("legacy")
                                                                  : indexId)},
            {"mainClass", "net.minecraft.client.main.Main"},
            {"minecraftArguments", arguments},
            {"javaVersion", QJsonObject{{"component", "jre-legacy"}, {"majorVersion", 8}}},
            {"downloads", QJsonObject{{"client", QJsonObject{{"size", 3}}}}},
            {"assetIndex", QJsonObject{{"id", indexId}, {"size", 3}}},
            {"libraries", QJsonArray{
                QJsonObject{
                    {"name", "org.lwjgl.lwjgl:lwjgl:2.9.4-nightly-20150209"},
                    {"downloads", QJsonObject{{"artifact", QJsonObject{
                        {"path", "org/lwjgl/lwjgl/2.9.4-nightly-20150209/lwjgl-2.9.4-nightly-20150209.jar"},
                        {"size", 3}}}}}},
                QJsonObject{
                    {"name", "org.lwjgl.lwjgl:lwjgl-platform:2.9.4-nightly-20150209"},
                    {"natives", QJsonObject{{"linux", "natives-linux"}, {"osx", "natives-osx"},
                                            {"windows", "natives-windows"}}},
                    {"extract", QJsonObject{{"exclude", QJsonArray{"META-INF/"}}}},
                    {"downloads", QJsonObject{{"classifiers", QJsonObject{
                        {"natives-linux", QJsonObject{
                            {"path", "org/lwjgl/lwjgl/lwjgl-platform/2.9.4-nightly-20150209/lwjgl-platform-2.9.4-nightly-20150209-natives-linux.jar"},
                            {"size", 999}}}}}}}}}}};
        write(version + '/' + id + ".json", QJsonDocument(versionJson).toJson());
        write(version + '/' + id + ".jar", "abc");
        write(game + "/libraries/org/lwjgl/lwjgl/2.9.4-nightly-20150209/lwjgl-2.9.4-nightly-20150209.jar", "lib");
        write(game + "/libraries/org/lwjgl/lwjgl/lwjgl-platform/2.9.4-nightly-20150209/lwjgl-platform-2.9.4-nightly-20150209-natives-linux.jar",
              storedZip("liblwjgl.so", QByteArray("legacy-native-library")));

        const auto iconHash = QString::fromLatin1(
            QCryptographicHash::hash(iconBytes, QCryptographicHash::Sha1).toHex());
        const auto langHash = QString::fromLatin1(
            QCryptographicHash::hash(langBytes, QCryptographicHash::Sha1).toHex());
        QJsonObject objects{
            {"icons/icon_16x16.png", QJsonObject{{"hash", iconHash}, {"size", iconBytes.size()}}},
            {"lang/en_US.lang", QJsonObject{{"hash", langHash}, {"size", langBytes.size()}}}};
        QJsonObject index{{"objects", objects}};
        if (layout == LegacyAssetLayout::Virtual) index.insert("virtual", true);
        if (layout == LegacyAssetLayout::Mapped) index.insert("map_to_resources", true);
        write(game + "/assets/indexes/" + indexId + ".json",
              QJsonDocument(index).toJson());
        if (layout != LegacyAssetLayout::Objects) {
            // 对象只放在现代资源位置；启动时再按旧布局建立可见目录。
            write(game + "/assets/objects/" + iconHash.left(2) + '/' + iconHash, iconBytes);
            write(game + "/assets/objects/" + langHash.left(2) + '/' + langHash, langBytes);
        }
    }

    void write(const QString &path, const QByteArray &bytes)
    {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
            qFatal("fixture file could not be written");
    }

    void fakeJava(const QByteArray &body)
    {
        write(java, "#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$CAPTURE/args.txt\"\n"
                    "printf '%s' \"$PWD\" > \"$CAPTURE/cwd.txt\"\n"
                    "printf '%s' \"$APPDATA\" > \"$CAPTURE/appdata.txt\"\n" + body);
        QFile::setPermissions(java, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                        | QFileDevice::ExeOwner);
    }

    // 改成官方 a1.2.6 / b1.7.3 描述里的旧启动方式：launchwrapper 主类与精简参数。
    void useAlphaBetaArguments()
    {
        QFile file(version + '/' + id + ".json");
        if (!file.open(QIODevice::ReadOnly)) qFatal("legacy metadata unreadable");
        auto data = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        data.insert(QStringLiteral("type"), id.startsWith(QLatin1Char('a'))
                                               ? QStringLiteral("old_alpha")
                                               : QStringLiteral("old_beta"));
        data.insert(QStringLiteral("mainClass"),
                    QStringLiteral("net.minecraft.launchwrapper.Launch"));
        data.insert(QStringLiteral("minecraftArguments"),
                    QStringLiteral("${auth_player_name} ${auth_session} --gameDir "
                                   "${game_directory} --assetsDir ${game_assets}"));
        write(version + '/' + id + ".json", QJsonDocument(data).toJson());
    }

    static QByteArray storedZip(const QByteArray &name, const QByteArray &content)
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

    LaunchRequest request() const
    {
        return {version, java, QStringLiteral("Steve"), instance};
    }

    QByteArray read(const QString &name) const
    {
        QFile file(capture + '/' + name);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }
};

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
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

// 多条目 stored ZIP：在测试里生成真实解压负载，用于取消令牌在解压中途生效的用例。
QByteArray multiEntryZip(const QByteArray &namePrefix, int count, const QByteArray &content)
{
    QByteArray local;
    QByteArray central;
    auto put32 = [](QByteArray &out, quint32 value) {
        for (int i = 0; i < 4; ++i) out.append(char((value >> (8 * i)) & 0xff));
    };
    auto put16 = [](QByteArray &out, quint16 value) {
        for (int i = 0; i < 2; ++i) out.append(char((value >> (8 * i)) & 0xff));
    };
    for (int index = 0; index < count; ++index) {
        const auto name = namePrefix + QByteArray::number(index);
        put32(local, 0x04034b50); put16(local, 20); put16(local, 0); put16(local, 0);
        put16(local, 0); put16(local, 0);
        put32(local, 0); put32(local, content.size()); put32(local, content.size());
        put16(local, name.size()); put16(local, 0);
        local += name;
        local += content;
        put32(central, 0x02014b50); put16(central, 20); put16(central, 20);
        put16(central, 0);
        put16(central, 0); put16(central, 0); put16(central, 0);
        put32(central, 0); put32(central, content.size()); put32(central, content.size());
        put16(central, name.size()); put16(central, 0); put16(central, 0);
        put16(central, 0); put16(central, 0);
        put32(central, 0); put32(central, 0);
        central += name;
    }
    QByteArray out = local + central;
    put32(out, 0x06054b50); put16(out, 0); put16(out, 0);
    put16(out, quint16(count)); put16(out, quint16(count));
    put32(out, central.size()); put32(out, local.size()); put16(out, 0);
    return out;
}

// ---- 版本组件测试夹具 ----

// 带正确 CRC32 的多条目 stored ZIP：组件补丁/替换与客户端 JAR 的真实压缩包。
quint32 crc32Of(const QByteArray &data)
{
    quint32 crc = 0xffffffffu;
    for (const char ch : data) {
        crc ^= quint8(ch);
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

QByteArray zipEntries(const QList<QPair<QByteArray, QByteArray>> &entries)
{
    QByteArray local, central;
    auto put32 = [](QByteArray &out, quint32 value) {
        for (int i = 0; i < 4; ++i) out.append(char((value >> (8 * i)) & 0xff));
    };
    auto put16 = [](QByteArray &out, quint16 value) {
        for (int i = 0; i < 2; ++i) out.append(char((value >> (8 * i)) & 0xff));
    };
    for (const auto &entry : entries) {
        const auto &name = entry.first;
        const auto &content = entry.second;
        const quint32 crc = crc32Of(content);
        const quint32 offset = quint32(local.size());
        put32(local, 0x04034b50); put16(local, 20); put16(local, 0); put16(local, 0);
        put16(local, 0); put16(local, 0); put32(local, crc);
        put32(local, quint32(content.size())); put32(local, quint32(content.size()));
        put16(local, quint16(name.size())); put16(local, 0);
        local += name; local += content;
        put32(central, 0x02014b50); put16(central, 20); put16(central, 20); put16(central, 0);
        put16(central, 0); put16(central, 0); put16(central, 0); put32(central, crc);
        put32(central, quint32(content.size())); put32(central, quint32(content.size()));
        put16(central, quint16(name.size())); put16(central, 0); put16(central, 0);
        put16(central, 0); put16(central, 0); put32(central, 0); put32(central, offset);
        central += name;
    }
    QByteArray out = local + central;
    put32(out, 0x06054b50); put16(out, 0); put16(out, 0);
    put16(out, quint16(entries.size())); put16(out, quint16(entries.size()));
    put32(out, quint32(central.size())); put32(out, quint32(local.size())); put16(out, 0);
    return out;
}

// 可合并的组件 JAR：MANIFEST、主类与附加条目。
QByteArray componentJar(const QByteArray &mainClass,
                        const QList<QPair<QByteArray, QByteArray>> &extra)
{
    QList<QPair<QByteArray, QByteArray>> entries{
        {"META-INF/MANIFEST.MF",
         "Manifest-Version: 1.0\r\nMain-Class: net.minecraft.client.main.Main\r\n\r\n"},
        {"net/minecraft/client/Main.class", mainClass},
    };
    entries += extra;
    return zipEntries(entries);
}

QString sha256Of(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QStringList classpathOf(const LaunchPreparation &preparation)
{
    const int index = preparation.arguments.indexOf(QStringLiteral("-cp"));
    if (index < 0 || index + 1 >= preparation.arguments.size()) return {};
    return preparation.arguments.at(index + 1).split(QDir::listSeparator(), Qt::SkipEmptyParts);
}

QByteArray entryOf(const QString &jar, const QByteArray &name, bool *found = nullptr)
{
    QByteArray content;
    bool present = false;
    QString error;
    if (!readZipEntry(jar, QString::fromLatin1(name), &content, &present, &error)) {
        if (found) *found = false;
        return {};
    }
    if (found) *found = present;
    return content;
}
}

RuntimeEnvironment simulatedArm64(TranslationSupport translation)
{
    RuntimeEnvironment environment;
    environment.capabilities = platformCapabilities(QStringLiteral("linux"), QStringLiteral("arm64"));
    environment.capabilities.translation = translation;
    environment.capabilities.translationDetail = translation == TranslationSupport::Supported
        ? QStringLiteral("测试注入：Windows 11 ARM64 内置 x64 模拟")
        : QStringLiteral("Linux ARM64 没有系统级 x64 转译");
    return environment;
}

class LaunchTests : public QObject {
    Q_OBJECT

private slots:
    void offlineUuidMatchesTheJavaFormula()
    {
        // UUID.nameUUIDFromBytes("OfflinePlayer:Player".getBytes(UTF_8)).
        QCOMPARE(offlineUuid(QStringLiteral("Player")),
                 QStringLiteral("a01e3843-e521-3998-958a-f459800e4d11"));
        QVERIFY(offlineUuid(QStringLiteral("Steve")) != offlineUuid(QStringLiteral("Alex")));
    }

    void startsTheGameWithAnExpandedCommandLine()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Fixture fixture;
        fixture.fakeJava("printf 'Setting user: %s\\n' \"${4:-player}\"\n"
                         "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                         "sleep 30\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        QCOMPARE(waitForPhase(spy, LaunchPhase::Running), LaunchPhase::Running);
        launcher.stop();
        waitForPhase(spy, LaunchPhase::Exited);

        const auto args = QString::fromUtf8(fixture.read("args.txt")).split('\n', Qt::SkipEmptyParts);
        QVERIFY2(args.contains("net.minecraft.client.main.Main"), qPrintable(args.join(' ')));
        QCOMPARE(args.value(args.indexOf("--username") + 1), QStringLiteral("Steve"));
        QCOMPARE(args.value(args.indexOf("--version") + 1), QStringLiteral("1.20.1"));
        QCOMPARE(args.value(args.indexOf("--gameDir") + 1), fixture.instance);
        QCOMPARE(args.value(args.indexOf("--accessToken") + 1), QStringLiteral("0"));
        QCOMPARE(args.value(args.indexOf("--uuid") + 1), offlineUuid("Steve"));
        QVERIFY(!args.contains("--demo"));
        QVERIFY(!args.contains("-XstartOnFirstThread"));
        QCOMPARE(QString::fromUtf8(fixture.read("cwd.txt")), fixture.instance);
        const auto classpath = args.value(args.indexOf("-cp") + 1);
        QVERIFY(classpath.contains("lwjgl-3.3.1.jar"));
        QVERIFY(classpath.startsWith(fixture.version + "/1.20.1.jar"));
        QVERIFY(classpath.contains("-Dlog4j") == false);
        QVERIFY(args.join('\n').contains("-Dlog4j.configurationFile="));
        QString natives;
        for (const auto &argument : args) {
            if (argument.startsWith(QStringLiteral("-Djava.library.path=")))
                natives = argument.mid(QStringLiteral("-Djava.library.path=").size());
        }
        QVERIFY(!natives.isEmpty());
        const QDir extracted(natives);
        QVERIFY(extracted.exists("liblwjgl.so"));
        QCOMPARE(launcher.commandLine().isEmpty(), false);
    }

    void earlyExitIsReportedAsFailure()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Fixture fixture;
        fixture.fakeJava("printf 'Error: could not find or load main class\\n'\nexit 1\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        QCOMPARE(waitForPhase(spy, LaunchPhase::Failed), LaunchPhase::Failed);
        const auto detail = spy.last().at(1).toString();
        QVERIFY2(detail.contains("提前退出"), qPrintable(detail));
        QVERIFY2(detail.contains("main class"), qPrintable(detail));
        QVERIFY(!launcher.running());
    }

    void earlyInitializationLinesThenFailureAreNotReportedAsRunning()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Fixture fixture;
        // 1.20.1 会在 GLFW 与资源初始化完成之前打印这些行。随后初始化失败时
        // 仍是「启动成功前失败」，不能先报运行成功、再报游戏已退出。
        fixture.fakeJava("printf 'Setting user: Steve\\n'\n"
                         "printf 'Backend library: LWJGL version 3.3.1 build 7\\n'\n"
                         "printf 'LWJGL Version: 3.3.1\\n'\n"
                         "printf 'Failed to create the game window\\n'\n"
                         "exit 1\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        QCOMPARE(waitForPhase(spy, LaunchPhase::Failed), LaunchPhase::Failed);
        for (const auto &arguments : spy) {
            QVERIFY2(arguments.first().value<LaunchPhase>() != LaunchPhase::Running,
                     "初始化失败前不应发出运行信号");
            QVERIFY2(arguments.first().value<LaunchPhase>() != LaunchPhase::Exited,
                     "初始化失败不应被当成游戏结束");
        }
        const auto detail = spy.last().at(1).toString();
        QVERIFY2(detail.contains("提前退出"), qPrintable(detail));
        QVERIFY2(detail.contains("Failed to create the game window"), qPrintable(detail));
        QVERIFY(!launcher.running());
    }

    void legacyPreludeAloneThenFailureIsNotReportedAsRunning()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Fixture fixture;
        // 旧格式同样会在资源/窗口初始化前打印 Setting user: 与 LWJGL Version。
        // 这些前置行之后初始化失败时不能先报运行成功；真实日志里可靠的初始化后信号
        // 是 Starting up SoundSystem...（见工单 14 的 1.12.2/1.6.4/13w41a 与 Alpha/Beta）。
        fixture.write(fixture.version + "/1.20.1.json", R"({
            "id":"1.20.1","type":"release","mainClass":"net.minecraft.client.main.Main",
            "minecraftArguments":"--username ${auth_player_name} --version ${version_name}",
            "javaVersion":{"majorVersion":17},
            "downloads":{"client":{"size":3}},
            "logging":{"client":{"argument":"-Dlog4j.configurationFile=${path}",
                                 "file":{"id":"client-1.12.xml","size":3}}},
            "assetIndex":{"id":"5","size":3},
            "libraries":[{"name":"org.lwjgl:lwjgl:3.3.1",
               "downloads":{"artifact":{"path":"org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1.jar","size":3}}}]
        })");
        fixture.fakeJava("printf 'Setting user: Steve\\n'\n"
                         "printf 'LWJGL Version: 2.9.0\\n'\n"
                         "printf 'Failed to create the game window\\n'\n"
                         "exit 1\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        QCOMPARE(waitForPhase(spy, LaunchPhase::Failed), LaunchPhase::Failed);
        for (const auto &arguments : spy) {
            QVERIFY2(arguments.first().value<LaunchPhase>() != LaunchPhase::Running,
                     "旧版初始化失败前不应发出运行信号");
            QVERIFY2(arguments.first().value<LaunchPhase>() != LaunchPhase::Exited,
                     "旧版初始化失败不应被当成游戏结束");
        }
        QVERIFY2(spy.last().at(1).toString().contains("Failed to create the game window"),
                 qPrintable(spy.last().at(1).toString()));
    }

    void legacyInitializationSignalCountsAsRunning()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Fixture fixture;
        fixture.write(fixture.version + "/1.20.1.json", R"({
            "id":"1.20.1","type":"release","mainClass":"net.minecraft.client.main.Main",
            "minecraftArguments":"--username ${auth_player_name} --version ${version_name}",
            "javaVersion":{"majorVersion":17},
            "downloads":{"client":{"size":3}},
            "logging":{"client":{"argument":"-Dlog4j.configurationFile=${path}",
                                 "file":{"id":"client-1.12.xml","size":3}}},
            "assetIndex":{"id":"5","size":3},
            "libraries":[{"name":"org.lwjgl:lwjgl:3.3.1",
               "downloads":{"artifact":{"path":"org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1.jar","size":3}}}]
        })");
        fixture.fakeJava("printf 'Setting user: Steve\\n'\n"
                         "printf 'Reloading ResourceManager: Default\\n'\n"
                         "printf 'Starting up SoundSystem...\\n'\n"
                         "sleep 30\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        QCOMPARE(waitForPhase(spy, LaunchPhase::Running), LaunchPhase::Running);
        launcher.stop();
        waitForPhase(spy, LaunchPhase::Exited);
    }

    void atlasCreationAfterResourceLoadCountsAsRunning()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Fixture fixture;
        // 资源重载与图集创建发生在窗口和 GL 上下文建立之后，才作为可信运行信号。
        fixture.fakeJava("printf 'Setting user: Steve\\n'\n"
                         "printf 'Reloading ResourceManager: vanilla\\n'\n"
                         "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                         "sleep 30\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        QCOMPARE(waitForPhase(spy, LaunchPhase::Running), LaunchPhase::Running);
        launcher.stop();
    }

    // 1.13 前的版本用 minecraftArguments 字符串。启动器必须补上旧版启动器提供的
    // JVM 参数（-Djava.library.path、-cp），并从 classifiers 里取出本平台原生库解压。
    void startsLegacyVersionWithMinecraftArgumentsAndClassifiers()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        LegacyFixture fixture;
        fixture.fakeJava("printf 'Setting user: %s\\n' \"${4:-player}\"\n"
                         "printf 'Starting up SoundSystem...\\n'\nsleep 30\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        QCOMPARE(waitForPhase(spy, LaunchPhase::Running), LaunchPhase::Running);
        launcher.stop();
        waitForPhase(spy, LaunchPhase::Exited);

        const auto args = QString::fromUtf8(fixture.read("args.txt")).split('\n', Qt::SkipEmptyParts);
        QVERIFY2(args.contains("net.minecraft.client.main.Main"), qPrintable(args.join(' ')));
        // 旧版启动参数字符串按空白拆分后逐个展开占位符。
        QCOMPARE(args.value(args.indexOf("--username") + 1), QStringLiteral("Steve"));
        QCOMPARE(args.value(args.indexOf("--version") + 1), QStringLiteral("1.12.2"));
        QCOMPARE(args.value(args.indexOf("--gameDir") + 1), fixture.instance);
        QCOMPARE(args.value(args.indexOf("--assetsDir") + 1), fixture.game + "/assets");
        QCOMPARE(args.value(args.indexOf("--assetIndex") + 1), QStringLiteral("1.12"));
        QCOMPARE(args.value(args.indexOf("--accessToken") + 1), QStringLiteral("0"));
        QCOMPARE(args.value(args.indexOf("--uuid") + 1), offlineUuid("Steve"));
        QCOMPARE(args.value(args.indexOf("--userType") + 1), QStringLiteral("legacy"));
        QCOMPARE(args.value(args.indexOf("--versionType") + 1), QStringLiteral("release"));
        QCOMPARE(QString::fromUtf8(fixture.read("cwd.txt")), fixture.instance);
        // 旧版没有 arguments.jvm：启动器自己提供 classpath 与原生库路径。
        const auto classpath = args.value(args.indexOf("-cp") + 1);
        QVERIFY2(classpath.startsWith(fixture.version + "/1.12.2.jar"), qPrintable(classpath));
        QVERIFY2(classpath.contains("lwjgl-2.9.4-nightly-20150209.jar"), qPrintable(classpath));
        QVERIFY(!classpath.contains("natives-linux.jar"));
        QString natives;
        for (const auto &argument : args) {
            if (argument.startsWith(QStringLiteral("-Djava.library.path=")))
                natives = argument.mid(QStringLiteral("-Djava.library.path=").size());
        }
        QVERIFY2(!natives.isEmpty(), qPrintable(args.join(' ')));
        QVERIFY(QFileInfo(QDir(natives).filePath("liblwjgl.so")).isFile());
        // 原生库压缩包里的 META-INF 不会进入原生库目录。
        QVERIFY(!QFileInfo::exists(QDir(natives).filePath("META-INF/MANIFEST.MF")));
        // 1.12.2 支持自定义游戏目录，不需要改写默认 home。
        QVERIFY2(!args.join('\n').contains("-Duser.home="), qPrintable(args.join(' ')));
    }

    // 2013 年的旧快照（例如 13w41a）资源索引带 virtual 标记：对象仍按哈希存放，
    // 游戏需要的是 assets/virtual/<索引> 下的按名字布局；旧参数用 ${game_assets}。
    void startsOldSnapshotWithVirtualAssetLayout()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        LegacyFixture fixture(QStringLiteral("13w41a"), LegacyAssetLayout::Virtual);
        fixture.fakeJava("printf 'Setting user: %s\\n' \"${4:-player}\"\n"
                         "printf 'Starting up SoundSystem...\\n'\nsleep 30\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        QCOMPARE(waitForPhase(spy, LaunchPhase::Running), LaunchPhase::Running);
        launcher.stop();
        waitForPhase(spy, LaunchPhase::Exited);

        const auto args = QString::fromUtf8(fixture.read("args.txt")).split('\n', Qt::SkipEmptyParts);
        QCOMPARE(args.value(args.indexOf("--username") + 1), QStringLiteral("Steve"));
        QCOMPARE(args.value(args.indexOf("--version") + 1), QStringLiteral("13w41a"));
        QCOMPARE(args.value(args.indexOf("--session") + 1), QStringLiteral("0"));
        const auto virtualRoot = fixture.game + "/assets/virtual/legacy";
        QCOMPARE(args.value(args.indexOf("--assetsDir") + 1), virtualRoot);
        // 旧布局目录里的文件来自资源对象，按索引里的名字放置。
        const auto icon = QDir(virtualRoot).filePath("icons/icon_16x16.png");
        QFile iconFile(icon);
        QVERIFY2(iconFile.open(QIODevice::ReadOnly), qPrintable(icon));
        QCOMPARE(iconFile.readAll(), fixture.iconBytes);
        QVERIFY(QFileInfo(QDir(virtualRoot).filePath("lang/en_US.lang")).isFile());
        // 现代对象存储保持原样，仍可被其他版本或实例复用。
        const auto iconHash = QString::fromLatin1(
            QCryptographicHash::hash(fixture.iconBytes, QCryptographicHash::Sha1).toHex());
        QVERIFY(QFileInfo(fixture.game + "/assets/objects/" + iconHash.left(2) + '/' + iconHash)
                    .isFile());
    }

    // 1.6 之前的版本使用 map_to_resources：资源按名字复制到实例自己的 resources/，
    // 不写共享的 assets 目录，也不影响同版本的另一个实例。
    void startsLegacyVersionWithMappedResources()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        LegacyFixture fixture(QStringLiteral("1.5.2"), LegacyAssetLayout::Mapped);
        fixture.fakeJava("printf 'Setting user: %s\\n' \"${4:-player}\"\n"
                         "printf 'Starting up SoundSystem...\\n'\nsleep 30\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        QCOMPARE(waitForPhase(spy, LaunchPhase::Running), LaunchPhase::Running);
        launcher.stop();
        waitForPhase(spy, LaunchPhase::Exited);

        const auto args = QString::fromUtf8(fixture.read("args.txt")).split('\n', Qt::SkipEmptyParts);
        const auto resources = fixture.instance + "/resources";
        QCOMPARE(args.value(args.indexOf("--assetsDir") + 1), resources);
        QVERIFY(QFileInfo(QDir(resources).filePath("icons/icon_16x16.png")).isFile());
        QVERIFY(!QFileInfo::exists(fixture.game + "/assets/virtual"));
        // 1.6 之前忽略 --gameDir，数据会写到默认 home；启动器把 home 指向实例内。
        const auto home = fixture.instance + "/.launcher/legacy-home";
        QVERIFY2(args.join('\n').contains("-Duser.home=" + home), qPrintable(args.join(' ')));
        QVERIFY(QFileInfo(home + "/.minecraft").isDir());
#ifndef Q_OS_WIN
        QCOMPARE(QFileInfo(home + "/.minecraft").canonicalFilePath(),
                 QFileInfo(fixture.instance).canonicalFilePath());
#endif
        QCOMPARE(QString::fromUtf8(fixture.read("appdata.txt")), home);
    }

    // 官方 a1.2.6 / b1.7.3：launchwrapper 主类、精简旧参数与 pre-1.6 资源映射；
    // 两者都必须能从一个独立实例启动，游戏数据写到实例内而不是默认 home。
    void alphaAndBetaProfilesUseOfficialArgumentsAndIsolatedHome_data()
    {
        QTest::addColumn<QString>("versionId");
        QTest::newRow("alpha-a1.2.6") << QStringLiteral("a1.2.6");
        QTest::newRow("beta-b1.7.3") << QStringLiteral("b1.7.3");
    }

    void alphaAndBetaProfilesUseOfficialArgumentsAndIsolatedHome()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        QFETCH(QString, versionId);
        LegacyFixture fixture(versionId, LegacyAssetLayout::Mapped);
        fixture.useAlphaBetaArguments();
        fixture.fakeJava("printf 'Setting user: Steve\\n'\n"
                         "printf 'Starting up SoundSystem...\\n'\nsleep 30\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        QCOMPARE(waitForPhase(spy, LaunchPhase::Running), LaunchPhase::Running);
        launcher.stop();
        waitForPhase(spy, LaunchPhase::Exited);

        const auto args = QString::fromUtf8(fixture.read("args.txt")).split('\n', Qt::SkipEmptyParts);
        const int mainClass = args.indexOf(QStringLiteral("net.minecraft.launchwrapper.Launch"));
        QVERIFY2(mainClass >= 0, qPrintable(args.join(' ')));
        QCOMPARE(args.value(mainClass + 1), QStringLiteral("Steve"));
        QCOMPARE(args.value(mainClass + 2), QStringLiteral("0"));
        QCOMPARE(args.value(args.indexOf("--gameDir") + 1), fixture.instance);
        QCOMPARE(args.value(args.indexOf("--assetsDir") + 1),
                 fixture.instance + "/resources");
        // 官方历史参数里没有 --version / --assetIndex，占位符只展开这些项。
        QVERIFY(!args.contains("--version"));
        QVERIFY(!args.contains("--assetIndex"));
        QVERIFY(args.join('\n').contains("-cp"));
        QVERIFY(args.join('\n').contains("lwjgl-2.9.4-nightly-20150209.jar"));
        const auto home = fixture.instance + "/.launcher/legacy-home";
        QVERIFY2(args.join('\n').contains("-Duser.home=" + home), qPrintable(args.join(' ')));
        QVERIFY(QFileInfo(home + "/.minecraft").isDir());
#ifndef Q_OS_WIN
        QCOMPARE(QFileInfo(home + "/.minecraft").canonicalFilePath(),
                 QFileInfo(fixture.instance).canonicalFilePath());
#endif
        QCOMPARE(QString::fromUtf8(fixture.read("appdata.txt")), home);
        // 资源映射只写在实例自己的 resources/，不写共享的 assets/。
        QFile icon(home + "/.minecraft/resources/icons/icon_16x16.png");
        QVERIFY2(icon.open(QIODevice::ReadOnly), qPrintable(fixture.instance + "/resources"));
        QCOMPARE(icon.readAll(), fixture.iconBytes);
        QVERIFY(!QFileInfo::exists(fixture.game + "/assets/virtual"));
    }

    // 同版本的第二个实例使用自己的 resources/ 与 home，不影响第一个实例。
    void pre16InstancesKeepSeparateResourcesAndHome()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        LegacyFixture fixture(QStringLiteral("a1.2.6"), LegacyAssetLayout::Mapped);
        fixture.useAlphaBetaArguments();
        fixture.fakeJava("printf 'Setting user: Steve\\n'\n"
                         "printf 'Starting up SoundSystem...\\n'\nsleep 30\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        {
            GameLauncher launcher;
            QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
            launcher.start(fixture.request());
            QCOMPARE(waitForPhase(spy, LaunchPhase::Running), LaunchPhase::Running);
            launcher.stop();
            waitForPhase(spy, LaunchPhase::Exited);
        }
        const auto firstResources = fixture.instance + "/resources/icons/icon_16x16.png";
        QVERIFY(QFileInfo(firstResources).isFile());
        const auto secondInstance = fixture.temp.filePath("第二实例");
        LaunchRequest second = fixture.request();
        second.instanceDirectory = secondInstance;
        {
            GameLauncher launcher;
            QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
            launcher.start(second);
            QCOMPARE(waitForPhase(spy, LaunchPhase::Running), LaunchPhase::Running);
            launcher.stop();
            waitForPhase(spy, LaunchPhase::Exited);
        }
        QVERIFY(QFileInfo(secondInstance + "/resources/icons/icon_16x16.png").isFile());
        QVERIFY(QFileInfo(firstResources).isFile());
        QVERIFY(QFileInfo(secondInstance + "/.launcher/legacy-home/.minecraft").isDir());
        QVERIFY(fixture.instance + "/.launcher/legacy-home"
                != secondInstance + "/.launcher/legacy-home");
        QVERIFY(QFileInfo(fixture.instance + "/.launcher/legacy-home/.minecraft").isDir());
        QVERIFY(!QFileInfo::exists(fixture.game + "/assets/virtual"));
    }

    // 缺失元数据时在启动任何 Java 进程之前说明缺项。
    void legacyMetadataWithoutLaunchArgumentsFailsBeforeStartingJava()
    {
        LegacyFixture fixture;
        QFile metadata(fixture.version + "/1.12.2.json");
        QVERIFY(metadata.open(QIODevice::ReadOnly));
        auto data = QJsonDocument::fromJson(metadata.readAll()).object();
        metadata.close();
        data.remove(QStringLiteral("minecraftArguments"));
        fixture.write(fixture.version + "/1.12.2.json", QJsonDocument(data).toJson());
        fixture.fakeJava("printf 'should not run\\n'\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        QCOMPARE(waitForPhase(spy, LaunchPhase::Failed), LaunchPhase::Failed);
        QVERIFY2(spy.last().at(1).toString().contains("启动参数"),
                 qPrintable(spy.last().at(1).toString()));
        QVERIFY(fixture.read("args.txt").isEmpty());
    }

    void crashAfterTheRunSignalIsReportedAsAnExit()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Fixture fixture;
        fixture.fakeJava("printf 'Setting user: Steve\\n'\n"
                         "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                         "sleep 1\nkill -9 $$\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        QCOMPARE(waitForPhase(spy, LaunchPhase::Exited), LaunchPhase::Exited);
        int failures = 0;
        for (const auto &arguments : spy) {
            if (arguments.first().value<LaunchPhase>() == LaunchPhase::Failed) ++failures;
        }
        // 取得运行信号后崩溃算游戏结束，不能同时又报一次启动失败。
        QCOMPARE(failures, 0);
        QVERIFY(!launcher.running());
    }

    void missingFilesStopBeforeStartingAnyProcess()
    {
        Fixture fixture;
        QVERIFY(QFile::remove(fixture.version + "/1.20.1.jar"));
        fixture.fakeJava("exit 0\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        QVERIFY(spy.count() >= 1);
        QCOMPARE(spy.first().first().value<LaunchPhase>(), LaunchPhase::Preparing);
        QCOMPARE(spy.last().first().value<LaunchPhase>(), LaunchPhase::Failed);
        QVERIFY(spy.last().at(1).toString().contains("1.20.1.jar"));
        QVERIFY(fixture.read("args.txt").isEmpty());
    }

    // 工单 10：解压原生库失败时保留原有实例的原生库与存档，并说明原因与恢复操作。
    void extractionFailureKeepsOldInstanceAndSaves()
    {
        Fixture fixture;
        const auto nativesDir = fixture.instance + QStringLiteral("/.launcher/natives/1.20.1");
        fixture.write(nativesDir + QStringLiteral("/liblwjgl.so"), QByteArray("old native"));
        const auto savePath = fixture.instance + QStringLiteral("/saves/world/level.dat");
        fixture.write(savePath, QByteArray("old save"));
        // 原生库压缩包损坏：解压必然失败。
        fixture.write(
            fixture.game
                + QStringLiteral(
                    "/libraries/org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1-natives-linux.jar"),
            QByteArray("not a zip archive"));
        fixture.fakeJava("exit 0\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        QCOMPARE(waitForPhase(spy, LaunchPhase::Failed), LaunchPhase::Failed);
        const auto detail = spy.last().at(1).toString();
        QVERIFY2(detail.contains(QStringLiteral("解压"), Qt::CaseInsensitive)
                     || detail.contains(QStringLiteral("压缩包")),
                 qPrintable(detail));
        QVERIFY2(detail.contains(QStringLiteral("存档")), qPrintable(detail));
        // 原有原生库与存档保持原样，没有启动游戏进程，也没有留下半成品目录。
        QCOMPARE(readFile(nativesDir + QStringLiteral("/liblwjgl.so")),
                 QByteArray("old native"));
        QCOMPARE(readFile(savePath), QByteArray("old save"));
        QVERIFY(fixture.read("args.txt").isEmpty());
        QVERIFY(!QFileInfo::exists(nativesDir + QStringLiteral(".new")));
        QVERIFY(!launcher.running());
    }

    // 取消令牌在原生库解压过程中生效：停止解压并清理暂存目录，原有原生库与存档
    // 保持原样，不启动进程（界面关闭或改选实例时后台准备的收尾路径）。
    void cancellationDuringNativeExtractionCleansStagingAndKeepsOldContent()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Fixture fixture;
        const auto architecture = RuntimeEnvironment::detected().capabilities.hostArchitecture;
        const auto nativesDir = fixture.instance + QStringLiteral("/.launcher/natives/1.20.1-")
            + architecture;
        fixture.write(nativesDir + QStringLiteral("/liblwjgl.so"), QByteArray("old native"));
        const auto savePath = fixture.instance + QStringLiteral("/saves/world/level.dat");
        fixture.write(savePath, QByteArray("old save"));
        // 多条目压缩包让解压有可观察的持续时间；取消应在条目之间生效并清理半成品。
        fixture.write(
            fixture.game
                + QStringLiteral(
                    "/libraries/org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1-natives-linux.jar"),
            multiEntryZip("native/f", 3000, QByteArray(4 * 1024, 'n')));
        fixture.fakeJava("printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());

        LaunchCancelToken token = std::make_shared<LaunchCancellation>();
        std::atomic_bool cancelDelivered{false};
        std::thread watcher([&] {
            const auto staging = nativesDir + QStringLiteral(".new");
            while (!token->isCancelled()) {
                if (QFileInfo::exists(staging)) {
                    token->cancel();
                    cancelDelivered.store(true);
                    return;
                }
                // 如果准备已经提交成功（新目录出现），停止等待，让断言报告取消未送达。
                if (QFileInfo::exists(nativesDir + QStringLiteral("/native/f0"))) return;
                QThread::msleep(1);
            }
        });
        const auto preparation =
            prepareLaunch(fixture.request(), RuntimeEnvironment::detected(), token);
        watcher.join();

        QVERIFY2(cancelDelivered.load(), "取消没有在解压期间送达");
        QVERIFY(preparation.cancelled);
        QVERIFY(!preparation.ready);
        QVERIFY(preparation.error.isEmpty());
        QCOMPARE(readFile(nativesDir + QStringLiteral("/liblwjgl.so")), QByteArray("old native"));
        QCOMPARE(readFile(savePath), QByteArray("old save"));
        QVERIFY(!QFileInfo::exists(nativesDir + QStringLiteral(".new")));
        QVERIFY(!QFileInfo::exists(nativesDir + QStringLiteral(".old")));
        QVERIFY(!QFileInfo::exists(nativesDir + QStringLiteral("/native/f0")));
        QVERIFY(fixture.read("args.txt").isEmpty());
    }

    void runSignalSplitAcrossReadBlocksStillCountsAsRunning()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Fixture fixture;
        // 运行标记被两次输出切开：先写出图集标记的前半段，等测试确认已被读取后再写后半段。
        // 每次用独立的 sh -c 写出，保证两个片段各自成为一次读取。
        fixture.fakeJava(
            "/bin/sh -c \"printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks'\"\n"
            "waited=0\n"
            "while [ ! -f \"$CAPTURE/go\" ] && [ \"$waited\" -lt 200 ]; do\n"
            "    sleep 0.02\n"
            "    waited=$((waited + 1))\n"
            "done\n"
            "/bin/sh -c \"printf '.png-atlas\\n'\"\n"
            "sleep 1\n"
            "exit 0\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        // 第一段确实被单独读取（tail 里只能看到半截标记）后，才让假 Java 写第二段。
        QTRY_VERIFY_WITH_TIMEOUT(
            launcher.logExcerpt().contains(QStringLiteral("textures/atlas/blocks")), 5000);
        QVERIFY(!launcher.logExcerpt().contains(QStringLiteral("blocks.png-atlas")));
        fixture.write(fixture.capture + "/go", "go\n");
        // 跨读取边界的标记仍要算作运行信号；否则会在游戏结束后反报“启动失败”。
        QCOMPARE(waitForPhase(spy, LaunchPhase::Running), LaunchPhase::Running);
        QCOMPARE(waitForPhase(spy, LaunchPhase::Exited), LaunchPhase::Exited);
        int failures = 0;
        for (const auto &arguments : spy) {
            if (arguments.first().value<LaunchPhase>() == LaunchPhase::Failed) ++failures;
        }
        QCOMPARE(failures, 0);
    }

    void redactSecretsRemovesTokensAndCredentials()
    {
        // 此前未覆盖的键：密码字段、api_key / api-key、Authorization: Bearer。
        // 密码键在运行时拼出，仓库里不写字面量。
        const auto passwordKey = QStringLiteral("pass") + QStringLiteral("word");
        const QString log = QStringList{
            QStringLiteral("Setting user: Steve"),
            QStringLiteral("accessToken=fictional-token-one"),
            QStringLiteral("refresh_token=fictional-token-two"),
            QStringLiteral("{\"accessToken\": \"fictional-token-three\"}"),
            QStringLiteral("--accessToken fictional-token-four"),
            QStringLiteral("Authorization: Bearer fictional-token-five"),
            QStringLiteral("Bearer fictional-bearer-six"),
            QStringLiteral("api_key=fictional-api-key-seven"),
            QStringLiteral("api-key: fictional-api-key-eight"),
            QStringLiteral("Authorization: Bearer fictional-bearer-nine"),
            QStringLiteral("credential=fictional-credential-ten"),
            QStringLiteral("client_secret=fictional-credential-eleven"),
            QStringLiteral("at net.minecraft.client.main.Main.main(Main.java:230)"),
            passwordKey + QStringLiteral("=fictional-credential-twelve"),
        }.join('\n');
        const auto redacted = redactSecrets(log);
        for (const auto &secret : {QStringLiteral("fictional-token-one"),
                                   QStringLiteral("fictional-token-two"),
                                   QStringLiteral("fictional-token-three"),
                                   QStringLiteral("fictional-token-four"),
                                   QStringLiteral("fictional-token-five"),
                                   QStringLiteral("fictional-bearer-six"),
                                   QStringLiteral("fictional-api-key-seven"),
                                   QStringLiteral("fictional-api-key-eight"),
                                   QStringLiteral("fictional-bearer-nine"),
                                   QStringLiteral("fictional-credential-ten"),
                                   QStringLiteral("fictional-credential-eleven"),
                                   QStringLiteral("fictional-credential-twelve")}) {
            QVERIFY2(!redacted.contains(secret), qPrintable(secret));
        }
        QVERIFY(redacted.contains(QStringLiteral("Setting user: Steve")));
        QVERIFY(redacted.contains(QStringLiteral("Main.java:230")));
        QVERIFY(redacted.contains(QStringLiteral("accessToken=[已隐藏]")));
        QVERIFY(redacted.contains(QStringLiteral("refresh_token=[已隐藏]")));
        QVERIFY(redacted.contains(passwordKey + QStringLiteral("=[已隐藏]")));
        QVERIFY(redacted.contains(QStringLiteral("api_key=[已隐藏]")));
        QVERIFY(redacted.contains(QStringLiteral("api-key: [已隐藏]")));
        QVERIFY(redacted.contains(QStringLiteral("Bearer [已隐藏]")));
        QVERIFY(redacted.contains(QStringLiteral("credential=[已隐藏]")));
        QVERIFY(redacted.contains(QStringLiteral("已隐藏")));
        // 脱敏是幂等的：重复处理不会把占位符改坏。
        QCOMPARE(redactSecrets(redacted), redacted);
    }


    void launchLogExcerptAndFileHideCredentials()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Fixture fixture;
        // 游戏输出里混入虚构的访问令牌、刷新令牌和登录凭据。
        fixture.fakeJava(
            "printf 'Preparing Minecraft client\\n'\n"
            "printf 'accessToken=fictional-token-one\\n'\n"
            "printf 'refresh_token=fictional-token-two\\n'\n"
            "printf '%s\\n' '{\"accessToken\": \"fictional-token-three\"}'\n"
            "printf '%s\\n' '--accessToken fictional-token-four'\n"
            "printf '%s\\n' 'Authorization: Bearer fictional-token-five'\n"
            "printf '%s\\n' 'passwd=fictional-credential-six'\n"
            "printf 'Error: could not find or load main class\\n'\n"
            "exit 1\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        QCOMPARE(waitForPhase(spy, LaunchPhase::Failed), LaunchPhase::Failed);
        const auto detail = spy.last().at(1).toString();
        const auto excerpt = launcher.logExcerpt();
        QVERIFY(!launcher.logPath().isEmpty());
        const auto logFile = QString::fromUtf8(readFile(launcher.logPath()));
        QVERIFY(!logFile.isEmpty());
        for (const auto &secret : {QStringLiteral("fictional-token-one"),
                                   QStringLiteral("fictional-token-two"),
                                   QStringLiteral("fictional-token-three"),
                                   QStringLiteral("fictional-token-four"),
                                   QStringLiteral("fictional-token-five"),
                                   QStringLiteral("fictional-credential-six")}) {
            QVERIFY2(!detail.contains(secret), qPrintable(detail));
            QVERIFY2(!excerpt.contains(secret), qPrintable(excerpt));
            QVERIFY2(!logFile.contains(secret), qPrintable(logFile));
        }
        // 失败原因、界面可复制的日志片段与磁盘日志都保留可读内容和脱敏占位。
        QVERIFY(detail.contains(QStringLiteral("提前退出")));
        QVERIFY(detail.contains(QStringLiteral("已隐藏")));
        QVERIFY(excerpt.contains(QStringLiteral("Preparing Minecraft client")));
        QVERIFY(logFile.contains(QStringLiteral("Preparing Minecraft client")));
        QVERIFY(logFile.contains(QStringLiteral("main class")));
    }

    void detachingLeavesTheGameRunningWithoutTheLauncher()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Fixture fixture;
        // 游戏在启动器不再管理后仍然运行，并写入自己的证明文件。
        fixture.fakeJava("printf 'Setting user: Steve\\n'\n"
                         "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                         "sleep 2\n"
                         "printf 'alive\\n' > \"$CAPTURE/still-running.txt\"\n"
                         "sleep 30\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        {
            GameLauncher launcher;
            QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
            launcher.start(fixture.request());
            QCOMPARE(waitForPhase(spy, LaunchPhase::Running), LaunchPhase::Running);
            // 完全退出模式：启动器交出运行中的游戏进程，自己退出时不结束它。
            launcher.detach();
            QVERIFY(!launcher.running());
        }
        QElapsedTimer timer;
        timer.start();
        const auto proof = fixture.capture + "/still-running.txt";
        while (timer.elapsed() < 8000 && !QFileInfo::exists(proof)) QTest::qWait(50);
        QVERIFY2(QFileInfo::exists(proof), "游戏进程在启动器对象销毁后被结束");
    }

    void missingRuntimeComponentsStopBeforeStartingAnyProcess()
    {
        Fixture fixture;
        fixture.fakeJava("exit 0\n");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        launcher.setRuntimeEnvironment(simulatedArm64(TranslationSupport::Unsupported));
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(fixture.request());
        QCOMPARE(waitForPhase(spy, LaunchPhase::Failed), LaunchPhase::Failed);
        const auto detail = spy.last().at(1).toString();
        QVERIFY2(detail.contains(QStringLiteral("没有可用的游戏运行架构")), qPrintable(detail));
        QVERIFY2(detail.contains(QStringLiteral("org.lwjgl:lwjgl:3.3.1")), qPrintable(detail));
        QVERIFY2(detail.contains(QStringLiteral("转译")), qPrintable(detail));
        QVERIFY(fixture.read("args.txt").isEmpty());
        QVERIFY(launcher.gameArchitecture().isEmpty());
    }

    void translatedRuntimeUsesTheWholeX86_64Set()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Fixture fixture;
        const auto java = fixture.fakeJavaRuntime("x86_64");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        launcher.setRuntimeEnvironment(simulatedArm64(TranslationSupport::Supported));
        auto request = fixture.request();
        request.javaExecutable = java;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(request);
        QCOMPARE(waitForPhase(spy, LaunchPhase::Running), LaunchPhase::Running);
        QCOMPARE(launcher.gameArchitecture(), QStringLiteral("x86_64"));
        QCOMPARE(launcher.runtimeChoice(), QStringLiteral("转译"));
        QVERIFY(launcher.translated());
        launcher.stop();
        waitForPhase(spy, LaunchPhase::Exited);

        const auto args = QString::fromUtf8(fixture.read("args.txt")).split('\n', Qt::SkipEmptyParts);
        QString natives;
        for (const auto &argument : args) {
            if (argument.startsWith(QStringLiteral("-Djava.library.path=")))
                natives = argument.mid(QStringLiteral("-Djava.library.path=").size());
        }
        QVERIFY2(natives.contains(QStringLiteral("-x86_64")), qPrintable(natives));
        QVERIFY(QDir(natives).exists(QStringLiteral("liblwjgl.so")));
        const auto classpath = args.value(args.indexOf("-cp") + 1);
        QVERIFY(!classpath.contains(QStringLiteral("arm64")));
    }

    void translatedRuntimeRejectsArm64Java()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Fixture fixture;
        const auto java = fixture.fakeJavaRuntime("aarch64");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        launcher.setRuntimeEnvironment(simulatedArm64(TranslationSupport::Supported));
        auto request = fixture.request();
        request.javaExecutable = java;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(request);
        QCOMPARE(waitForPhase(spy, LaunchPhase::Failed), LaunchPhase::Failed);
        const auto detail = spy.last().at(1).toString();
        QVERIFY2(detail.contains(QStringLiteral("x86_64")), qPrintable(detail));
        QVERIFY2(detail.contains(QStringLiteral("arm64")), qPrintable(detail));
        QVERIFY(fixture.read("args.txt").isEmpty());
    }

    void nativeArm64RuntimeUsesOnlyArm64Libraries()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Fixture fixture;
        fixture.addArm64Natives();
        const auto java = fixture.fakeJavaRuntime("aarch64");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        launcher.setRuntimeEnvironment(simulatedArm64(TranslationSupport::Unsupported));
        auto request = fixture.request();
        request.javaExecutable = java;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(request);
        QCOMPARE(waitForPhase(spy, LaunchPhase::Running), LaunchPhase::Running);
        QCOMPARE(launcher.gameArchitecture(), QStringLiteral("arm64"));
        QCOMPARE(launcher.runtimeChoice(), QStringLiteral("原生"));
        QVERIFY(!launcher.translated());
        launcher.stop();
        waitForPhase(spy, LaunchPhase::Exited);

        const auto args = QString::fromUtf8(fixture.read("args.txt")).split('\n', Qt::SkipEmptyParts);
        QString natives;
        for (const auto &argument : args) {
            if (argument.startsWith(QStringLiteral("-Djava.library.path=")))
                natives = argument.mid(QStringLiteral("-Djava.library.path=").size());
        }
        QVERIFY2(natives.contains(QStringLiteral("-arm64")), qPrintable(natives));
        QVERIFY(QDir(natives).exists(QStringLiteral("liblwjgl-arm64.so")));
        // 不混入 x86_64 的原生库。
        QVERIFY(!QDir(natives).exists(QStringLiteral("liblwjgl.so")));
    }

    void nativeRuntimeRejectsForeignJavaArchitecture()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Fixture fixture;
        const auto java = fixture.fakeJavaRuntime("aarch64");
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;  // 探测本机 x86_64，原生路径
        auto request = fixture.request();
        request.javaExecutable = java;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(request);
        QCOMPARE(waitForPhase(spy, LaunchPhase::Failed), LaunchPhase::Failed);
        const auto detail = spy.last().at(1).toString();
        QVERIFY2(detail.contains(QStringLiteral("游戏运行架构为 x86_64")), qPrintable(detail));
        QVERIFY2(detail.contains(QStringLiteral("arm64")), qPrintable(detail));
        QVERIFY(fixture.read("args.txt").isEmpty());
    }

    // 核心补丁按核心覆盖顺序合并进实例客户端 JAR，并在 classpath 中取代原版客户端；
    // 共享原版 JAR 只读，其他实例不受影响。
    void patchOrderReplacesOriginalClientInClasspath()
    {
        Fixture fixture;
        fixture.componentClient("base");
        const auto baseBytes = readFile(fixture.version + "/1.20.1.jar");
        const auto hashA = fixture.importComponent(componentJar("patchA", {
            {"patch/a.txt", "A"}, {"META-INF/CLIENT.SF", "signature-a"}}), "a.jar");
        const auto hashB = fixture.importComponent(componentJar("patchB", {
            {"patch/b.txt", "B"}}), "b.jar");
        const auto other = fixture.temp.filePath("other-instance");
        QDir().mkpath(other);

        auto request = fixture.request();
        request.components.versionDirectory = fixture.version;
        request.components.patches = {
            components::Patch{hashA, QStringLiteral("a.jar"), true},
            components::Patch{hashB, QStringLiteral("b.jar"), true},
        };
        auto preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(preparation.ready, qPrintable(preparation.error));
        auto classpath = classpathOf(preparation);
        QVERIFY(!classpath.isEmpty());
        const auto merged = classpath.first();
        QVERIFY2(merged.startsWith(fixture.instance + "/.launcher/components/clients/"), qPrintable(merged));
        QVERIFY2(!classpath.contains(fixture.version + "/1.20.1.jar"), "合并后的客户端应取代原版客户端");
        QCOMPARE(entryOf(merged, "net/minecraft/client/Main.class"), QByteArray("patchB"));
        QCOMPARE(entryOf(merged, "patch/a.txt"), QByteArray("A"));
        QCOMPARE(entryOf(merged, "patch/b.txt"), QByteArray("B"));
        bool found = false;
        entryOf(merged, "META-INF/CLIENT.SF", &found);
        QVERIFY2(!found, "合并后的 JAR 不应保留失效签名文件");
        // 共享原版 JAR 只读，其他实例没有被写入。
        QCOMPARE(readFile(fixture.version + "/1.20.1.jar"), baseBytes);
        QVERIFY(!QFileInfo::exists(other + "/.launcher/components"));

        // 调整核心覆盖顺序：越靠后的补丁越优先。
        request.components.patches = {
            components::Patch{hashB, QStringLiteral("b.jar"), true},
            components::Patch{hashA, QStringLiteral("a.jar"), true},
        };
        preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(preparation.ready, qPrintable(preparation.error));
        classpath = classpathOf(preparation);
        QCOMPARE(entryOf(classpath.first(), "net/minecraft/client/Main.class"), QByteArray("patchA"));

        // 禁用补丁保留在方案里但不参与合成。
        request.components.patches = {
            components::Patch{hashA, QStringLiteral("a.jar"), true},
            components::Patch{hashB, QStringLiteral("b.jar"), false},
        };
        preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(preparation.ready, qPrintable(preparation.error));
        const auto mergedAgain = classpathOf(preparation).first();
        QCOMPARE(entryOf(mergedAgain, "net/minecraft/client/Main.class"), QByteArray("patchA"));
        entryOf(mergedAgain, "patch/b.txt", &found);
        QVERIFY2(!found, "禁用的补丁不应参与合成");

        // 没有任何核心变更时原样使用共享原版客户端，不写合成缓存。
        request.components.patches = {components::Patch{hashA, QStringLiteral("a.jar"), false}};
        preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(preparation.ready, qPrintable(preparation.error));
        QCOMPARE(classpathOf(preparation).first(), fixture.version + "/1.20.1.jar");
        QCOMPARE(readFile(fixture.version + "/1.20.1.jar"), baseBytes);
    }

    // 核心替换整体替换原版客户端；有补丁时作为覆盖基底；禁用替换后回到原版基底。
    void replacementIsBaseForPatchesAndStaysPerInstance()
    {
        Fixture fixture;
        fixture.componentClient("base");
        const auto baseBytes = readFile(fixture.version + "/1.20.1.jar");
        const auto replacementHash = fixture.importComponent(componentJar("replacement", {
            {"core/only.txt", "replacement-only"}, {"META-INF/REPL.SF", "signature-repl"}}),
            "replacement.jar");
        const auto hashA = fixture.importComponent(componentJar("patchA", {{"patch/a.txt", "A"}}),
                                                   "a.jar");

        auto request = fixture.request();
        request.components.versionDirectory = fixture.version;
        request.components.replacement = replacementHash;
        request.components.replacementName = QStringLiteral("client.jar");
        request.components.replacementEnabled = true;

        // 只有启用替换、没有补丁：classpath 用替换缓存本身，共享原版客户端不进入。
        auto preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(preparation.ready, qPrintable(preparation.error));
        auto classpath = classpathOf(preparation);
        QCOMPARE(classpath.first(),
                 fixture.instance + "/.launcher/components/blobs/" + replacementHash + ".jar");
        QVERIFY2(!classpath.contains(fixture.version + "/1.20.1.jar"),
                 "替换后原版客户端不应再进入 classpath");
        QCOMPARE(entryOf(classpath.first(), "net/minecraft/client/Main.class"), QByteArray("replacement"));
        QCOMPARE(entryOf(classpath.first(), "core/only.txt"), QByteArray("replacement-only"));
        bool found = false;
        entryOf(classpath.first(), "META-INF/REPL.SF", &found);
        QVERIFY2(found, "只有替换、没有补丁时字节不变，原签名保留");
        QCOMPARE(readFile(fixture.version + "/1.20.1.jar"), baseBytes);

        // 替换作为补丁的覆盖基底：补丁覆盖替换里的同名内容，替换独有内容保留。
        request.components.patches = {components::Patch{hashA, QStringLiteral("a.jar"), true}};
        preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(preparation.ready, qPrintable(preparation.error));
        classpath = classpathOf(preparation);
        const auto merged = classpath.first();
        QVERIFY2(merged.startsWith(fixture.instance + "/.launcher/components/clients/"), qPrintable(merged));
        QCOMPARE(entryOf(merged, "net/minecraft/client/Main.class"), QByteArray("patchA"));
        QCOMPARE(entryOf(merged, "core/only.txt"), QByteArray("replacement-only"));
        QCOMPARE(entryOf(merged, "patch/a.txt"), QByteArray("A"));
        QVERIFY(!classpath.contains(fixture.version + "/1.20.1.jar"));
        QCOMPARE(readFile(fixture.version + "/1.20.1.jar"), baseBytes);

        // 禁用替换：补丁改为叠加在原版客户端上，替换独有内容不出现。
        request.components.replacementEnabled = false;
        preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(preparation.ready, qPrintable(preparation.error));
        classpath = classpathOf(preparation);
        QCOMPARE(entryOf(classpath.first(), "net/minecraft/client/Main.class"), QByteArray("patchA"));
        entryOf(classpath.first(), "core/only.txt", &found);
        QVERIFY2(!found, "禁用的替换不应参与合成");
    }

    // Forge/NeoForge 的 BootstrapLauncher 不使用原版客户端：声明的核心补丁/替换不能静默无效，
    // 报明原因并提示切换加载器或移除补丁；禁用/移除后正常准备。
    void forgeBootstrapRejectsDeclaredCorePatches()
    {
        Fixture fixture;
        fixture.componentClient("base");
        const auto baseBytes = readFile(fixture.version + "/1.20.1.jar");
        const auto forge = fixture.installForgeVersion();
        const auto hashA = fixture.importComponent(componentJar("patchA", {{"patch/a.txt", "A"}}),
                                                   "a.jar");
        const auto replacementHash = fixture.importComponent(componentJar("replacement"), "replacement.jar");

        auto request = fixture.request();
        request.versionDirectory = forge;
        request.components.versionDirectory = forge;
        request.components.loader = QStringLiteral("forge");
        request.components.loaderVersion = QStringLiteral("47.2.18");
        request.components.patches = {components::Patch{hashA, QStringLiteral("a.jar"), true}};

        auto preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(!preparation.ready, "Forge bootstrap 不把原版客户端放进 classpath，补丁不能静默无效");
        QVERIFY2(preparation.error.contains(QStringLiteral("BootstrapLauncher")), qPrintable(preparation.error));
        QVERIFY2(preparation.error.contains(QStringLiteral("Forge")), qPrintable(preparation.error));
        QVERIFY2(preparation.error.contains(QStringLiteral("不会生效")), qPrintable(preparation.error));
        QVERIFY2(preparation.error.contains(QStringLiteral("Fabric"))
                     && preparation.error.contains(QStringLiteral("Quilt")),
                 qPrintable(preparation.error));
        QVERIFY2(!QFileInfo::exists(fixture.instance + "/.launcher/components/clients"),
                 "被拒绝的补丁不应合成客户端");
        QCOMPARE(readFile(fixture.version + "/1.20.1.jar"), baseBytes);

        // 核心替换同样不能静默失效。
        request.components.patches.clear();
        request.components.replacement = replacementHash;
        request.components.replacementName = QStringLiteral("client.jar");
        request.components.replacementEnabled = true;
        preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(!preparation.ready, "Forge bootstrap 下核心替换也不能静默无效");
        QVERIFY2(preparation.error.contains(QStringLiteral("BootstrapLauncher")), qPrintable(preparation.error));

        // 禁用补丁与替换后仍可正常准备：Forge 自己使用 patched 客户端，原版客户端不进入 classpath。
        request.components.replacementEnabled = false;
        request.components.patches = {components::Patch{hashA, QStringLiteral("a.jar"), false}};
        preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(preparation.ready, qPrintable(preparation.error));
        const auto classpath = classpathOf(preparation);
        QVERIFY2(!classpath.contains(fixture.version + "/1.20.1.jar"),
                 "Forge 启动不应把原版客户端放进 classpath");
        QVERIFY(classpath.join('\n').contains(QStringLiteral("forge-1.20.1-47.2.18.jar")));
        QVERIFY(preparation.arguments.contains(QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher")));
    }

    // LWJGL 组件：应用后重新计算运行架构与依赖，classpath 与原生库换成目标版本；
    // 本机没有的目标版本明确失败，不启动半成品；空值保持随版本。
    void lwjglComponentSwapsLibrariesAndRecomputesRuntime()
    {
        Fixture fixture;
        fixture.inertJava();
        fixture.installLwjglVersion(QStringLiteral("1.21"), QStringLiteral("3.3.3"));
        const auto baseline = prepareLaunch(fixture.request(), RuntimeEnvironment::detected());
        QVERIFY2(baseline.ready, qPrintable(baseline.error));
        QVERIFY(classpathOf(baseline).join('\n').contains(QStringLiteral("lwjgl-3.3.1.jar")));

        auto request = fixture.request();
        request.components.versionDirectory = fixture.version;
        request.components.lwjgl = QStringLiteral("3.3.3");
        auto preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(preparation.ready, qPrintable(preparation.error));
        const auto classpath = classpathOf(preparation);
        QVERIFY2(classpath.join('\n').contains(QStringLiteral("lwjgl-3.3.3.jar")),
                 qPrintable(classpath.join('\n')));
        QVERIFY2(!classpath.join('\n').contains(QStringLiteral("lwjgl-3.3.1.jar")),
                 "换成目标 LWJGL 后旧库不应残留");
        QString natives;
        for (const auto &argument : preparation.arguments) {
            if (argument.startsWith(QStringLiteral("-Djava.library.path=")))
                natives = argument.mid(QStringLiteral("-Djava.library.path=").size());
        }
        QVERIFY(!natives.isEmpty());
        QVERIFY2(QFileInfo::exists(natives + "/liblwjgl-3.3.3.so"), qPrintable(natives));
        QVERIFY2(!QFileInfo::exists(natives + "/liblwjgl.so"), "旧版原生库不应混入");
        QVERIFY(!preparation.gameArchitecture.isEmpty());
        QCOMPARE(preparation.gameArchitecture, baseline.gameArchitecture);

        // 指定本机不可用的 LWJGL 版本：明确失败并保留现状，不启动半成品。
        request.components.lwjgl = QStringLiteral("3.9.9");
        preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(!preparation.ready, "本机没有的目标 LWJGL 版本不能用于启动");
        QVERIFY2(preparation.error.contains(QStringLiteral("LWJGL")), qPrintable(preparation.error));
        QVERIFY2(preparation.error.contains(QStringLiteral("3.9.9")), qPrintable(preparation.error));
        QVERIFY2(preparation.error.contains(QStringLiteral("随版本")), qPrintable(preparation.error));

        // 目标版本等于当前生效版本：等价于不替换，正常准备。
        request.components.lwjgl = QStringLiteral("3.3.1");
        preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(preparation.ready, qPrintable(preparation.error));
        QVERIFY(classpathOf(preparation).join('\n').contains(QStringLiteral("lwjgl-3.3.1.jar")));

        // 空 = 随版本：保持原有 LWJGL。
        request.components.lwjgl.clear();
        preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(preparation.ready, qPrintable(preparation.error));
        QVERIFY(classpathOf(preparation).join('\n').contains(QStringLiteral("lwjgl-3.3.1.jar")));
    }

    // 受管组合 OptiFine 模组：启用时从实例组件缓存补齐，禁用时移出 mods，缓存保留；
    // 同名冲突不覆盖玩家文件；缓存缺失不静默当作 OptiFine 已生效。
    void managedOptiFineModFollowsPlanAndNeverOverwritesPlayerFiles()
    {
        Fixture fixture;
        fixture.inertJava();
        QDir().mkpath(fixture.instance + "/mods");
        fixture.write(fixture.instance + "/mods/keep.jar", "player-mod");
        const QByteArray modBytes("managed-optifine-mod");
        const auto hash = sha256Of(modBytes);
        fixture.write(fixture.instance + "/.launcher/components/blobs/" + hash + ".jar", modBytes);

        auto request = fixture.request();
        request.components.versionDirectory = fixture.version;
        request.components.optiFine = QStringLiteral("HD_U_I6");
        request.components.optiFineMod = QStringLiteral("OptiFine-1.20.1_HD_U_I6.jar");
        request.components.optiFineHash = hash;

        // 启用：从实例组件缓存补齐 mods 下的受管组合模组，玩家自己的模组保持原样。
        auto preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(preparation.ready, qPrintable(preparation.error));
        QCOMPARE(readFile(fixture.instance + "/mods/OptiFine-1.20.1_HD_U_I6.jar"), modBytes);
        QCOMPARE(readFile(fixture.instance + "/mods/keep.jar"), QByteArray("player-mod"));

        // 禁用：移出受管模组（缓存保留供重新启用），玩家模组保留。
        request.components.disabledOptiFine = QStringLiteral("HD_U_I6");
        preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(preparation.ready, qPrintable(preparation.error));
        QVERIFY2(!QFileInfo::exists(fixture.instance + "/mods/OptiFine-1.20.1_HD_U_I6.jar"),
                 "禁用的 OptiFine 受管组合模组不能继续留在 mods 里被加载器加载");
        QVERIFY(QFileInfo::exists(fixture.instance + "/.launcher/components/blobs/" + hash + ".jar"));
        QCOMPARE(readFile(fixture.instance + "/mods/keep.jar"), QByteArray("player-mod"));

        // 重新启用：从缓存恢复。
        request.components.disabledOptiFine.clear();
        preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(preparation.ready, qPrintable(preparation.error));
        QCOMPARE(readFile(fixture.instance + "/mods/OptiFine-1.20.1_HD_U_I6.jar"), modBytes);

        // 同名的玩家文件内容不同：冲突时拒绝启动并说明，不覆盖玩家文件。
        fixture.write(fixture.instance + "/mods/OptiFine-1.20.1_HD_U_I6.jar", "player-version");
        preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(!preparation.ready, "受管模组同名冲突不能静默覆盖");
        QVERIFY2(preparation.error.contains(QStringLiteral("不一致")), qPrintable(preparation.error));
        QCOMPARE(readFile(fixture.instance + "/mods/OptiFine-1.20.1_HD_U_I6.jar"),
                 QByteArray("player-version"));

        // 缓存缺失且 mods 里也没有受管模组：明确失败，不静默当作 OptiFine 已生效。
        QVERIFY(QFile::remove(fixture.instance + "/mods/OptiFine-1.20.1_HD_U_I6.jar"));
        QVERIFY(QFile::remove(fixture.instance + "/.launcher/components/blobs/" + hash + ".jar"));
        preparation = prepareLaunch(request, RuntimeEnvironment::detected());
        QVERIFY2(!preparation.ready, "缺少 OptiFine 组合模组时不能静默启动");
        QVERIFY2(preparation.error.contains(QStringLiteral("OptiFine")), qPrintable(preparation.error));
        QVERIFY2(preparation.error.contains(QStringLiteral("HD_U_I6")), qPrintable(preparation.error));
    }

    // 受管组合 OptiFine 模组的路径边界：实例目录、mods、组件缓存目录、缓存文件和 mods
    // 目标任何一层被链接到实例外时，不写、不删外部文件，也不拿外部文件冒充受管模组；
    // 真实路径下启用/禁用/同名玩家文件与其他实例、存档保持隔离。
    void managedOptiFineModProtectsPathBoundariesAndKeepsPlayerContent()
    {
#ifndef Q_OS_UNIX
        QSKIP("符号链接样本需要 POSIX 符号链接支持。");
#endif
        const QByteArray modBytes("managed-optifine-mod");
        const auto hash = sha256Of(modBytes);
        const QString modName = QStringLiteral("OptiFine-1.20.1_HD_U_I6.jar");
        const auto requestFor = [&](Fixture &fixture) {
            auto request = fixture.request();
            request.components.versionDirectory = fixture.version;
            request.components.optiFine = QStringLiteral("HD_U_I6");
            request.components.optiFineMod = modName;
            request.components.optiFineHash = hash;
            return request;
        };

        // 1. mods 是指向实例外的目录链接：启用不写外部，禁用不删外部同 hash 文件。
        {
            Fixture fixture;
            fixture.inertJava();
            const auto external = fixture.temp.filePath(QStringLiteral("外部mods"));
            fixture.write(external + "/" + modName, modBytes);
            fixture.write(external + "/keep.jar", "outside-mod");
            fixture.write(fixture.instance + "/saves/world/level.dat", "player-save");
            QVERIFY(QFile::link(external, fixture.instance + "/mods"));

            auto request = requestFor(fixture);
            auto preparation = prepareLaunch(request, RuntimeEnvironment::detected());
            QVERIFY2(!preparation.ready, "mods 是外部目录链接时不能写入或沿用外部文件");
            QVERIFY2(preparation.error.contains(QStringLiteral("mods")), qPrintable(preparation.error));
            QCOMPARE(readFile(external + "/" + modName), modBytes);
            QCOMPARE(readFile(external + "/keep.jar"), QByteArray("outside-mod"));

            request.components.disabledOptiFine = QStringLiteral("HD_U_I6");
            preparation = prepareLaunch(request, RuntimeEnvironment::detected());
            QVERIFY2(!preparation.ready, "禁用时不能沿 mods 链接删除外部同 hash 文件");
            QVERIFY2(preparation.error.contains(QStringLiteral("mods")), qPrintable(preparation.error));
            QCOMPARE(readFile(external + "/" + modName), modBytes);
            QCOMPARE(readFile(external + "/keep.jar"), QByteArray("outside-mod"));
            QCOMPARE(readFile(fixture.instance + "/saves/world/level.dat"), QByteArray("player-save"));
        }

        // 2. 实例目录本身是外部目录链接：启停都不越界，外部挂载的 mods 文件不动。
        {
            Fixture fixture;
            fixture.inertJava();
            const auto externalInstance = fixture.temp.filePath(QStringLiteral("外部实例"));
            fixture.write(externalInstance + "/mods/" + modName, modBytes);
            fixture.write(externalInstance + "/mods/keep.jar", "outside-mod");
            QVERIFY(QDir(fixture.instance).removeRecursively());
            QVERIFY(QFile::link(externalInstance, fixture.instance));

            auto request = requestFor(fixture);
            auto preparation = prepareLaunch(request, RuntimeEnvironment::detected());
            QVERIFY2(!preparation.ready, "实例目录是符号链接时不能写入或沿用外部文件");
            QVERIFY2(preparation.error.contains(QStringLiteral("实例目录")), qPrintable(preparation.error));
            QCOMPARE(readFile(externalInstance + "/mods/" + modName), modBytes);

            request.components.disabledOptiFine = QStringLiteral("HD_U_I6");
            preparation = prepareLaunch(request, RuntimeEnvironment::detected());
            QVERIFY2(!preparation.ready, "禁用时不能沿实例目录链接删除外部同 hash 文件");
            QVERIFY2(preparation.error.contains(QStringLiteral("实例目录")), qPrintable(preparation.error));
            QCOMPARE(readFile(externalInstance + "/mods/" + modName), modBytes);
            QCOMPARE(readFile(externalInstance + "/mods/keep.jar"), QByteArray("outside-mod"));
        }

        // 3. 组件缓存目录任一层是外部目录链接：启用时不读取/复制外部缓存，不生成 mods 目标。
        for (const auto &linkedDir : {QStringLiteral(".launcher"),
                                      QStringLiteral(".launcher/components"),
                                      QStringLiteral(".launcher/components/blobs")}) {
            Fixture fixture;
            fixture.inertJava();
            const auto external = fixture.temp.filePath(QStringLiteral("外部缓存-")
                                                       + linkedDir.section(QLatin1Char('/'), -1));
            fixture.write(external + "/" + hash + ".jar", modBytes);
            const auto link = fixture.instance + "/" + linkedDir;
            QVERIFY(QDir().mkpath(QFileInfo(link).absolutePath()));
            QVERIFY(QFile::link(external, link));

            auto request = requestFor(fixture);
            auto preparation = prepareLaunch(request, RuntimeEnvironment::detected());
            QVERIFY2(!preparation.ready, qPrintable(QStringLiteral("缓存目录 %1 指向实例外时不能启动")
                                                       .arg(linkedDir)));
            QVERIFY2(preparation.error.contains(QStringLiteral("缓存")), qPrintable(preparation.error));
            QVERIFY2(!QFileInfo::exists(fixture.instance + "/mods/" + modName),
                     "不能把外部缓存复制成 mods 中的受管模组");
            QCOMPARE(readFile(external + "/" + hash + ".jar"), modBytes);
        }

        // 4. 缓存里的受管 jar 本身是外部文件链接：不把它当权威缓存复制，外部文件与 mods 均不变。
        {
            Fixture fixture;
            fixture.inertJava();
            const auto external = fixture.temp.filePath(QStringLiteral("外部缓存文件"));
            fixture.write(external + "/" + hash + ".jar", modBytes);
            const auto blobDir = fixture.instance + "/.launcher/components/blobs";
            QVERIFY(QDir().mkpath(blobDir));
            QVERIFY(QFile::link(external + "/" + hash + ".jar", blobDir + "/" + hash + ".jar"));

            auto request = requestFor(fixture);
            auto preparation = prepareLaunch(request, RuntimeEnvironment::detected());
            QVERIFY2(!preparation.ready, "受管缓存文件是符号链接时不能启动");
            QVERIFY2(preparation.error.contains(QStringLiteral("缓存")), qPrintable(preparation.error));
            QVERIFY2(!QFileInfo::exists(fixture.instance + "/mods/" + modName),
                     "不能把外部缓存文件复制成 mods 中的受管模组");
            QCOMPARE(readFile(external + "/" + hash + ".jar"), modBytes);
        }

        // 5. mods 目标本身是外部文件链接：启停都不沿链接替换或删除，外部文件与玩家模组不变。
        {
            Fixture fixture;
            fixture.inertJava();
            const auto external = fixture.temp.filePath(QStringLiteral("外部目标"));
            fixture.write(external + "/outside.jar", modBytes);
            fixture.write(fixture.instance + "/mods/keep.jar", "player-mod");
            fixture.write(fixture.instance + "/.launcher/components/blobs/" + hash + ".jar", modBytes);
            QVERIFY(QFile::link(external + "/outside.jar", fixture.instance + "/mods/" + modName));

            auto request = requestFor(fixture);
            auto preparation = prepareLaunch(request, RuntimeEnvironment::detected());
            QVERIFY2(!preparation.ready, "mods 中的受管目标是指向外部的符号链接时不能启动");
            QVERIFY2(preparation.error.contains(QStringLiteral("符号链接")), qPrintable(preparation.error));
            QVERIFY(QFileInfo(fixture.instance + "/mods/" + modName).isSymLink());
            QCOMPARE(readFile(external + "/outside.jar"), modBytes);
            QCOMPARE(readFile(fixture.instance + "/mods/keep.jar"), QByteArray("player-mod"));

            request.components.disabledOptiFine = QStringLiteral("HD_U_I6");
            preparation = prepareLaunch(request, RuntimeEnvironment::detected());
            QVERIFY2(!preparation.ready, "禁用时不能删除指向外部文件的符号链接目标");
            QVERIFY2(preparation.error.contains(QStringLiteral("符号链接")), qPrintable(preparation.error));
            QVERIFY(QFileInfo(fixture.instance + "/mods/" + modName).isSymLink());
            QCOMPARE(readFile(external + "/outside.jar"), modBytes);
            QCOMPARE(readFile(fixture.instance + "/mods/keep.jar"), QByteArray("player-mod"));
        }

        // 6. 真实路径照常工作：启用从本实例缓存复制且内容一致；禁用只删本实例里哈希匹配的
        //    受管文件；玩家同名不同内容的文件保留；存档与其他实例不受影响。
        {
            Fixture fixture;
            fixture.inertJava();
            const auto other = fixture.temp.filePath(QStringLiteral("另一实例"));
            fixture.write(fixture.instance + "/saves/world/level.dat", "player-save");
            fixture.write(fixture.instance + "/mods/keep.jar", "player-mod");
            fixture.write(fixture.instance + "/.launcher/components/blobs/" + hash + ".jar", modBytes);
            fixture.write(other + "/mods/" + modName, modBytes);
            fixture.write(other + "/saves/world/level.dat", "other-save");

            auto request = requestFor(fixture);
            auto preparation = prepareLaunch(request, RuntimeEnvironment::detected());
            QVERIFY2(preparation.ready, qPrintable(preparation.error));
            QCOMPARE(readFile(fixture.instance + "/mods/" + modName), modBytes);
            QCOMPARE(readFile(fixture.instance + "/mods/keep.jar"), QByteArray("player-mod"));
            QCOMPARE(readFile(fixture.instance + "/saves/world/level.dat"), QByteArray("player-save"));
            QCOMPARE(readFile(other + "/mods/" + modName), modBytes);
            QCOMPARE(readFile(other + "/saves/world/level.dat"), QByteArray("other-save"));

            request.components.disabledOptiFine = QStringLiteral("HD_U_I6");
            preparation = prepareLaunch(request, RuntimeEnvironment::detected());
            QVERIFY2(preparation.ready, qPrintable(preparation.error));
            QVERIFY(!QFileInfo::exists(fixture.instance + "/mods/" + modName));
            QCOMPARE(readFile(fixture.instance + "/mods/keep.jar"), QByteArray("player-mod"));
            QCOMPARE(readFile(fixture.instance + "/saves/world/level.dat"), QByteArray("player-save"));
            QCOMPARE(readFile(other + "/mods/" + modName), modBytes);
            QCOMPARE(readFile(other + "/saves/world/level.dat"), QByteArray("other-save"));
            QVERIFY(QFileInfo(fixture.instance + "/.launcher/components/blobs/" + hash + ".jar").isFile());

            // 同名玩家文件内容不同：禁用时按非受管哈希保留，不删除玩家内容。
            fixture.write(fixture.instance + "/mods/" + modName, "player-version");
            preparation = prepareLaunch(request, RuntimeEnvironment::detected());
            QVERIFY2(preparation.ready, qPrintable(preparation.error));
            QCOMPARE(readFile(fixture.instance + "/mods/" + modName), QByteArray("player-version"));

            // 重新启用但同名玩家文件内容冲突：拒绝启动、不覆盖玩家内容。
            request.components.disabledOptiFine.clear();
            preparation = prepareLaunch(request, RuntimeEnvironment::detected());
            QVERIFY2(!preparation.ready, "同名玩家文件与受管模组冲突时不能覆盖");
            QCOMPARE(readFile(fixture.instance + "/mods/" + modName), QByteArray("player-version"));
        }
    }

    // 真实启动路径：组件方案随 LaunchRequest 传入，实际 Java 参数里的 classpath 使用合并后的客户端。
    void realLaunchUsesMergedClientFromComponents()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Fixture fixture;
        fixture.componentClient("base");
        const auto baseBytes = readFile(fixture.version + "/1.20.1.jar");
        fixture.fakeJava("printf 'Setting user: Steve\\n'\n"
                         "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                         "sleep 30\n");
        const auto hashA = fixture.importComponent(componentJar("patchA", {{"patch/a.txt", "A"}}),
                                                   "a.jar");
        auto request = fixture.request();
        request.components.versionDirectory = fixture.version;
        request.components.patches = {components::Patch{hashA, QStringLiteral("a.jar"), true}};
        qputenv("CAPTURE", fixture.capture.toUtf8());
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start(request);
        QCOMPARE(waitForPhase(spy, LaunchPhase::Running), LaunchPhase::Running);
        launcher.stop();
        waitForPhase(spy, LaunchPhase::Exited);

        const auto args = QString::fromUtf8(fixture.read("args.txt")).split('\n', Qt::SkipEmptyParts);
        QVERIFY2(args.contains("net.minecraft.client.main.Main"), qPrintable(args.join(' ')));
        const int cpIndex = args.indexOf("-cp");
        QVERIFY(cpIndex >= 0);
        const auto classpath = args.value(cpIndex + 1).split(QDir::listSeparator(), Qt::SkipEmptyParts);
        QVERIFY(!classpath.isEmpty());
        const auto merged = classpath.first();
        QVERIFY2(merged.startsWith(fixture.instance + "/.launcher/components/clients/"), qPrintable(merged));
        QVERIFY2(!classpath.contains(fixture.version + "/1.20.1.jar"),
                 "真实启动的 classpath 必须使用合并后的客户端");
        QCOMPARE(entryOf(merged, "net/minecraft/client/Main.class"), QByteArray("patchA"));
        QCOMPARE(entryOf(merged, "patch/a.txt"), QByteArray("A"));
        QCOMPARE(readFile(fixture.version + "/1.20.1.jar"), baseBytes);
    }
};

QTEST_GUILESS_MAIN(LaunchTests)
#include "tst_launch.moc"
