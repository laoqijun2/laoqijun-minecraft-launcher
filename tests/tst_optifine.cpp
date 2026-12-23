#include "optifinemeta.h"
#include "optifineinstall.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>
#include <zlib.h>

namespace {

QByteArray fixture(const QString &name)
{
    QFile file(QStringLiteral(FIXTURES "/optifine/") + name);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

void writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("测试文件写入失败");
}

QByteArray digest(const QByteArray &data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex();
}

void put16(QByteArray &out, quint16 value)
{
    for (int index = 0; index < 2; ++index) out.append(char((value >> (8 * index)) & 0xff));
}

void put32(QByteArray &out, quint32 value)
{
    for (int index = 0; index < 4; ++index) out.append(char((value >> (8 * index)) & 0xff));
}

QByteArray deflateRaw(const QByteArray &input)
{
    z_stream stream{};
    if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8,
                     Z_DEFAULT_STRATEGY) != Z_OK)
        return {};
    QByteArray output;
    output.resize(int(deflateBound(&stream, uLong(input.size()))));
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(input.constData()));
    stream.avail_in = uInt(input.size());
    stream.next_out = reinterpret_cast<Bytef *>(output.data());
    stream.avail_out = uInt(output.size());
    const int result = deflate(&stream, Z_FINISH);
    const auto written = qint64(stream.total_out);
    deflateEnd(&stream);
    if (result != Z_STREAM_END) return {};
    output.resize(int(written));
    return output;
}

struct ZipFixtureEntry {
    QByteArray name;
    QByteArray content;
    bool deflate = false;
};

// 生成测试用 JAR：与真实压缩包一样包含本地头、中央目录与目录结束记录。
QByteArray buildZip(const QList<ZipFixtureEntry> &entries)
{
    QByteArray bodies;
    QByteArray directory;
    for (const auto &entry : entries) {
        const auto payload = entry.deflate ? deflateRaw(entry.content) : entry.content;
        const quint32 localOffset = quint32(bodies.size());
        put32(bodies, 0x04034b50);
        put16(bodies, 20);
        put16(bodies, 0);
        put16(bodies, entry.deflate ? 8 : 0);
        put16(bodies, 0);
        put16(bodies, 0);
        put32(bodies, 0);
        put32(bodies, quint32(payload.size()));
        put32(bodies, quint32(entry.content.size()));
        put16(bodies, quint16(entry.name.size()));
        put16(bodies, 0);
        bodies += entry.name;
        bodies += payload;

        put32(directory, 0x02014b50);
        put16(directory, 20);
        put16(directory, 20);
        put16(directory, 0);
        put16(directory, entry.deflate ? 8 : 0);
        put16(directory, 0);
        put16(directory, 0);
        put32(directory, 0);
        put32(directory, quint32(payload.size()));
        put32(directory, quint32(entry.content.size()));
        put16(directory, quint16(entry.name.size()));
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0);
        put32(directory, 0);
        put32(directory, localOffset);
        directory += entry.name;
    }
    QByteArray out = bodies + directory;
    const quint32 directorySize = quint32(directory.size());
    const quint32 directoryOffset = quint32(bodies.size());
    put32(out, 0x06054b50);
    put16(out, 0);
    put16(out, 0);
    put16(out, quint16(entries.size()));
    put16(out, quint16(entries.size()));
    put32(out, directorySize);
    put32(out, directoryOffset);
    put16(out, 0);
    return out;
}

QByteArray configClassBytes(const QString &version)
{
    // 模仿真实 Config.class：版本字符串前有二进制字节，后面紧跟 0 字节。
    return QByteArray::fromHex("cafebabe00000034") + QByteArrayLiteral("xx") + version.toLatin1()
        + QByteArray("\x00\x01tail", 7);
}

QByteArray launchwrapperJarBytes()
{
    return buildZip({{QByteArrayLiteral("META-INF/MANIFEST.MF"),
                      QByteArrayLiteral("Manifest-Version: 1.0\r\n\r\n"), false},
                     {QByteArrayLiteral("net/minecraft/launchwrapper/Launch.class"),
                      QByteArrayLiteral("launch-class"), true}});
}

QByteArray patchedJarBytes(const QString &game, const QString &build, bool withTweaker = true,
                           bool withPatchedGameClass = true, const QString &versionOverride = {})
{
    const auto version = versionOverride.isEmpty()
        ? QStringLiteral("OptiFine_") + game + '_' + build
        : versionOverride;
    QList<ZipFixtureEntry> entries;
    entries << ZipFixtureEntry{QByteArrayLiteral("META-INF/MANIFEST.MF"),
                               QByteArrayLiteral("Manifest-Version: 1.0\r\n"
                                                 "Main-Class: optifine.InstallerFrame\r\n"
                                                 "TweakClass: optifine.OptiFineForgeTweaker\r\n\r\n"),
                               false};
    if (withTweaker)
        entries << ZipFixtureEntry{QByteArrayLiteral("optifine/OptiFineTweaker.class"),
                                   QByteArrayLiteral("tweaker"), true};
    entries << ZipFixtureEntry{QByteArrayLiteral("notch/net/optifine/Config.class"),
                               configClassBytes(version), true};
    entries << ZipFixtureEntry{QByteArrayLiteral("srg/net/optifine/Config.class"),
                               configClassBytes(version), true};
    if (withPatchedGameClass)
        entries << ZipFixtureEntry{
            QByteArrayLiteral("srg/com/mojang/blaze3d/pipeline/RenderTarget.class"),
            QByteArrayLiteral("patched-class"), true};
    return buildZip(entries);
}

// 按真实官方安装包的目录结构生成测试安装包；内容全是测试数据，不含任何上游文件。
QByteArray packageBytes(const QString &game = QStringLiteral("1.20.1"),
                        const QString &build = QStringLiteral("HD_U_I6"),
                        const QStringList &omit = {}, const QString &mainClass = QStringLiteral("optifine.InstallerFrame"),
                        const QString &versionOverride = {},
                        const QString &launchwrapper = QStringLiteral("2.3"))
{
    const auto version = versionOverride.isEmpty()
        ? QStringLiteral("OptiFine_") + game + '_' + build
        : versionOverride;
    const QSet<QString> skipped(omit.begin(), omit.end());
    QList<ZipFixtureEntry> entries;
    auto add = [&](const QByteArray &name, const QByteArray &content, bool deflate = false) {
        if (!skipped.contains(QString::fromLatin1(name)))
            entries << ZipFixtureEntry{name, content, deflate};
    };
    add("META-INF/MANIFEST.MF",
        QByteArrayLiteral("Manifest-Version: 1.0\r\nMain-Class: ") + mainClass.toLatin1()
            + QByteArrayLiteral("\r\nTweakClass: optifine.OptiFineForgeTweaker\r\n\r\n"),
        true);
    add("optifine/Installer.class", QByteArrayLiteral("installer"), true);
    add("optifine/InstallerFrame.class", QByteArrayLiteral("installer-frame"), true);
    add("optifine/Patcher.class", QByteArrayLiteral("patcher"), true);
    add("optifine/OptiFineTweaker.class", QByteArrayLiteral("tweaker"), true);
    add("optifine/OptiFineClassTransformer.class", QByteArrayLiteral("transformer"), true);
    add("notch/net/optifine/Config.class", configClassBytes(version), true);
    add("srg/net/optifine/Config.class", configClassBytes(version), true);
    add("launchwrapper-of.txt", launchwrapper.toLatin1());
    add(("launchwrapper-of-" + launchwrapper + ".jar").toLatin1(), launchwrapperJarBytes(), false);
    add("patch.cfg", QByteArrayLiteral("notch/(.*)=srg/$1\n"));
    add("patch/srg/com/mojang/Foo.class.xdelta", QByteArrayLiteral("delta"), true);
    add("patch/srg/com/mojang/Foo.class.md5", QByteArrayLiteral("0123456789abcdef0123456789abcdef"), false);
    return buildZip(entries);
}

QJsonObject profileJson(const QString &fullId, const QString &game, const QString &build,
                        const QString &launchwrapper = QStringLiteral("2.3"))
{
    return QJsonObject{
        {QStringLiteral("id"), fullId},
        {QStringLiteral("inheritsFrom"), game},
        {QStringLiteral("time"), QStringLiteral("2023-12-21T12:04:01+08:00")},
        {QStringLiteral("releaseTime"), QStringLiteral("2023-12-21T12:04:01+08:00")},
        {QStringLiteral("type"), QStringLiteral("release")},
        {QStringLiteral("libraries"),
         QJsonArray{QJsonObject{{QStringLiteral("name"),
                                 QStringLiteral("optifine:OptiFine:") + game + '_' + build}},
                    QJsonObject{{QStringLiteral("name"),
                                 QStringLiteral("optifine:launchwrapper-of:") + launchwrapper}}}},
        {QStringLiteral("mainClass"), QStringLiteral("net.minecraft.launchwrapper.Launch")},
        {QStringLiteral("arguments"),
         QJsonObject{{QStringLiteral("game"),
                      QJsonArray{QStringLiteral("--tweakClass"),
                                 QStringLiteral("optifine.OptiFineTweaker")}}}},
    };
}

// 一个已准备好的原版游戏目录：版本描述、客户端、已有实例存档与其他版本目录。
struct GameRoot {
    QTemporaryDir temp;
    QString root;
    QByteArray baseJarBytes = QByteArrayLiteral("vanilla client jar bytes for tests");
    QByteArray baseJsonBytes;

    GameRoot(const QString &game = QStringLiteral("1.20.1"), int javaMajor = 17,
             bool includeJava = true, bool legacyArguments = false)
    {
        root = temp.filePath(QStringLiteral("game"));
        QJsonObject client{{QStringLiteral("sha1"), QString::fromLatin1(digest(baseJarBytes))},
                           {QStringLiteral("size"), baseJarBytes.size()}};
        QJsonObject json{
            {QStringLiteral("id"), game},
            {QStringLiteral("type"), QStringLiteral("release")},
            {QStringLiteral("mainClass"), QStringLiteral("net.minecraft.client.main.Main")},
            {QStringLiteral("downloads"), QJsonObject{{QStringLiteral("client"), client}}},
            {QStringLiteral("libraries"), QJsonArray{}},
        };
        if (legacyArguments) {
            json.insert(QStringLiteral("minecraftArguments"),
                        QStringLiteral("--username ${auth_player_name}"));
        } else {
            json.insert(QStringLiteral("arguments"),
                        QJsonObject{
                            {QStringLiteral("game"),
                             QJsonArray{QStringLiteral("--username"),
                                        QStringLiteral("${auth_player_name}")}},
                            {QStringLiteral("jvm"),
                             QJsonArray{QStringLiteral("-Djava.library.path=${natives_directory}")}},
                        });
        }
        if (includeJava) {
            json.insert(QStringLiteral("javaVersion"),
                        QJsonObject{{QStringLiteral("component"), QStringLiteral("java-runtime-gamma")},
                                    {QStringLiteral("majorVersion"), javaMajor}});
        }
        baseJsonBytes = QJsonDocument(json).toJson(QJsonDocument::Indented);
        writeFile(path(QStringLiteral("versions/") + game + '/' + game + QStringLiteral(".json")),
                  baseJsonBytes);
        writeFile(path(QStringLiteral("versions/") + game + '/' + game + QStringLiteral(".jar")),
                  baseJarBytes);
        // 已有实例、存档与其他组件目录：安装失败或成功都不能改动它们。
        writeFile(path(QStringLiteral("instances/keep/saves/world/level.dat")),
                  QByteArrayLiteral("existing save bytes"));
        writeFile(path(QStringLiteral("instances/keep/options.txt")),
                  QByteArrayLiteral("renderDistance:12\n"));
        writeFile(path(QStringLiteral("instances/keep/mods/existing.jar")),
                  QByteArrayLiteral("existing mod"));
        writeFile(path(QStringLiteral("versions/1.20.1-forge-47.4.32/1.20.1-forge-47.4.32.json")),
                  QByteArrayLiteral("{\"id\":\"1.20.1-forge-47.4.32\"}"));
    }

    QString path(const QString &relative) const { return QDir(root).filePath(relative); }
};

// 假 Java 运行时：只提供 release 与 bin/java，供 inspectJava 识别；测试不真的启动进程。
QString makeFakeJava(const QTemporaryDir &temp, int major = 17, bool architecture = true)
{
    const auto home = QDir(temp.path()).filePath(QStringLiteral("java"));
    const auto bin = QDir(home).filePath(QStringLiteral("bin"));
    QDir().mkpath(bin);
#ifdef Q_OS_WIN
    const auto executable = QDir(bin).filePath(QStringLiteral("java.exe"));
#else
    const auto executable = QDir(bin).filePath(QStringLiteral("java"));
#endif
    writeFile(executable, QByteArrayLiteral("#!/bin/sh\nexit 0\n"));
    QFile::setPermissions(executable, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner
                                          | QFile::ReadGroup | QFile::ExeGroup | QFile::ReadOther
                                          | QFile::ExeOther);
    auto release = QByteArrayLiteral("JAVA_VERSION=\"") + QByteArray::number(major)
        + QByteArrayLiteral(".0.21.1\"\n");
    if (architecture) release += QByteArrayLiteral("OS_ARCH=\"x86_64\"\n");
    writeFile(QDir(home).filePath(QStringLiteral("release")), release);
    return executable;
}

struct FakeFetcher {
    QHash<QString, QByteArray> bodies;
    mutable QStringList requested;

    CatalogFetch fetch() const
    {
        return [this](const QUrl &url, QByteArray *body, QString *error) {
            requested << url.toString();
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
    }
};

struct FakeDownloader {
    QHash<QString, QByteArray> bodies;
    mutable QStringList requested;
    mutable int calls = 0;

    DownloadFetch fetch() const
    {
        return [this](const QUrl &url, const DownloadResume &resume,
                      DownloadResponse *response, QString *error) {
            ++calls;
            requested << url.toString();
            if (!bodies.contains(url.toString())) {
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
                response->body = content.mid(int(offset));
                response->partial = true;
            } else {
                response->body = content;
                response->partial = false;
            }
            response->totalSize = content.size();
            return true;
        };
    }
};

// 可控的官方安装器替身：只在给定的隔离 .minecraft 目录写产物，并可模拟失败与缺项。
struct FakeInstaller {
    QString game = QStringLiteral("1.20.1");
    QString build = QStringLiteral("HD_U_I6");
    QString launchwrapper = QStringLiteral("2.3");
    int calls = 0;
    int exitCode = 0;
    bool started = true;
    bool writeOutputs = true;
    bool writeProfileJson = true;
    bool writeProfileJar = true;
    bool writeOptiFineJar = true;
    bool writeLaunchwrapperJar = true;
    bool dropTweakerClass = false;
    bool wrongLibraryVersion = false;
    bool wrongPatchedGameClass = false;
    QString profileIdOverride;
    QString inheritsOverride;
    QByteArray output = QByteArrayLiteral("OptiFine installer output");
    OptiFineInstallerInvocation last;
    std::function<void(const OptiFineInstallerInvocation &)> beforeWrite;

    QString fullId() const
    {
        return profileIdOverride.isEmpty() ? game + QStringLiteral("-OptiFine_") + build
                                           : profileIdOverride;
    }

    OptiFineInstallerRunner runner()
    {
        return [this](const OptiFineInstallerInvocation &invocation,
                      const std::function<void(const QString &)> &) -> OptiFineInstallerRun {
            ++calls;
            last = invocation;
            if (beforeWrite) beforeWrite(invocation);
            if (writeOutputs) write(invocation);
            OptiFineInstallerRun run;
            run.started = started;
            run.exitCode = exitCode;
            run.output = output;
            if (!started) run.error = QStringLiteral("进程未创建");
            return run;
        };
    }

    void write(const OptiFineInstallerInvocation &invocation) const
    {
        const QDir mc(invocation.minecraftDirectory);
        const auto id = fullId();
        QDir().mkpath(mc.filePath(QStringLiteral("versions/") + id));
        if (writeProfileJson) {
            auto profile = profileJson(id, game, build, launchwrapper);
            if (!inheritsOverride.isEmpty())
                profile.insert(QStringLiteral("inheritsFrom"), inheritsOverride);
            writeFile(mc.filePath(QStringLiteral("versions/") + id + '/' + id + QStringLiteral(".json")),
                      QJsonDocument(profile).toJson(QJsonDocument::Indented));
        }
        if (writeProfileJar) {
            const auto baseJar = mc.filePath(QStringLiteral("versions/") + game + '/' + game
                                             + QStringLiteral(".jar"));
            if (QFileInfo(baseJar).isFile())
                QFile::copy(baseJar, mc.filePath(QStringLiteral("versions/") + id + '/' + id
                                                 + QStringLiteral(".jar")));
        }
        if (writeOptiFineJar) {
            const auto version = wrongLibraryVersion
                ? QStringLiteral("OptiFine_") + game + QStringLiteral("_HD_U_I5")
                : QString();
            writeFile(mc.filePath(QStringLiteral("libraries/optifine/OptiFine/") + game + '_' + build
                                  + QStringLiteral("/OptiFine-") + game + '_' + build
                                  + QStringLiteral(".jar")),
                      patchedJarBytes(game, build, !dropTweakerClass, !wrongPatchedGameClass,
                                      version));
        }
        if (writeLaunchwrapperJar) {
            writeFile(mc.filePath(QStringLiteral("libraries/optifine/launchwrapper-of/")
                                  + launchwrapper + QStringLiteral("/launchwrapper-of-")
                                  + launchwrapper + QStringLiteral(".jar")),
                      launchwrapperJarBytes());
        }
        writeFile(mc.filePath(QStringLiteral("launcher_profiles.json")),
                  QByteArrayLiteral("{\"profiles\":{\"OptiFine\":{}},\"settings\":{},\"version\":3}\n"));
    }
};

const InstallCategory *category(const OptiFineInstallPlan &plan, const QString &name)
{
    for (const auto &entry : plan.categories) {
        if (entry.name == name) return &entry;
    }
    return nullptr;
}

} // namespace

class TestOptiFine : public QObject {
    Q_OBJECT

private slots:
    // 官方下载页：只保留与所选游戏版本精确匹配的构建，并读出配套信息。
    void downloadsPageListsCompatibleBuilds()
    {
        const auto html = fixture(QStringLiteral("downloads.html"));
        QVERIFY(!html.isEmpty());

        OptiFineCatalog catalog;
        QString error;
        QVERIFY2(parseOptiFineDownloadsHtml(html, QStringLiteral("1.20.1"), &catalog, &error),
                 qPrintable(error));
        QCOMPARE(catalog.gameVersion, QStringLiteral("1.20.1"));
        QVERIFY(catalog.loaded);
        QCOMPARE(catalog.builds.size(), 2);
        const auto &current = catalog.builds.first();
        QCOMPARE(current.gameVersion, QStringLiteral("1.20.1"));
        QCOMPARE(current.build, QStringLiteral("HD_U_I6"));
        QCOMPARE(current.fileName, QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar"));
        QCOMPARE(current.displayName, QStringLiteral("OptiFine HD U I6"));
        QCOMPARE(current.optiFineVersion(), QStringLiteral("OptiFine_1.20.1_HD_U_I6"));
        QCOMPARE(current.fullId(), QStringLiteral("1.20.1-OptiFine_HD_U_I6"));
        QCOMPARE(current.forgeVersion, QStringLiteral("47.2.18"));
        QCOMPARE(current.releaseDate, QStringLiteral("21.12.2023"));
        QVERIFY(!current.preview);
        QVERIFY(current.isValid());
        QCOMPARE(catalog.recommended(), &catalog.builds.first());
        QCOMPARE(catalog.builds.at(1).build, QStringLiteral("HD_U_I5"));
        QCOMPARE(catalog.builds.at(1).forgeVersion, QStringLiteral("47.0.35"));
        QVERIFY(!catalog.build(QStringLiteral("HD_U_I5"))->preview);
        QVERIFY(catalog.build(QStringLiteral("HD_U_I99")) == nullptr);
    }

    // 预览版单独识别；只有预览版时不能谎报有推荐稳定版，Forge 的 N/A 不能当成版本号。
    void previewBuildsAreMarkedAndNotRecommended()
    {
        const auto html = fixture(QStringLiteral("downloads.html"));
        OptiFineCatalog catalog;
        QString error;
        QVERIFY2(parseOptiFineDownloadsHtml(html, QStringLiteral("1.20.2"), &catalog, &error),
                 qPrintable(error));
        QCOMPARE(catalog.builds.size(), 1);
        const auto &build = catalog.builds.first();
        QVERIFY(build.preview);
        QCOMPARE(build.build, QStringLiteral("HD_U_I7_pre1"));
        QCOMPARE(build.fileName, QStringLiteral("preview_OptiFine_1.20.2_HD_U_I7_pre1.jar"));
        QCOMPARE(build.fullId(), QStringLiteral("1.20.2-OptiFine_HD_U_I7_pre1"));
        QVERIFY(build.forgeVersion.isEmpty());
        QVERIFY(catalog.recommended() == nullptr);
        QVERIFY(!catalog.notes.isEmpty());

        OptiFineCatalog newer;
        QVERIFY2(parseOptiFineDownloadsHtml(html, QStringLiteral("1.21.11"), &newer, &error),
                 qPrintable(error));
        QCOMPARE(newer.builds.size(), 2);
        QCOMPARE(newer.recommended()->build, QStringLiteral("HD_U_J9"));
        QCOMPARE(newer.builds.first().forgeVersion, QStringLiteral("61.0.8"));
    }

    // 页面里没有该游戏版本时明确说明，不返回空列表冒充成功。
    void missingGameVersionIsReported()
    {
        OptiFineCatalog catalog;
        QString error;
        QVERIFY(!parseOptiFineDownloadsHtml(fixture(QStringLiteral("downloads.html")),
                                            QStringLiteral("1.12.2"), &catalog, &error));
        QVERIFY(error.contains(QStringLiteral("1.12.2")));
        QVERIFY(!catalog.loaded);
        QVERIFY(catalog.builds.isEmpty());
        QVERIFY(!parseOptiFineDownloadsHtml(QByteArray("<html>not a downloads page</html>"),
                                            QStringLiteral("1.20.1"), &catalog, &error));
        QVERIFY(!error.isEmpty());
    }

    // 目录来自官方下载页；断网时回落到上次的页面缓存，两者都没有时说明缺什么。
    void catalogLoadsFromOfficialAndFallsBackToCache()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        FakeFetcher fetcher;
        fetcher.bodies.insert(optiFineDownloadsUrl().toString(),
                              fixture(QStringLiteral("downloads.html")));
        OptiFineCatalog catalog;
        QString error;
        QVERIFY2(loadOptiFineCatalog(QStringLiteral("1.20.1"), fetcher.fetch(), temp.path(),
                                     &catalog, &error),
                 qPrintable(error));
        QVERIFY(!catalog.fromCache);
        QCOMPARE(catalog.builds.size(), 2);
        QCOMPARE(fetcher.requested, QStringList{optiFineDownloadsUrl().toString()});
        QVERIFY(QFileInfo(QDir(temp.path()).filePath(QStringLiteral("optifine-downloads.html")))
                    .isFile());

        FakeFetcher offline;
        OptiFineCatalog cached;
        QVERIFY2(loadOptiFineCatalog(QStringLiteral("1.21.11"), offline.fetch(), temp.path(),
                                     &cached, &error),
                 qPrintable(error));
        QVERIFY(cached.fromCache);
        QCOMPARE(cached.builds.size(), 2);
        QVERIFY(!cached.notes.isEmpty());

        QTemporaryDir empty;
        OptiFineCatalog missing;
        QVERIFY(!loadOptiFineCatalog(QStringLiteral("1.20.1"), offline.fetch(), empty.path(),
                                     &missing, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!missing.loaded);
    }

    // 构建标识不能拼出路径；预览版与正式版文件名不同。
    void buildIdentityIsValidated()
    {
        const auto build = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"));
        QVERIFY(build.isValid());
        QCOMPARE(build.fileName, QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar"));
        QCOMPARE(build.fullId(), QStringLiteral("1.20.1-OptiFine_HD_U_I6"));
        QCOMPARE(build.optiFineVersion(), QStringLiteral("OptiFine_1.20.1_HD_U_I6"));
        const auto preview =
            optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6_pre2"), true);
        QVERIFY(preview.isValid());
        QCOMPARE(preview.fileName, QStringLiteral("preview_OptiFine_1.20.1_HD_U_I6_pre2.jar"));
        QCOMPARE(preview.fullId(), QStringLiteral("1.20.1-OptiFine_HD_U_I6_pre2"));

        QVERIFY(!optiFineBuild(QString(), QStringLiteral("HD_U_I6")).isValid());
        QVERIFY(!optiFineBuild(QStringLiteral("1.20.1"), QString()).isValid());
        QVERIFY(!optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("../evil")).isValid());
        QVERIFY(!optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD U I6")).isValid());
        QVERIFY(!optiFineBuild(QStringLiteral("1.20/1"), QStringLiteral("HD_U_I6")).isValid());
    }

    // Java 提示来自已知游戏版本要求；无法判断的版本交给原版版本描述决定。
    void javaHintsFollowKnownMinecraftRequirements()
    {
        QCOMPARE(optiFineJavaMajorHint(QStringLiteral("1.20.1")), 17);
        QCOMPARE(optiFineJavaMajorHint(QStringLiteral("1.20.5")), 21);
        QCOMPARE(optiFineJavaMajorHint(QStringLiteral("1.18")), 17);
        QCOMPARE(optiFineJavaMajorHint(QStringLiteral("1.17")), 16);
        QCOMPARE(optiFineJavaMajorHint(QStringLiteral("1.16.5")), 8);
        QCOMPARE(optiFineJavaMajorHint(QStringLiteral("1.12.2")), 8);
        QCOMPARE(optiFineJavaMajorHint(QStringLiteral("24w14potato")), 0);
    }

    // 按真实官方安装包的布局生成的测试包能读出内嵌版本与受支持安装器元数据。
    void inspectsGenuineShapePackage()
    {
        QTemporaryDir temp;
        const auto bytes = packageBytes();
        const auto path = QDir(temp.path()).filePath(QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar"));
        writeFile(path, bytes);
        OptiFinePackage package;
        QString error;
        QVERIFY2(inspectOptiFinePackage(path, &package, &error), qPrintable(error));
        QVERIFY(package.supported);
        QCOMPARE(package.path, QFileInfo(path).absoluteFilePath());
        QCOMPARE(package.size, qint64(bytes.size()));
        QCOMPARE(package.sha1, QString::fromLatin1(digest(bytes)));
        QCOMPARE(package.optiFineVersion, QStringLiteral("OptiFine_1.20.1_HD_U_I6"));
        QCOMPARE(package.gameVersion, QStringLiteral("1.20.1"));
        QCOMPARE(package.build, QStringLiteral("HD_U_I6"));
        QCOMPARE(package.fullId, QStringLiteral("1.20.1-OptiFine_HD_U_I6"));
        QCOMPARE(package.manifestMainClass, QStringLiteral("optifine.InstallerFrame"));
        QCOMPARE(package.installerClass, QStringLiteral("optifine.Installer"));
        QCOMPARE(package.launchwrapperVersion, QStringLiteral("2.3"));
        QCOMPARE(package.patchEntries, 1);
        QVERIFY(package.error.isEmpty());

        // 另一游戏版本与预览版的元数据同样只从包内读取，不依赖文件名。
        const auto i5Path = QDir(temp.path()).filePath(QStringLiteral("renamed-i5.jar"));
        writeFile(i5Path, packageBytes(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I5")));
        OptiFinePackage i5;
        QVERIFY2(inspectOptiFinePackage(i5Path, &i5, &error), qPrintable(error));
        QCOMPARE(i5.build, QStringLiteral("HD_U_I5"));
        QCOMPARE(i5.fullId, QStringLiteral("1.20.1-OptiFine_HD_U_I5"));
        const auto previewPath = QDir(temp.path()).filePath(QStringLiteral("preview.jar"));
        writeFile(previewPath,
                  packageBytes(QStringLiteral("1.20.2"), QStringLiteral("HD_U_I7_pre1")));
        OptiFinePackage preview;
        QVERIFY2(inspectOptiFinePackage(previewPath, &preview, &error), qPrintable(error));
        QCOMPARE(preview.fullId, QStringLiteral("1.20.2-OptiFine_HD_U_I7_pre1"));
    }

    // 损坏文件、冒充的 JAR 与缺少安装器结构的包都在执行前被拒绝。
    void rejectsCorruptForeignAndIncompletePackages()
    {
        QTemporaryDir temp;
        auto inspect = [&](const QString &name, const QByteArray &bytes) -> QPair<bool, QString> {
            const auto path = QDir(temp.path()).filePath(name);
            writeFile(path, bytes);
            OptiFinePackage package;
            QString error;
            const bool ok = inspectOptiFinePackage(path, &package, &error);
            if (!ok && (package.supported || error.isEmpty() || package.error != error))
                return qMakePair(false, QStringLiteral("失败结果不一致"));
            return qMakePair(ok, error);
        };

        OptiFinePackage package;
        QString error;
        QVERIFY(!inspectOptiFinePackage(QDir(temp.path()).filePath(QStringLiteral("missing.jar")),
                                        &package, &error));
        QVERIFY(error.contains(QStringLiteral("找不到")));
        QVERIFY(!inspect(QStringLiteral("empty.jar"), QByteArray()).first);
        QVERIFY(!inspect(QStringLiteral("text.jar"), QByteArrayLiteral("not a jar at all")).first);
        auto truncated = packageBytes();
        truncated.truncate(truncated.size() / 2);
        QVERIFY(!inspect(QStringLiteral("truncated.jar"), truncated).first);

        const auto foreign = inspect(QStringLiteral("foreign.jar"),
                                     packageBytes(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"), {},
                                                  QStringLiteral("net.minecraft.client.main.Main")));
        QVERIFY(!foreign.first);
        QVERIFY2(foreign.second.contains(QStringLiteral("Main-Class")), qPrintable(foreign.second));

        const auto noPatcher = inspect(
            QStringLiteral("no-patcher.jar"),
            packageBytes(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"),
                         {QStringLiteral("optifine/Patcher.class")}));
        QVERIFY(!noPatcher.first);
        QVERIFY(noPatcher.second.contains(QStringLiteral("Patcher.class")));

        const auto noPatches = inspect(
            QStringLiteral("no-patches.jar"),
            packageBytes(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"),
                         {QStringLiteral("patch/srg/com/mojang/Foo.class.xdelta")}));
        QVERIFY(!noPatches.first);
        QVERIFY(noPatches.second.contains(QStringLiteral("补丁")));

        const auto noLaunchwrapper = inspect(
            QStringLiteral("no-lw.jar"),
            packageBytes(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"),
                         {QStringLiteral("launchwrapper-of-2.3.jar")}));
        QVERIFY(!noLaunchwrapper.first);
        QVERIFY(noLaunchwrapper.second.contains(QStringLiteral("launchwrapper-of-2.3.jar")));

        const auto badVersion = inspect(
            QStringLiteral("bad-version.jar"),
            packageBytes(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"), {},
                         QStringLiteral("optifine.InstallerFrame"),
                         QStringLiteral("OptiFine_1.20.1")));
        QVERIFY(!badVersion.first);
        QVERIFY(badVersion.second.contains(QStringLiteral("版本标识")));
    }

    // 安装包的游戏版本或构建与已确认选择不一致时，说明实际版本并拒绝。
    void packageMatchingRejectsWrongGameOrBuild()
    {
        QTemporaryDir temp;
        const auto path = QDir(temp.path()).filePath(QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar"));
        writeFile(path, packageBytes());
        OptiFinePackage package;
        QString error;
        QVERIFY2(inspectOptiFinePackage(path, &package, &error), qPrintable(error));
        const auto i6 = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"));
        QVERIFY2(optiFinePackageMatches(package, i6, &error), qPrintable(error));

        const auto i5 = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I5"));
        QVERIFY(!optiFinePackageMatches(package, i5, &error));
        QVERIFY(error.contains(QStringLiteral("HD_U_I5")));
        QVERIFY(error.contains(QStringLiteral("HD_U_I6")));
        QVERIFY(error.contains(QStringLiteral("不匹配")));

        const auto otherGame = optiFineBuild(QStringLiteral("1.19.4"), QStringLiteral("HD_U_I4"));
        QVERIFY(!optiFinePackageMatches(package, otherGame, &error));
        QVERIFY(error.contains(QStringLiteral("1.19.4")));
        QVERIFY(error.contains(QStringLiteral("1.20.1")));
    }

    // 清单展示对应游戏、OptiFine 版本、Java 与待下载量；默认不能自动取得时引导官网。
    void planShowsGameOptiFineJavaAndDownloadBytes()
    {
        GameRoot game;
        const auto build = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"));
        OptiFinePlanRequest request;
        request.gameRoot = game.root;
        request.build = build;
        OptiFineInstallPlan plan;
        QString error;
        QVERIFY2(buildOptiFineInstallPlan(request, &plan, &error), qPrintable(error));
        QVERIFY(plan.loaded);
        QCOMPARE(plan.gameVersion, QStringLiteral("1.20.1"));
        QCOMPARE(plan.optiFineVersion, QStringLiteral("OptiFine_1.20.1_HD_U_I6"));
        QCOMPARE(plan.fullId, QStringLiteral("1.20.1-OptiFine_HD_U_I6"));
        QCOMPARE(plan.requiredJavaMajor, 17);
        QCOMPARE(plan.javaComponent, QStringLiteral("java-runtime-gamma"));
        QCOMPARE(plan.javaText, QStringLiteral("Java 17（java-runtime-gamma）"));
        QVERIFY(plan.manualPackageRequired);
        QVERIFY(!plan.automaticAvailable);
        QCOMPARE(plan.packageBytes, qint64(-1));
        QCOMPARE(plan.downloadBytes, qint64(0));
        QCOMPARE(plan.officialDownloadsUrl, QUrl(QStringLiteral("https://optifine.net/downloads")));
        QCOMPARE(plan.stagingDirectory,
                 game.path(QStringLiteral(".launcher/optifine-staging/1.20.1-OptiFine_HD_U_I6")));
        QVERIFY(plan.guidance.contains(QStringLiteral("https://optifine.net/downloads")));
        QVERIFY(plan.guidance.contains(QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar")));
        QVERIFY(plan.guidance.contains(QStringLiteral("保留")));
        QVERIFY(plan.guidance.contains(QStringLiteral("1.20.1")));

        const qint64 baseBytes = game.baseJsonBytes.size() + game.baseJarBytes.size();
        const auto *base = category(plan, QStringLiteral("原版游戏（复用）"));
        QVERIFY(base);
        QCOMPARE(base->count, 2);
        QCOMPARE(base->reusable, 2);
        QCOMPARE(base->bytes, baseBytes);
        QCOMPARE(base->reusableBytes, baseBytes);
        const auto *package = category(plan, QStringLiteral("OptiFine 安装包"));
        QVERIFY(package);
        QCOMPARE(package->count, 1);
        QCOMPARE(package->bytes, qint64(0));
        const auto *outputs = category(plan, QStringLiteral("OptiFine 安装产物"));
        QVERIFY(outputs);
        QCOMPARE(outputs->count, 4);

        const auto notes = plan.notes.join(QStringLiteral(" "));
        QVERIFY(notes.contains(QStringLiteral("不需要选择 Forge、Fabric 等模组加载器")));
        QVERIFY(notes.contains(QStringLiteral("Java 17")));
        QVERIFY(notes.contains(QStringLiteral("广告")));
        QVERIFY(!QFileInfo(game.path(QStringLiteral("versions/1.20.1-OptiFine_HD_U_I6"))).exists());
        QVERIFY(!QFileInfo(plan.stagingDirectory).exists());
    }

    // 原版未准备好、客户端与描述不符或旧版参数格式时，清单在写入前说明原因。
    void planRequiresPreparedVanilla()
    {
        {
            GameRoot game;
            QFile::remove(game.path(QStringLiteral("versions/1.20.1/1.20.1.json")));
            OptiFinePlanRequest request;
            request.gameRoot = game.root;
            request.build = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"));
            OptiFineInstallPlan plan;
            QString error;
            QVERIFY(!buildOptiFineInstallPlan(request, &plan, &error));
            QVERIFY(error.contains(QStringLiteral("原版 1.20.1")));
            QVERIFY(error.contains(QStringLiteral("版本描述")));
            QVERIFY(!plan.loaded);
        }
        {
            GameRoot game;
            writeFile(game.path(QStringLiteral("versions/1.20.1/1.20.1.jar")),
                      QByteArrayLiteral("tampered client"));
            OptiFinePlanRequest request;
            request.gameRoot = game.root;
            request.build = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"));
            OptiFineInstallPlan plan;
            QString error;
            QVERIFY(!buildOptiFineInstallPlan(request, &plan, &error));
            QVERIFY(error.contains(QStringLiteral("原版客户端文件与版本描述不一致")));
        }
        {
            GameRoot legacy(QStringLiteral("1.16.5"), 8, true, true);
            OptiFinePlanRequest request;
            request.gameRoot = legacy.root;
            request.build = optiFineBuild(QStringLiteral("1.16.5"), QStringLiteral("HD_U_G8"));
            OptiFineInstallPlan plan;
            QString error;
            QVERIFY(!buildOptiFineInstallPlan(request, &plan, &error));
            QVERIFY(error.contains(QStringLiteral("arguments")));
            QVERIFY(error.contains(QStringLiteral("1.13")));
        }
        {
            // 旧版原版描述没有 javaVersion 时按已知游戏要求给出 Java 8，并如实标注。
            GameRoot old(QStringLiteral("1.16.5"), 8, false, false);
            OptiFinePlanRequest request;
            request.gameRoot = old.root;
            request.build = optiFineBuild(QStringLiteral("1.16.5"), QStringLiteral("HD_U_G8"));
            OptiFineInstallPlan plan;
            QString error;
            QVERIFY2(buildOptiFineInstallPlan(request, &plan, &error), qPrintable(error));
            QCOMPARE(plan.requiredJavaMajor, 8);
            QVERIFY(plan.javaComponent.isEmpty());
            QCOMPARE(plan.javaText, QStringLiteral("Java 8"));
            QVERIFY(plan.notes.join(QStringLiteral(" ")).contains(QStringLiteral("未声明 Java")));
        }
        {
            // 缺少 Java 声明且无法从版本推出的快照：不猜，明确失败。
            GameRoot snapshot(QStringLiteral("24w14potato"), 0, false, false);
            OptiFinePlanRequest request;
            request.gameRoot = snapshot.root;
            request.build = optiFineBuild(QStringLiteral("24w14potato"), QStringLiteral("HD_U_I6"));
            OptiFineInstallPlan plan;
            QString error;
            QVERIFY(!buildOptiFineInstallPlan(request, &plan, &error));
            QVERIFY(error.contains(QStringLiteral("Java")));
        }
    }

    // 只有登记了许可来源才自动获取；地址、文件名、校验值与大小不完整时拒绝。
    void planWithConfiguredSourceShowsDownloadBytesAndRejectsUntrustedOrigins()
    {
        GameRoot game;
        const auto build = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"));
        const auto bytes = packageBytes();
        OptiFineAutoSource source;
        source.url = QUrl(QStringLiteral("https://downloads.example.invalid/optifine/")
                          + build.fileName);
        source.sha1 = QString::fromLatin1(digest(bytes));
        source.size = bytes.size();
        source.publisher = QStringLiteral("测试用发布方许可镜像");

        OptiFinePlanRequest request;
        request.gameRoot = game.root;
        request.build = build;
        request.autoSource = source;
        OptiFineInstallPlan plan;
        QString error;
        QVERIFY2(buildOptiFineInstallPlan(request, &plan, &error), qPrintable(error));
        QVERIFY(plan.automaticAvailable);
        QVERIFY(!plan.manualPackageRequired);
        QCOMPARE(plan.packageBytes, qint64(bytes.size()));
        QCOMPARE(plan.downloadBytes, qint64(bytes.size()));
        QVERIFY(!plan.packageCached);
        QCOMPARE(plan.autoSource.url, source.url);
        QVERIFY(plan.guidance.contains(QStringLiteral("测试用发布方许可镜像")));
        QVERIFY(plan.guidance.contains(build.fileName));
        const auto *package = category(plan, QStringLiteral("OptiFine 安装包"));
        QVERIFY(package);
        QCOMPARE(package->bytes, qint64(bytes.size()));
        QCOMPARE(package->reusable, 0);
        const qint64 baseBytes = game.baseJsonBytes.size() + game.baseJarBytes.size();
        QCOMPARE(plan.reusableBytes, baseBytes);
        QCOMPARE(plan.totalBytes, baseBytes + bytes.size());

        // 允许带查询参数的固定下载地址，只要路径直指官方文件名。
        auto querySource = source;
        querySource.url.setQuery(QStringLiteral("token=abc"));
        request.autoSource = querySource;
        QVERIFY2(buildOptiFineInstallPlan(request, &plan, &error), qPrintable(error));

        auto bad = [&](const OptiFineAutoSource &candidate, const QString &expected) {
            OptiFinePlanRequest broken = request;
            broken.autoSource = candidate;
            OptiFineInstallPlan rejected;
            QString reason;
            QVERIFY2(!buildOptiFineInstallPlan(broken, &rejected, &reason), qPrintable(expected));
            QVERIFY2(reason.contains(expected), qPrintable(reason));
            QVERIFY(!rejected.loaded);
        };
        auto http = source;
        http.url.setScheme(QStringLiteral("http"));
        bad(http, QStringLiteral("HTTPS"));
        auto adPage = source;
        adPage.url = QUrl(QStringLiteral("https://optifine.net/adloadx?f=") + build.fileName);
        bad(adPage, QStringLiteral("直接指向"));
        auto adfoc = source;
        adfoc.url = QUrl(QStringLiteral("https://adfoc.us/serve/sitelinks/?id=475250&url=x"));
        bad(adfoc, QStringLiteral("直接指向"));
        auto wrongName = source;
        wrongName.url = QUrl(QStringLiteral("https://downloads.example.invalid/optifine/other.jar"));
        bad(wrongName, QStringLiteral("直接指向"));
        auto noHash = source;
        noHash.sha1.clear();
        bad(noHash, QStringLiteral("SHA1"));
        auto badHash = source;
        badHash.sha1 = QStringLiteral("abc123");
        bad(badHash, QStringLiteral("SHA1"));
        auto noSize = source;
        noSize.size = -1;
        bad(noSize, QStringLiteral("大小"));
        auto emptyUrl = source;
        emptyUrl.url = QUrl();
        bad(emptyUrl, QStringLiteral("HTTPS"));
        auto noPublisher = source;
        noPublisher.publisher.clear();
        bad(noPublisher, QStringLiteral("发布方"));
        OptiFineAutoSource publisherOnly;
        publisherOnly.publisher = QStringLiteral("只有说明没有地址");
        bad(publisherOnly, QStringLiteral("HTTPS"));
    }

    // 已核对过的缓存安装包直接复用；待下载量降为 0，并可离线安装。
    void planReusesCachedPackageAndShowsNoDownload()
    {
        GameRoot game;
        const auto build = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"));
        const auto bytes = packageBytes();
        const auto cache = game.path(QStringLiteral(".launcher/cache/optifine/") + build.fileName);
        writeFile(cache, bytes);

        OptiFineAutoSource source;
        source.url = QUrl(QStringLiteral("https://downloads.example.invalid/optifine/")
                          + build.fileName);
        source.sha1 = QString::fromLatin1(digest(bytes));
        source.size = bytes.size();
        source.publisher = QStringLiteral("测试用发布方许可镜像");
        OptiFinePlanRequest request;
        request.gameRoot = game.root;
        request.build = build;
        request.autoSource = source;
        OptiFineInstallPlan plan;
        QString error;
        QVERIFY2(buildOptiFineInstallPlan(request, &plan, &error), qPrintable(error));
        QVERIFY(plan.packageCached);
        QCOMPARE(plan.packagePath, cache);
        QCOMPARE(plan.downloadBytes, qint64(0));
        QCOMPARE(plan.packageBytes, qint64(bytes.size()));
        const auto *package = category(plan, QStringLiteral("OptiFine 安装包"));
        QVERIFY(package);
        QCOMPARE(package->reusable, 1);
        QCOMPARE(package->reusableBytes, qint64(bytes.size()));
        QVERIFY(plan.notes.join(QStringLiteral(" ")).contains(QStringLiteral("缓存")));
        QVERIFY(plan.guidance.contains(QStringLiteral("自动获取")));

        // 缓存内容被破坏时不能算可复用，安装时会重新获取。
        writeFile(cache, QByteArrayLiteral("corrupt cache"));
        OptiFineInstallPlan broken;
        QVERIFY2(buildOptiFineInstallPlan(request, &broken, &error), qPrintable(error));
        QVERIFY(!broken.packageCached);
        QCOMPARE(broken.downloadBytes, qint64(bytes.size()));
        QVERIFY(broken.notes.join(QStringLiteral(" ")).contains(QStringLiteral("未通过核对")));
    }

    // 手动接续：同一入口用玩家从官网选出的本地包完成安装；原实例与存档不变。
    void manualContinuationInstallsThroughUnifiedEntry()
    {
        GameRoot game;
        const auto build = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"));
        OptiFinePlanRequest request;
        request.gameRoot = game.root;
        request.build = build;
        OptiFineInstallPlan plan;
        QString error;
        QVERIFY2(buildOptiFineInstallPlan(request, &plan, &error), qPrintable(error));

        const auto bytes = packageBytes();
        const auto packagePath =
            QDir(game.temp.path()).filePath(QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar"));
        writeFile(packagePath, bytes);
        const auto java = makeFakeJava(game.temp);

        FakeInstaller installer;
        installer.game = build.gameVersion;
        installer.build = build.build;
        bool sawStagedPackage = false;
        installer.beforeWrite = [&](const OptiFineInstallerInvocation &invocation) {
            // 安装器运行时，真实游戏目录还没有任何 OptiFine 版本与库；原实例保持原样。
            QVERIFY(!QFileInfo(game.path(QStringLiteral("versions/1.20.1-OptiFine_HD_U_I6")))
                         .exists());
            QVERIFY(!QFileInfo(game.path(QStringLiteral("libraries/optifine"))).exists());
            QCOMPARE(readFile(game.path(QStringLiteral("instances/keep/saves/world/level.dat"))),
                     QByteArrayLiteral("existing save bytes"));
            QCOMPARE(invocation.javaExecutable, QFileInfo(java).absoluteFilePath());
            QVERIFY(invocation.stagingRoot.startsWith(game.root));
            QCOMPARE(invocation.userHome, optiFineIsolatedUserHome(invocation.stagingRoot));
            QCOMPARE(invocation.minecraftDirectory,
                     optiFineIsolatedMinecraftDirectory(invocation.stagingRoot));
            QVERIFY(invocation.packagePath.startsWith(invocation.stagingRoot));
            QVERIFY(invocation.arguments.contains(QStringLiteral("-Djava.awt.headless=true")));
            QVERIFY(invocation.arguments.contains(QStringLiteral("-Duser.home=")
                                                  + invocation.userHome));
            QCOMPARE(invocation.arguments.last(), QStringLiteral("optifine.Installer"));
            QVERIFY(invocation.arguments.contains(invocation.packagePath));
            QCOMPARE(invocation.environment.value(QStringLiteral("APPDATA")),
                     invocation.stagingRoot);
            // 暂存的是原始官方安装包副本，内容未被修改。
            QCOMPARE(readFile(invocation.packagePath), bytes);
            sawStagedPackage = true;
            // 隔离目录里准备好了原版与启动器配置标记，安装器只写这里。
            QVERIFY(QFileInfo(QDir(invocation.minecraftDirectory)
                                  .filePath(QStringLiteral("versions/1.20.1/1.20.1.json")))
                        .isFile());
            QVERIFY(QFileInfo(QDir(invocation.minecraftDirectory)
                                  .filePath(QStringLiteral("versions/1.20.1/1.20.1.jar")))
                        .isFile());
            QVERIFY(QFileInfo(QDir(invocation.minecraftDirectory)
                                  .filePath(QStringLiteral("launcher_profiles.json")))
                        .isFile());
        };
        OptiFineInstallSetup setup;
        setup.javaExecutable = java;
        setup.packagePath = packagePath;
        setup.runInstaller = installer.runner();
        OptiFineInstallResult result;
        QVERIFY2(installOptiFine(plan, setup, &result, &error), qPrintable(error));
        QVERIFY(sawStagedPackage);
        QCOMPARE(installer.calls, 1);
        QVERIFY(result.ok);
        QCOMPARE(result.gameVersion, QStringLiteral("1.20.1"));
        QCOMPARE(result.fullId, QStringLiteral("1.20.1-OptiFine_HD_U_I6"));
        QCOMPARE(result.versionDirectory,
                 game.path(QStringLiteral("versions/1.20.1-OptiFine_HD_U_I6")));
        QCOMPARE(result.packagePath, QFileInfo(packagePath).absoluteFilePath());
        QCOMPARE(result.packageSha1, QString::fromLatin1(digest(bytes)));
        QCOMPARE(result.packageBytes, qint64(bytes.size()));
        QVERIFY(!result.downloaded);
        QVERIFY(!result.reusedPackage);
        QCOMPARE(result.installerExitCode, 0);
        QCOMPARE(result.generatedFiles.size(), 4);
        QVERIFY(result.notes.join(QStringLiteral(" ")).contains(QStringLiteral("本地安装包")));

        // 安装结果完整，可由启动入口使用。
        QVERIFY(QFileInfo(game.path(QStringLiteral(
                    "versions/1.20.1-OptiFine_HD_U_I6/1.20.1-OptiFine_HD_U_I6.json"))).isFile());
        QVERIFY(QFileInfo(game.path(QStringLiteral(
                    "versions/1.20.1-OptiFine_HD_U_I6/1.20.1-OptiFine_HD_U_I6.jar"))).isFile());
        QVERIFY(QFileInfo(game.path(QStringLiteral(
                    "libraries/optifine/OptiFine/1.20.1_HD_U_I6/OptiFine-1.20.1_HD_U_I6.jar"))).isFile());
        QVERIFY(QFileInfo(game.path(QStringLiteral(
                    "libraries/optifine/launchwrapper-of/2.3/launchwrapper-of-2.3.jar"))).isFile());
        QVERIFY(optiFineProfileReady(game.root, result.fullId));
        // 原版、已有实例与其他版本目录保持不变。
        QCOMPARE(readFile(game.path(QStringLiteral("versions/1.20.1/1.20.1.jar"))),
                 game.baseJarBytes);
        QCOMPARE(readFile(game.path(QStringLiteral("versions/1.20.1/1.20.1.json"))),
                 game.baseJsonBytes);
        QCOMPARE(readFile(game.path(QStringLiteral("instances/keep/saves/world/level.dat"))),
                 QByteArrayLiteral("existing save bytes"));
        QCOMPARE(readFile(game.path(QStringLiteral("instances/keep/options.txt"))),
                 QByteArrayLiteral("renderDistance:12\n"));
        QCOMPARE(readFile(game.path(QStringLiteral("instances/keep/mods/existing.jar"))),
                 QByteArrayLiteral("existing mod"));
        QVERIFY(QFileInfo(game.path(QStringLiteral(
                    "versions/1.20.1-forge-47.4.32/1.20.1-forge-47.4.32.json"))).isFile());
        // 隔离目录在完成后清理，不留可被误用的暂存物；所选本地包保持原样。
        QVERIFY(!QFileInfo(game.path(QStringLiteral(".launcher/optifine-staging"))).exists());
        QCOMPARE(readFile(packagePath), bytes);
        // 待确认的清单选择（已确认的游戏、OptiFine 版本与目标目录）保持。
        QCOMPARE(plan.fullId, result.fullId);
        QCOMPARE(plan.gameRoot, game.root);
        QVERIFY(plan.manualPackageRequired);
    }

    // 自动获取分支：只请求登记的许可来源，下载并核对后走同一安装入口；再次安装复用缓存。
    void automaticInstallUsesConfiguredSourceAndReusesCache()
    {
        GameRoot game;
        const auto build = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"));
        const auto bytes = packageBytes();
        OptiFineAutoSource source;
        source.url = QUrl(QStringLiteral("https://downloads.example.invalid/optifine/")
                          + build.fileName);
        source.sha1 = QString::fromLatin1(digest(bytes));
        source.size = bytes.size();
        source.publisher = QStringLiteral("测试用发布方许可镜像");
        OptiFinePlanRequest request;
        request.gameRoot = game.root;
        request.build = build;
        request.autoSource = source;
        OptiFineInstallPlan plan;
        QString error;
        QVERIFY2(buildOptiFineInstallPlan(request, &plan, &error), qPrintable(error));
        QVERIFY(plan.automaticAvailable);

        FakeDownloader downloader;
        downloader.bodies.insert(source.url.toString(), bytes);
        FakeInstaller installer;
        installer.game = build.gameVersion;
        installer.build = build.build;
        QByteArray stagedPackageBytes;
        installer.beforeWrite = [&](const OptiFineInstallerInvocation &invocation) {
            stagedPackageBytes = readFile(invocation.packagePath);
        };
        const auto java = makeFakeJava(game.temp);
        OptiFineInstallSetup setup;
        setup.javaExecutable = java;
        setup.download = downloader.fetch();
        setup.runInstaller = installer.runner();
        OptiFineInstallResult result;
        QVERIFY2(installOptiFine(plan, setup, &result, &error), qPrintable(error));
        QCOMPARE(downloader.requested, QStringList{source.url.toString()});
        QCOMPARE(installer.calls, 1);
        QVERIFY(result.ok);
        QVERIFY(result.downloaded);
        QVERIFY(!result.reusedPackage);
        QCOMPARE(result.packagePath, game.path(QStringLiteral(".launcher/cache/optifine/")
                                               + build.fileName));
        QCOMPARE(readFile(result.packagePath), bytes);
        QCOMPARE(result.packageSha1, source.sha1);
        QCOMPARE(stagedPackageBytes, bytes);
        QVERIFY(optiFineProfileReady(game.root, result.fullId));
        QCOMPARE(readFile(game.path(QStringLiteral("instances/keep/saves/world/level.dat"))),
                 QByteArrayLiteral("existing save bytes"));
        QVERIFY(!QFileInfo(game.path(QStringLiteral(".launcher/optifine-staging"))).exists());

        // 再次安装：缓存已通过核对，不再发起下载，但仍走同一个安装入口并核对产物。
        FakeDownloader offline;
        FakeInstaller second;
        second.game = build.gameVersion;
        second.build = build.build;
        OptiFineInstallSetup again;
        again.javaExecutable = java;
        again.download = offline.fetch();
        again.runInstaller = second.runner();
        OptiFineInstallResult secondResult;
        QVERIFY2(installOptiFine(plan, again, &secondResult, &error), qPrintable(error));
        QCOMPARE(offline.calls, 0);
        QCOMPARE(second.calls, 1);
        QVERIFY(secondResult.ok);
        QVERIFY(!secondResult.downloaded);
        QVERIFY(secondResult.reusedPackage);
        QVERIFY(optiFineProfileReady(game.root, secondResult.fullId));
        QCOMPARE(readFile(game.path(QStringLiteral("instances/keep/saves/world/level.dat"))),
                 QByteArrayLiteral("existing save bytes"));
        QVERIFY(!QFileInfo(game.path(QStringLiteral(".launcher/optifine-staging"))).exists());
    }

    // 自动来源的包类型、版本或校验不符时，在执行安装器前停止并保留原实例。
    void badAutomaticPackageIsRejectedBeforeExecution()
    {
        const auto build = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"));
        auto run = [&](const QByteArray &served, const QByteArray &declaredSha,
                       const QString &expected, bool planWithServedSize) {
            GameRoot game;
            const auto java = makeFakeJava(game.temp);
            OptiFineAutoSource source;
            source.url = QUrl(QStringLiteral("https://downloads.example.invalid/optifine/")
                              + build.fileName);
            source.sha1 = QString::fromLatin1(declaredSha);
            source.size = planWithServedSize ? served.size() : qint64(1);
            source.publisher = QStringLiteral("测试用发布方许可镜像");
            OptiFinePlanRequest request;
            request.gameRoot = game.root;
            request.build = build;
            request.autoSource = source;
            OptiFineInstallPlan plan;
            QString error;
            // 来源登记本身合法时清单应成功；大小或内容不符由下载与安装前检查拦截。
            QVERIFY2(buildOptiFineInstallPlan(request, &plan, &error), qPrintable(error));
            FakeDownloader downloader;
            downloader.bodies.insert(source.url.toString(), served);
            FakeInstaller installer;
            installer.game = build.gameVersion;
            installer.build = build.build;
            OptiFineInstallSetup setup;
            setup.javaExecutable = java;
            setup.download = downloader.fetch();
            setup.runInstaller = installer.runner();
            OptiFineInstallResult result;
            QString installError;
            QVERIFY2(!installOptiFine(plan, setup, &result, &installError), qPrintable(expected));
            QVERIFY2(installError.contains(expected), qPrintable(installError));
            QCOMPARE(installer.calls, 0);
            QVERIFY(!result.ok);
            QVERIFY(!QFileInfo(game.path(QStringLiteral(
                        "versions/1.20.1-OptiFine_HD_U_I6"))).exists());
            QVERIFY(!QFileInfo(game.path(QStringLiteral("libraries/optifine"))).exists());
            QCOMPARE(readFile(game.path(QStringLiteral("instances/keep/saves/world/level.dat"))),
                     QByteArrayLiteral("existing save bytes"));
            QVERIFY(!QFileInfo(game.path(QStringLiteral(".launcher/optifine-staging"))).exists());
        };

        // 下载内容不是可检查的 JAR。
        const auto garbage = QByteArrayLiteral("this is not a jar");
        run(garbage, digest(garbage), QStringLiteral("未通过检查"), true);
        // 是 OptiFine 安装包，但构建不对。
        const auto wrongBuild =
            packageBytes(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I5"));
        run(wrongBuild, digest(wrongBuild), QStringLiteral("不匹配"), true);
        // 校验值不符：下载引擎拒绝发布，安装器不运行。
        const auto valid = packageBytes();
        run(valid, digest(QByteArrayLiteral("other bytes")), QStringLiteral("无法从登记的许可来源"), true);
        // 声明大小与实际不符。
        run(valid, digest(valid), QStringLiteral("无法从登记的许可来源"), false);
    }

    // 选错版本、选错游戏或文件损坏时可重新选择；每次失败都不改动原实例。
    void wrongOrCorruptLocalPackagesPreserveExistingInstance()
    {
        GameRoot game;
        const auto build = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"));
        OptiFinePlanRequest request;
        request.gameRoot = game.root;
        request.build = build;
        OptiFineInstallPlan plan;
        QString error;
        QVERIFY2(buildOptiFineInstallPlan(request, &plan, &error), qPrintable(error));
        const auto java = makeFakeJava(game.temp);
        FakeInstaller installer;
        installer.game = build.gameVersion;
        installer.build = build.build;
        OptiFineInstallSetup setup;
        setup.javaExecutable = java;
        setup.runInstaller = installer.runner();
        OptiFineInstallResult result;

        const auto corruptPath = QDir(game.temp.path()).filePath(QStringLiteral("broken.jar"));
        writeFile(corruptPath, QByteArrayLiteral("truncated or not a jar"));
        setup.packagePath = corruptPath;
        QVERIFY(!installOptiFine(plan, setup, &result, &error));
        QVERIFY(error.contains(QStringLiteral("无法使用所选安装包")));
        QCOMPARE(installer.calls, 0);
        QVERIFY(!QFileInfo(game.path(QStringLiteral("versions/1.20.1-OptiFine_HD_U_I6"))).exists());

        const auto wrongBuildPath = QDir(game.temp.path()).filePath(QStringLiteral("i5.jar"));
        writeFile(wrongBuildPath, packageBytes(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I5")));
        setup.packagePath = wrongBuildPath;
        QVERIFY(!installOptiFine(plan, setup, &result, &error));
        QVERIFY(error.contains(QStringLiteral("HD_U_I5")));
        QVERIFY(error.contains(QStringLiteral("HD_U_I6")));
        QVERIFY(error.contains(QStringLiteral("不匹配")));
        QCOMPARE(installer.calls, 0);

        const auto wrongGamePath = QDir(game.temp.path()).filePath(QStringLiteral("i4.jar"));
        writeFile(wrongGamePath, packageBytes(QStringLiteral("1.19.4"), QStringLiteral("HD_U_I4")));
        setup.packagePath = wrongGamePath;
        QVERIFY(!installOptiFine(plan, setup, &result, &error));
        QVERIFY(error.contains(QStringLiteral("1.19.4")));
        QVERIFY(error.contains(QStringLiteral("1.20.1")));
        QCOMPARE(installer.calls, 0);

        // 连续失败后原实例、原版与其他版本目录保持原样。
        QCOMPARE(readFile(game.path(QStringLiteral("instances/keep/saves/world/level.dat"))),
                 QByteArrayLiteral("existing save bytes"));
        QCOMPARE(readFile(game.path(QStringLiteral("versions/1.20.1/1.20.1.jar"))),
                 game.baseJarBytes);
        QVERIFY(QFileInfo(game.path(QStringLiteral(
                    "versions/1.20.1-forge-47.4.32/1.20.1-forge-47.4.32.json"))).isFile());
        QVERIFY(!QFileInfo(game.path(QStringLiteral(".launcher/optifine-staging"))).exists());

        // 重新选择正确的本地包后，沿用同一份清单完成安装。
        const auto validPath = QDir(game.temp.path()).filePath(QStringLiteral("valid.jar"));
        const auto validBytes = packageBytes();
        writeFile(validPath, validBytes);
        setup.packagePath = validPath;
        QVERIFY2(installOptiFine(plan, setup, &result, &error), qPrintable(error));
        QCOMPARE(installer.calls, 1);
        QVERIFY(result.ok);
        QCOMPARE(result.packageSha1, QString::fromLatin1(digest(validBytes)));
        QCOMPARE(plan.fullId, QStringLiteral("1.20.1-OptiFine_HD_U_I6"));
        QVERIFY(optiFineProfileReady(game.root, result.fullId));
        QCOMPARE(readFile(game.path(QStringLiteral("instances/keep/saves/world/level.dat"))),
                 QByteArrayLiteral("existing save bytes"));
    }

    // 安装器失败、缺产物、版本不符或写出意外目录时，不发布任何内容。
    void installerFailureAndIncompleteOutputsPreserveGameRoot()
    {
        const auto build = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"));
        const auto bytes = packageBytes();
        const auto packagePath = QDir(QDir::tempPath()).filePath(
            QStringLiteral("t27-optifine-installer-failure.jar"));
        writeFile(packagePath, bytes);
        const QStringList expectedIssues = {
            QStringLiteral("没有写出"),
            QStringLiteral("退出码 2"),
            QStringLiteral("不完整"),
            QStringLiteral("不完整"),
            QStringLiteral("不完整"),
            QStringLiteral("不完整"),
        };
        for (int variant = 0; variant < expectedIssues.size(); ++variant) {
            GameRoot game;
            OptiFinePlanRequest request;
            request.gameRoot = game.root;
            request.build = build;
            OptiFineInstallPlan plan;
            QString error;
            QVERIFY2(buildOptiFineInstallPlan(request, &plan, &error), qPrintable(error));
            FakeInstaller installer;
            installer.game = build.gameVersion;
            installer.build = build.build;
            switch (variant) {
            case 0: // 退出码 0 但没有写出产物：官方安装器找不到原版时会这样。
                installer.writeOutputs = false;
                installer.output = QByteArrayLiteral("Cannot find Minecraft 1.20.1");
                break;
            case 1:
                installer.exitCode = 2;
                installer.output = QByteArrayLiteral("installer failed badly");
                break;
            case 2:
                installer.writeOptiFineJar = false;
                break;
            case 3:
                installer.wrongLibraryVersion = true;
                break;
            case 4:
                installer.dropTweakerClass = true;
                break;
            case 5:
                installer.inheritsOverride = QStringLiteral("1.19.4");
                break;
            }
            OptiFineInstallSetup setup;
            setup.javaExecutable = makeFakeJava(game.temp);
            setup.packagePath = packagePath;
            setup.runInstaller = installer.runner();
            OptiFineInstallResult result;
            QVERIFY(!installOptiFine(plan, setup, &result, &error));
            QVERIFY2(error.contains(expectedIssues.at(variant)),
                     qPrintable(QStringLiteral("variant %1: %2").arg(variant).arg(error)));
            QCOMPARE(installer.calls, 1);
            QVERIFY(!result.ok);
            QVERIFY(!QFileInfo(game.path(QStringLiteral("versions/1.20.1-OptiFine_HD_U_I6")))
                         .exists());
            QVERIFY(!QFileInfo(game.path(QStringLiteral("libraries/optifine"))).exists());
            QCOMPARE(readFile(game.path(QStringLiteral("instances/keep/saves/world/level.dat"))),
                     QByteArrayLiteral("existing save bytes"));
            QVERIFY(!QFileInfo(game.path(QStringLiteral(".launcher/optifine-staging"))).exists());
            QVERIFY(!QFileInfo(game.path(QStringLiteral(
                        ".launcher/optifine/1.20.1-OptiFine_HD_U_I6.promoting"))).exists());
        }
        QFile::remove(packagePath);
    }

    // 重装时共享库内容不同会在写入前停止；发布中断时恢复旧版本目录，不留下半成品。
    void reinstallPreservesInstanceAndConflictsDoNotOverwrite()
    {
        GameRoot game;
        const auto build = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"));
        OptiFinePlanRequest request;
        request.gameRoot = game.root;
        request.build = build;
        OptiFineInstallPlan plan;
        QString error;
        QVERIFY2(buildOptiFineInstallPlan(request, &plan, &error), qPrintable(error));
        const auto bytes = packageBytes();
        const auto packagePath =
            QDir(game.temp.path()).filePath(QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar"));
        writeFile(packagePath, bytes);
        const auto java = makeFakeJava(game.temp);
        FakeInstaller installer;
        installer.game = build.gameVersion;
        installer.build = build.build;
        OptiFineInstallSetup setup;
        setup.javaExecutable = java;
        setup.packagePath = packagePath;
        setup.runInstaller = installer.runner();
        OptiFineInstallResult result;
        QVERIFY2(installOptiFine(plan, setup, &result, &error), qPrintable(error));
        const auto profilePath = game.path(
            QStringLiteral("versions/1.20.1-OptiFine_HD_U_I6/1.20.1-OptiFine_HD_U_I6.json"));
        const auto libraryPath = game.path(QStringLiteral(
            "libraries/optifine/OptiFine/1.20.1_HD_U_I6/OptiFine-1.20.1_HD_U_I6.jar"));
        const auto oldProfile = readFile(profilePath);
        const auto oldLibrary = readFile(libraryPath);
        QVERIFY(!oldProfile.isEmpty());
        QVERIFY(!oldLibrary.isEmpty());
        // 安装完成后玩家修改了实例存档；重装不能碰它。
        writeFile(game.path(QStringLiteral("instances/keep/saves/world/level.dat")),
                  QByteArrayLiteral("modified after install"));
        writeFile(libraryPath, QByteArrayLiteral("someone replaced the shared library"));
        FakeInstaller second;
        second.game = build.gameVersion;
        second.build = build.build;
        OptiFineInstallSetup again = setup;
        again.runInstaller = second.runner();
        QVERIFY(!installOptiFine(plan, again, &result, &error));
        QVERIFY(error.contains(QStringLiteral("共享依赖库已存在且内容不同")));
        QCOMPARE(second.calls, 1);
        // 旧版本描述与实例存档未被覆盖；被外部替换的共享库也没有被悄悄改回。
        QCOMPARE(readFile(profilePath), oldProfile);
        QCOMPARE(readFile(libraryPath), QByteArrayLiteral("someone replaced the shared library"));
        QCOMPARE(readFile(game.path(QStringLiteral("instances/keep/saves/world/level.dat"))),
                 QByteArrayLiteral("modified after install"));
        QVERIFY(!QFileInfo(game.path(QStringLiteral(".launcher/optifine-staging"))).exists());

        // 共享库恢复一致后重装：替换版本目录成功，不留下备份或安装标记。
        writeFile(libraryPath, oldLibrary);
        FakeInstaller third;
        third.game = build.gameVersion;
        third.build = build.build;
        again.runInstaller = third.runner();
        QVERIFY2(installOptiFine(plan, again, &result, &error), qPrintable(error));
        QCOMPARE(third.calls, 1);
        QVERIFY(result.ok);
        QCOMPARE(readFile(profilePath), oldProfile);
        QCOMPARE(readFile(libraryPath), oldLibrary);
        QVERIFY(optiFineProfileReady(game.root, result.fullId));
        QCOMPARE(readFile(game.path(QStringLiteral("instances/keep/saves/world/level.dat"))),
                 QByteArrayLiteral("modified after install"));
        const auto markerDir = QDir(game.path(QStringLiteral(".launcher/optifine")));
        QVERIFY(markerDir.entryList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());

        // 发布中途失败（目标库路径被一个目录挡住）时恢复原版本目录，不发布半成品。
        GameRoot blocked;
        OptiFinePlanRequest blockedRequest;
        blockedRequest.gameRoot = blocked.root;
        blockedRequest.build = build;
        OptiFineInstallPlan blockedPlan;
        QVERIFY2(buildOptiFineInstallPlan(blockedRequest, &blockedPlan, &error),
                 qPrintable(error));
        const auto oldDir = blocked.path(QStringLiteral("versions/1.20.1-OptiFine_HD_U_I6"));
        writeFile(oldDir + QStringLiteral("/1.20.1-OptiFine_HD_U_I6.json"),
                  QByteArrayLiteral("old profile"));
        writeFile(oldDir + QStringLiteral("/old-sentinel.txt"), QByteArrayLiteral("old file"));
        QDir().mkpath(blocked.path(QStringLiteral(
            "libraries/optifine/OptiFine/1.20.1_HD_U_I6/OptiFine-1.20.1_HD_U_I6.jar")));
        FakeInstaller rollback;
        rollback.game = build.gameVersion;
        rollback.build = build.build;
        OptiFineInstallSetup blockedSetup;
        blockedSetup.javaExecutable = makeFakeJava(blocked.temp);
        blockedSetup.packagePath = packagePath;
        blockedSetup.runInstaller = rollback.runner();
        OptiFineInstallResult blockedResult;
        QVERIFY(!installOptiFine(blockedPlan, blockedSetup, &blockedResult, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY2(QFileInfo(oldDir + QStringLiteral("/old-sentinel.txt")).isFile(),
                 "发布失败后应恢复原有版本目录");
        QCOMPARE(readFile(oldDir + QStringLiteral("/1.20.1-OptiFine_HD_U_I6.json")),
                 QByteArrayLiteral("old profile"));
        QVERIFY(!QFileInfo(oldDir + QStringLiteral("/1.20.1-OptiFine_HD_U_I6.jar")).exists());
        QVERIFY(!QFileInfo(blocked.path(QStringLiteral(
                    ".launcher/optifine/1.20.1-OptiFine_HD_U_I6.promoting"))).exists());
        QVERIFY(!QFileInfo(blocked.path(QStringLiteral(".launcher/optifine-staging"))).exists());
        QCOMPARE(readFile(blocked.path(QStringLiteral("instances/keep/saves/world/level.dat"))),
                 QByteArrayLiteral("existing save bytes"));
    }

    // 启动前检查识别完整安装、未完成标记、缺库、损坏库与不一致版本。
    void profileReadyDetectsIncompleteInstall()
    {
        GameRoot game;
        const auto build = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"));
        OptiFinePlanRequest request;
        request.gameRoot = game.root;
        request.build = build;
        OptiFineInstallPlan plan;
        QString error;
        QVERIFY2(buildOptiFineInstallPlan(request, &plan, &error), qPrintable(error));
        const auto packagePath =
            QDir(game.temp.path()).filePath(QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar"));
        writeFile(packagePath, packageBytes());
        FakeInstaller installer;
        installer.game = build.gameVersion;
        installer.build = build.build;
        OptiFineInstallSetup setup;
        setup.javaExecutable = makeFakeJava(game.temp);
        setup.packagePath = packagePath;
        setup.runInstaller = installer.runner();
        OptiFineInstallResult result;
        QVERIFY2(installOptiFine(plan, setup, &result, &error), qPrintable(error));
        const auto fullId = result.fullId;
        QStringList issues;
        QVERIFY2(optiFineProfileReady(game.root, fullId, &issues, &error), qPrintable(error));
        QVERIFY(issues.isEmpty());
        QVERIFY(!optiFineProfileReady(game.root, QStringLiteral("bad-id"), &issues, &error));
        QVERIFY(!error.isEmpty());

        const auto marker = game.path(QStringLiteral(".launcher/optifine/") + fullId
                                      + QStringLiteral(".promoting"));
        writeFile(marker, QByteArrayLiteral("interrupted"));
        QVERIFY(!optiFineProfileReady(game.root, fullId, &issues, &error));
        QVERIFY(error.contains(QStringLiteral("没有完成")));
        QFile::remove(marker);
        QVERIFY(optiFineProfileReady(game.root, fullId, &issues, &error));

        const auto libraryPath = game.path(QStringLiteral(
            "libraries/optifine/OptiFine/1.20.1_HD_U_I6/OptiFine-1.20.1_HD_U_I6.jar"));
        const auto library = readFile(libraryPath);
        writeFile(libraryPath, QByteArrayLiteral("not a jar"));
        QVERIFY(!optiFineProfileReady(game.root, fullId, &issues, &error));
        QVERIFY(error.contains(QStringLiteral("不是有效的 JAR")));
        writeFile(libraryPath, library);
        QVERIFY(optiFineProfileReady(game.root, fullId, &issues, &error));

        writeFile(libraryPath,
                  patchedJarBytes(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"), true, true,
                                  QStringLiteral("OptiFine_1.20.1_HD_U_I5")));
        QVERIFY(!optiFineProfileReady(game.root, fullId, &issues, &error));
        QVERIFY(error.contains(QStringLiteral("内嵌版本")));
        writeFile(libraryPath, library);
        QVERIFY(optiFineProfileReady(game.root, fullId, &issues, &error));

        const auto launchwrapperPath = game.path(QStringLiteral(
            "libraries/optifine/launchwrapper-of/2.3/launchwrapper-of-2.3.jar"));
        QFile::remove(launchwrapperPath);
        QVERIFY(!optiFineProfileReady(game.root, fullId, &issues, &error));
        QVERIFY(error.contains(QStringLiteral("launchwrapper")));
    }
};

QTEST_MAIN(TestOptiFine)
#include "tst_optifine.moc"
