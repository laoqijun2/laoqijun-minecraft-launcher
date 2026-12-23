#include "import.h"
#include "instances.h"
#include "launch.h"

#include <QComboBox>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMutex>
#include <QProcess>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QtTest>
#include <zlib.h>

// 实验版 ZIP 导入：压缩包只提供版本描述时，按它声明的有效来源准备内容，复用已有文件，
// 最后由真实启动模块按版本描述启动对应实验版。该套件链接 zip/launch，覆盖到启动参数。

namespace {
const QByteArray indexJson = R"({
    "objects":{
      "a.ogg":{"hash":"a9993e364706816aba3e25717850c26c9cd0d89d","size":3}
    }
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

QMap<QString, qint64> treeSizes(const QString &root)
{
    QMap<QString, qint64> sizes;
    if (!QFileInfo(root).isDir()) return sizes;
    QDirIterator it(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const auto path = it.next();
        sizes.insert(QDir(root).relativeFilePath(path), it.fileInfo().size());
    }
    return sizes;
}

QStringList strayManagedWorkingEntries(const QString &managedRoot)
{
    const QFileInfo info(managedRoot);
    const QDir parent(info.absolutePath());
    QStringList strays;
    for (const auto &name : parent.entryList(QDir::AllEntries | QDir::Hidden
                                                 | QDir::NoDotAndDotDot,
                                             QDir::Name)) {
        if (name.startsWith(info.fileName() + QStringLiteral(".import-"))) strays << name;
    }
    return strays;
}

// 构造 zip：本地头、中央目录与目录结束记录；deflate 覆盖压缩方式 8。
struct ZipFileEntry {
    QByteArray name;
    QByteArray content;
    bool deflate = false;
};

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

QByteArray buildZip(const QList<ZipFileEntry> &entries)
{
    auto put16 = [](QByteArray &out, quint16 value) {
        for (int index = 0; index < 2; ++index) out.append(char((value >> (8 * index)) & 0xff));
    };
    auto put32 = [](QByteArray &out, quint32 value) {
        for (int index = 0; index < 4; ++index) out.append(char((value >> (8 * index)) & 0xff));
    };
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
    QByteArray archive = bodies + directory;
    put32(archive, 0x06054b50);
    put16(archive, 0);
    put16(archive, 0);
    put16(archive, quint16(entries.size()));
    put16(archive, quint16(entries.size()));
    put32(archive, quint32(directory.size()));
    put32(archive, quint32(bodies.size()));
    put16(archive, 0);
    return archive;
}

// 正式版 1.20.1 的版本描述：实验版包声明继承它时，这些字段就是有效来源。
QByteArray releaseJson(const QString &id)
{
    return QStringLiteral(R"({
        "id":"%1","type":"release","mainClass":"net.minecraft.client.main.Main",
        "arguments":{
          "jvm":["-Djava.library.path=${natives_directory}","-cp","${classpath}"],
          "game":["--username","${auth_player_name}","--version","${version_name}",
                  "--gameDir","${game_directory}","--assetsDir","${assets_root}",
                  "--assetIndex","${assets_index_name}"]
        },
        "javaVersion":{"majorVersion":17},
        "downloads":{"client":{"size":3}},
        "logging":{"client":{"argument":"-Dlog4j.configurationFile=${path}",
                             "file":{"id":"client-1.12.xml","size":3}}},
        "assetIndex":{"id":"5","size":%2},
        "libraries":[{"name":"org.example:core:1.0",
                      "downloads":{"artifact":{"path":"core.jar","size":3}}}]
    })").arg(id).arg(indexJson.size()).toUtf8();
}

// 实验版的版本描述。jarSize 为 -1 表示描述里不声明客户端（只描述继承的父版本内容）。
QByteArray experimentalJson(const QString &id, const QByteArray &inheritsFrom = {},
                            int jarSize = 3)
{
    QJsonObject root;
    root.insert("id", id);
    root.insert("type", "pending");
    root.insert("mainClass", "net.minecraft.client.main.Main");
    if (!inheritsFrom.isEmpty()) root.insert("inheritsFrom", QString::fromUtf8(inheritsFrom));
    QJsonObject arguments;
    arguments.insert("jvm", QJsonArray{"-Djava.library.path=${natives_directory}", "-cp",
                                       "${classpath}"});
    arguments.insert("game", QJsonArray{"--username", "${auth_player_name}", "--version",
                                        "${version_name}", "--gameDir", "${game_directory}",
                                        "--assetsDir", "${assets_root}", "--assetIndex",
                                        "${assets_index_name}", "--versionType",
                                        "${version_type}"});
    root.insert("arguments", arguments);
    root.insert("javaVersion", QJsonObject{{"majorVersion", 17}});
    if (jarSize >= 0)
        root.insert("downloads",
                    QJsonObject{{"client", QJsonObject{{"size", jarSize}}}});
    if (inheritsFrom.isEmpty()) {
        root.insert("logging",
                    QJsonObject{{"client",
                                 QJsonObject{
                                     {"argument", "-Dlog4j.configurationFile=${path}"},
                                     {"file", QJsonObject{{"id", "client-1.12.xml"},
                                                          {"size", 3}}}}}});
        root.insert("assetIndex", QJsonObject{{"id", "5"}, {"size", indexJson.size()}});
        root.insert("libraries",
                    QJsonArray{QJsonObject{
                        {"name", "org.example:core:1.0"},
                        {"downloads",
                         QJsonObject{{"artifact", QJsonObject{{"path", "core.jar"}, {"size", 3}}}}}}});
    }
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

// 官方发布的实验版描述里，客户端、依赖库、资源索引与日志配置都带有地址与校验值。
const QString clientUrl = QStringLiteral("https://launcher.mojang.com/v1/objects/aa/client.jar");
const QString libraryUrl = QStringLiteral("https://libraries.minecraft.net/core.jar");
const QString indexUrl = QStringLiteral("https://launchermeta.mojang.com/v1/packages/5.json");
const QString logUrl = QStringLiteral("https://launcher.mojang.com/v1/objects/bb/client-1.12.xml");
const QString assetUrl = QStringLiteral(
    "https://resources.download.minecraft.net/a9/a9993e364706816aba3e25717850c26c9cd0d89d");

QString sha1(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

// 只提供版本描述、但描述里带齐地址与校验值：安装清单据此准备所有文件。
QByteArray sourcedExperimentalJson(const QString &id)
{
    QJsonObject root;
    root.insert("id", id);
    root.insert("type", "pending");
    root.insert("mainClass", "net.minecraft.client.main.Main");
    root.insert("arguments",
                QJsonObject{{"jvm", QJsonArray{"-Djava.library.path=${natives_directory}", "-cp",
                                               "${classpath}"}},
                            {"game", QJsonArray{"--username", "${auth_player_name}", "--version",
                                                "${version_name}", "--gameDir",
                                                "${game_directory}", "--assetsDir",
                                                "${assets_root}", "--assetIndex",
                                                "${assets_index_name}"}}});
    root.insert("javaVersion", QJsonObject{{"majorVersion", 17}});
    root.insert("downloads",
                QJsonObject{{"client", QJsonObject{{"size", 3},
                                                   {"sha1", sha1("abc")},
                                                   {"url", clientUrl}}}});
    root.insert("logging",
                QJsonObject{{"client",
                             QJsonObject{
                                 {"argument", "-Dlog4j.configurationFile=${path}"},
                                 {"file", QJsonObject{{"id", "client-1.12.xml"},
                                                      {"size", 3},
                                                      {"sha1", sha1("cfg")},
                                                      {"url", logUrl}}}}}});
    root.insert("assetIndex", QJsonObject{{"id", "5"},
                                          {"size", indexJson.size()},
                                          {"sha1", sha1(indexJson)},
                                          {"url", indexUrl}});
    root.insert("libraries",
                QJsonArray{QJsonObject{
                    {"name", "org.example:core:1.0"},
                    {"downloads",
                     QJsonObject{{"artifact", QJsonObject{{"path", "core.jar"},
                                                          {"size", 3},
                                                          {"sha1", sha1("lib")},
                                                          {"url", libraryUrl}}}}}}});
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

// 录制的取数与下载响应：导入按描述声明的地址取文件，测试不联网。
struct FakeSources {
    QMap<QString, QByteArray> metadata;  // 元数据（资源索引等）
    QMap<QString, QByteArray> files;     // 客户端、依赖库、资源对象与日志配置
    mutable QMutex mutex;
    QStringList requestedFiles;
    QStringList requestedMetadata;

    CatalogFetch fetch()
    {
        return [this](const QUrl &url, QByteArray *body, QString *error) {
            {
                QMutexLocker lock(&mutex);
                requestedMetadata << url.toString();
            }
            if (!metadata.contains(url.toString())) {
                if (error) *error = QStringLiteral("没有录制的元数据 %1").arg(url.toString());
                return false;
            }
            *body = metadata.value(url.toString());
            return true;
        };
    }

    DownloadFetch download()
    {
        return [this](const QUrl &url, const DownloadResume &resume,
                      DownloadResponse *response, QString *error) {
            {
                QMutexLocker lock(&mutex);
                requestedFiles << url.toString();
            }
            if (!files.contains(url.toString())) {
                if (error) *error = QStringLiteral("没有录制的文件 %1").arg(url.toString());
                return false;
            }
            response->body = files.value(url.toString());
            response->partial = false;
            response->totalSize = response->body.size();
            const auto offset = resume.offset;
            if (offset > 0) {
                if (offset >= response->body.size()) {
                    response->body.clear();
                    return true;
                }
                response->body.remove(0, int(offset));
            }
            return true;
        };
    }

    ImportSetup setup() { return ImportSetup{fetch(), download(), DownloadSource::Official}; }
};

// 一套「已有游戏」：正式版 1.20.1 的版本目录、依赖库、资源索引、资源对象与日志配置。
struct Fixture {
    QTemporaryDir temp;
    QString game = temp.filePath("已有游戏");
    QString version = game + "/versions/1.20.1";
    QString java = temp.filePath("jdk/bin/java");
    QString storeFile = temp.filePath("数据/instances.json");
    QString downloads = temp.filePath("下载");
    QString capture = temp.filePath("capture");

    Fixture()
    {
        putFile(version + "/1.20.1.json", releaseJson("1.20.1"));
        putFile(version + "/1.20.1.jar", "abc");
        putFile(game + "/libraries/core.jar", "lib");
        putFile(game + "/assets/indexes/5.json", indexJson);
        putFile(game + "/assets/objects/a9/a9993e364706816aba3e25717850c26c9cd0d89d", "abc");
        putFile(game + "/assets/log_configs/client-1.12.xml", "cfg");
        putFile(java, "#!/bin/sh\nexit 0\n");
        QFile::setPermissions(java, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                        | QFileDevice::ExeOwner);
        QDir().mkpath(downloads);
        QDir().mkpath(capture);
    }

    // 压缩包来源：Mojang 发布的实验版包只有一个版本描述（没有客户端与资源）。
    QString descriptorOnlyZip(const QString &id, const QString &fileName,
                              const QString &versionPrefix = {}) const
    {
        const auto path = downloads + '/' + fileName;
        putFile(path, buildZip({{(versionPrefix + id + '/' + id + ".json").toUtf8(),
                                experimentalJson(id), true}}));
        return path;
    }

    // 完整包：描述、客户端、依赖库、资源索引、日志配置都在压缩包里。
    QString completeZip(const QString &id) const
    {
        const auto archive = downloads + '/' + id + ".zip";
        putFile(archive, buildZip({{(id + '/' + id + ".json").toUtf8(), experimentalJson(id), true},
                                  {(id + '/' + id + ".jar").toUtf8(), "abc"},
                                  {QByteArray("libraries/core.jar"), "lib"},
                                  {QByteArray("assets/indexes/5.json"), indexJson},
                                  {QByteArray("assets/log_configs/client-1.12.xml"), "cfg"}}));
        return archive;
    }

    // 玩家用官方启动器下载过同一实验版后的「已有文件」：版本目录里只有客户端。
    QString preparedVersion(const QString &id, const QByteArray &jar = "abc") const
    {
        const auto directory = game + "/versions/" + id;
        putFile(directory + '/' + id + ".jar", jar);
        return directory;
    }

    void fakeJava(const QByteArray &body)
    {
        putFile(java, "#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$CAPTURE/args.txt\"\n"
                      "printf '%s' \"$PWD\" > \"$CAPTURE/cwd.txt\"\n" + body);
        QFile::setPermissions(java, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                        | QFileDevice::ExeOwner);
    }

    QByteArray captured(const char *name) const { return fileContents(capture + '/' + name); }
};

void clickWidget(QWidget *parent, const char *name)
{
    auto *button = parent->findChild<QPushButton *>(name);
    QVERIFY2(button, name);
    QTest::mouseClick(button, Qt::LeftButton);
}

LaunchPhase waitForPhase(QSignalSpy &spy, LaunchPhase wanted, int timeout = 8000)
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

bool containsItem(const ImportPreview &preview, const QString &relativePath)
{
    for (const auto &item : preview.items) {
        if (item.relativePath == relativePath) return true;
    }
    return false;
}
}

class ImportZipTests : public QObject {
    Q_OBJECT

private slots:
    void previewsRealVersionIdAndPendingContent()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        ImportApp app(&store);
        // 实验版标识不在官方清单里：导入不查询清单，仍然可以识别。
        const auto id = QStringLiteral("1.19_deep_dark_experimental_snapshot-1");
        const auto anchor = QFINDTESTDATA("fixtures/catalog/version_manifest_v2.json");
        QVERIFY2(!anchor.isEmpty(), "需要官方清单夹具");
        QVERIFY2(!fileContents(anchor).contains(id.toUtf8()), "夹具里不应列出实验版标识");

        const auto archive = fixture.descriptorOnlyZip(id, "官方实验版.zip");
        const auto archiveBefore = fileContents(archive);

        ImportPreview preview;
        QString error;
        QVERIFY2(app.preview(archive, &preview, &error), qPrintable(error));
        QCOMPARE(preview.kind, ImportKind::ZipArchive);
        QCOMPARE(preview.version, id);                 // 真实标识来自版本描述
        QCOMPARE(preview.archivePath, archive);
        QCOMPARE(preview.inheritedFrom, QString());
        QVERIFY(!preview.managedRoot.isEmpty());
        QVERIFY2(preview.problems.isEmpty(), qPrintable(preview.problems.join("；")));

        // 只有版本描述的包：客户端、依赖库、资源索引与日志配置都要补齐。
        const auto pending = preview.pending.join("；");
        QVERIFY2(pending.contains("客户端"), qPrintable(pending));
        QVERIFY2(pending.contains("依赖库"), qPrintable(pending));
        QVERIFY2(pending.contains("资源索引"), qPrintable(pending));
        QVERIFY2(pending.contains("日志配置"), qPrintable(pending));
        // 待补内容要给出可处理的原因与来源。
        QVERIFY2(pending.contains("下载地址"), qPrintable(pending));
        QVERIFY2(pending.contains("复用来源"), qPrintable(pending));
        QVERIFY(containsItem(preview, "versions/" + id + "/" + id + ".json"));
        // 预览只读压缩包：原件与托管目录都没有被改动。
        QCOMPARE(fileContents(archive), archiveBefore);
        QVERIFY(!QFileInfo::exists(preview.managedRoot));

        // 待补内容不阻止建立实例：导入后可继续补齐，补齐前启动会说明缺件。
        const auto result = app.importSelected(preview, {}, "实验版", fixture.java);
        QVERIFY2(result.ok, qPrintable(result.error));
        QVERIFY(!result.canceled);
        const auto created = result.instance;
        QVERIFY(created.isValid());
        QCOMPARE(created.gameVersion, id);
        QCOMPARE(created.versionDirectory,
                 QDir(preview.managedRoot).absoluteFilePath("versions/" + id));
        QVERIFY(QFileInfo(created.versionDirectory + '/' + id + ".json").isFile());
        QCOMPARE(store.selected().id, created.id);
        // 原件仍在原位，内容未变。
        QCOMPARE(fileContents(archive), archiveBefore);
    }

    void reusesPreparedFilesFromAnExistingGame()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto kept = store.create({fixture.version, "已有实例", fixture.java}, nullptr);
        QVERIFY(kept.isValid());
        const auto id = QStringLiteral("1.16_combat-6");
        // 玩家已经用官方启动器下载过同一实验版的客户端：
        fixture.preparedVersion(id);
        const auto archive = fixture.descriptorOnlyZip(id, "战斗测试.zip");
        const auto gameBefore = treeSizes(fixture.game);

        ImportApp app(&store);
        ImportPreviewOptions options;
        options.reuseRoot = fixture.game;
        ImportPreview preview;
        QString error;
        QVERIFY2(app.preview(archive, options, &preview, &error), qPrintable(error));
        QCOMPARE(preview.kind, ImportKind::ZipArchive);
        QCOMPARE(preview.version, id);
        QCOMPARE(preview.reuseRoot, QDir(fixture.game).absolutePath());
        QVERIFY2(preview.problems.isEmpty(), qPrintable(preview.problems.join("；")));
        QVERIFY2(preview.pending.isEmpty(), qPrintable(preview.pending.join("；")));
        // 复用内容记录来源文件；包内只有描述。
        QVERIFY(containsItem(preview, "versions/" + id + "/" + id + ".jar"));
        QVERIFY(containsItem(preview, "libraries/core.jar"));
        QVERIFY(containsItem(preview, "assets/indexes/5.json"));

        const auto result = app.importSelected(preview, {}, "战斗测试", fixture.java);
        QVERIFY2(result.ok, qPrintable(result.error));
        const auto created = result.instance;
        QCOMPARE(created.gameVersion, id);
        QCOMPARE(created.versionDirectory,
                 QDir(preview.managedRoot).absoluteFilePath("versions/" + id));
        // 复用的是已有文件：内容一致，来源没有被改动。
        QCOMPARE(fileContents(created.versionDirectory + '/' + id + ".jar"), QByteArray("abc"));
        QCOMPARE(fileContents(created.gameRoot + "/libraries/core.jar"), QByteArray("lib"));
        QCOMPARE(fileContents(created.gameRoot + "/assets/indexes/5.json"), indexJson);
        // 复用是链接而不是复制：托管目录里的客户端与目录都指回已有游戏目录。
        QVERIFY2(QFileInfo(created.versionDirectory + '/' + id + ".jar").isSymLink(),
                 "客户端应复用已有文件");
        QVERIFY2(QFileInfo(created.gameRoot + "/libraries").isSymLink(), "依赖库目录应复用");
        QVERIFY2(QFileInfo(created.gameRoot + "/assets").isSymLink(), "资源目录应复用");
        QCOMPARE(treeSizes(fixture.game), gameBefore);
        // 已有实例与选择保持原样，只多出实验版实例。
        QCOMPARE(store.instances().size(), 2);
        QCOMPARE(store.instance(kept.id).name, QStringLiteral("已有实例"));
    }

    void launchesTheImportedExperimentalVersion()
    {
#ifndef Q_OS_UNIX
        QSKIP("假 Java 是 POSIX 脚本。");
#endif
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto id = QStringLiteral("1.20.1-exp-fixture");
        const auto archive = fixture.completeZip(id);

        ImportApp app(&store);
        ImportPreview preview;
        QString error;
        QVERIFY2(app.preview(archive, &preview, &error), qPrintable(error));
        QVERIFY2(preview.problems.isEmpty(), qPrintable(preview.problems.join("；")));
        QVERIFY2(preview.pending.isEmpty(), qPrintable(preview.pending.join("；")));
        const auto imported = app.importSelected(preview, {}, "实验版", fixture.java);
        QVERIFY2(imported.ok, qPrintable(imported.error));
        const auto created = imported.instance;

        qputenv("CAPTURE", fixture.capture.toUtf8());
        // 现代版本的可信运行信号是资源重载 + 图集创建（工单 17）；只输出 Setting user 不算已运行。
        fixture.fakeJava("printf 'Setting user: Steve\\n'\n"
                         "printf 'Reloading ResourceManager: vanilla\\n'\n"
                         "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                         "sleep 5\n");
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        QVERIFY(spy.isValid());
        launcher.start({created.versionDirectory, fixture.java, QStringLiteral("Steve"),
                        created.directory});
        QCOMPARE(waitForPhase(spy, LaunchPhase::Running), LaunchPhase::Running);
        launcher.stop();

        const auto args = fixture.captured("args.txt");
        QVERIFY2(!args.isEmpty(), qPrintable(launcher.logExcerpt()));
        const auto lines = QString::fromUtf8(args).split('\n', Qt::SkipEmptyParts);
        const int versionIndex = lines.indexOf(QStringLiteral("--version"));
        QVERIFY(versionIndex >= 0);
        QCOMPARE(lines.value(versionIndex + 1), id);       // 启动的是实验版本标识
        QVERIFY2(!lines.contains(QStringLiteral("1.20.1")),
                 "不应回落到父版本标识");
        // 类路径里既有包内客户端，也有复用的依赖库。
        const auto classpath = lines.filter(QStringLiteral(".jar")).join(':');
        QVERIFY2(classpath.contains(created.versionDirectory + '/' + id + ".jar"),
                 qPrintable(classpath));
        QVERIFY2(classpath.contains(created.gameRoot + "/libraries/core.jar"), qPrintable(classpath));
    }

    void inheritedDescriptorIsPreparedFromItsParentVersion()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto id = QStringLiteral("1.20.1-exp-inherited-fixture");
        // 只声明继承 1.20.1 的实验版包：没有客户端、依赖库与资源声明。
        const auto childJson = experimentalJson(id, "1.20.1", -1);
        QVERIFY(!childJson.contains("\"downloads\""));
        const auto archive = fixture.downloads + "/继承实验版.zip";
        putFile(archive,
                buildZip({{(id + '/' + id + ".json").toUtf8(), childJson, true}}));

        ImportApp app(&store);
        ImportPreviewOptions options;
        options.reuseRoot = fixture.game;
        ImportPreview preview;
        QString error;
        QVERIFY2(app.preview(archive, options, &preview, &error), qPrintable(error));
        QCOMPARE(preview.version, id);
        QCOMPARE(preview.inheritedFrom, QStringLiteral("1.20.1"));
        QVERIFY2(preview.problems.isEmpty(), qPrintable(preview.problems.join("；")));
        QVERIFY2(preview.pending.isEmpty(), qPrintable(preview.pending.join("；")));

        const auto result = app.importSelected(preview, {}, "继承实验版", fixture.java);
        QVERIFY2(result.ok, qPrintable(result.error));
        const auto created = result.instance;
        QCOMPARE(created.gameVersion, id);
        // 导入结果是一份独立描述：父版本的字段已按包内描述补齐，启动不再依赖继承。
        QJsonParseError parseError{};
        const auto document = QJsonDocument::fromJson(
            fileContents(created.versionDirectory + '/' + id + ".json"), &parseError);
        QCOMPARE(parseError.error, QJsonParseError::NoError);
        const auto descriptor = document.object();
        QCOMPARE(descriptor.value("id").toString(), id);
        QVERIFY(!descriptor.contains("inheritsFrom"));
        QCOMPARE(descriptor.value("mainClass").toString(),
                 QStringLiteral("net.minecraft.client.main.Main"));
        QCOMPARE(descriptor.value("assetIndex").toObject().value("id").toString(),
                 QStringLiteral("5"));
        QCOMPARE(descriptor.value("downloads").toObject().value("client").toObject()
                     .value("size").toInt(), 3);
        QCOMPARE(descriptor.value("libraries").toArray().size(), 1);
        // 客户端来自父版本目录（官方启动器对继承版本的处理）。
        QVERIFY(QFileInfo(created.versionDirectory + '/' + id + ".jar").isFile());
        QCOMPARE(fileContents(created.versionDirectory + '/' + id + ".jar"), QByteArray("abc"));
    }

    void missingParentVersionIsReportedWithoutImporting()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto id = QStringLiteral("1.19-exp-missing-parent");
        const auto archive = fixture.downloads + "/缺父版本.zip";
        putFile(archive, buildZip({{(id + '/' + id + ".json").toUtf8(),
                                    experimentalJson(id, "1.19.2", -1), true}}));

        ImportApp app(&store);
        ImportPreviewOptions options;
        options.reuseRoot = fixture.game;
        ImportPreview preview;
        QString error;
        QVERIFY2(app.preview(archive, options, &preview, &error), qPrintable(error));
        const auto problems = preview.problems.join("；");
        QVERIFY2(problems.contains("1.19.2"), qPrintable(problems));
        QVERIFY2(problems.contains("父版本"), qPrintable(problems));
        // 明确说明限制：导入前就拒绝，不产生半成品实例。
        const auto result = app.importSelected(preview, {}, "缺父版本", fixture.java);
        QVERIFY(!result.ok);
        QVERIFY2(result.error.contains("待处理"), qPrintable(result.error));
        QCOMPARE(store.instances().size(), 0);
        QVERIFY(!QFileInfo::exists(preview.managedRoot));
    }

    void corruptAndEscapingArchivesKeepEverythingIntact()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto kept = store.create({fixture.version, "已有实例", fixture.java}, nullptr);
        QVERIFY(kept.isValid());
        const auto gameBefore = treeSizes(fixture.game);

        ImportApp app(&store);
        ImportPreview preview;
        QString error;

        // 损坏的压缩包：说明原因，不建立实例、不留托管目录。
        const auto corrupt = fixture.downloads + "/损坏.zip";
        putFile(corrupt, "这不是压缩包");
        QVERIFY(!app.preview(corrupt, &preview, &error));
        QVERIFY2(error.contains("zip"), qPrintable(error));
        QCOMPARE(store.instances().size(), 1);
        QCOMPARE(store.selected().id, kept.id);

        // 条目路径越出目标范围：拒绝整个压缩包，不写到托管目录之外。
        const auto escaping = fixture.downloads + "/越界.zip";
        const auto id = QStringLiteral("1.20.1-exp-escape");
        putFile(escaping,
                buildZip({{(id + '/' + id + ".json").toUtf8(), experimentalJson(id), true},
                          {QByteArray("../../越界.txt"), "evil"}}));
        const auto escapingBefore = fileContents(escaping);
        QVERIFY(!app.preview(escaping, &preview, &error));
        QVERIFY2(error.contains("不安全") || error.contains("路径"), qPrintable(error));
        QCOMPARE(fileContents(escaping), escapingBefore);
        QVERIFY(!QFileInfo::exists(fixture.temp.filePath("越界.txt")));
        QVERIFY(!QFileInfo::exists(fixture.temp.filePath("下载/越界.txt")));
        QCOMPARE(store.instances().size(), 1);
        QCOMPARE(treeSizes(fixture.game), gameBefore);

        // 没有版本描述：说明原因。
        const auto empty = fixture.downloads + "/空包.zip";
        putFile(empty, buildZip({{QByteArray("说明.txt"), "nothing"}}));
        QVERIFY(!app.preview(empty, &preview, &error));
        QVERIFY2(error.contains("版本描述") || error.contains("versions"), qPrintable(error));
    }

    void missingNecessaryInformationIsReportedWithoutImporting()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto id = QStringLiteral("1.20.1-exp-no-mainclass");
        auto descriptor = QJsonDocument::fromJson(experimentalJson(id)).object();
        descriptor.remove("mainClass");
        const auto archive = fixture.downloads + "/缺主类.zip";
        putFile(archive, buildZip({{(id + '/' + id + ".json").toUtf8(),
                                    QJsonDocument(descriptor).toJson(QJsonDocument::Indented),
                                    true}}));

        ImportApp app(&store);
        ImportPreview preview;
        QString error;
        QVERIFY2(app.preview(archive, &preview, &error), qPrintable(error));
        const auto problems = preview.problems.join("；");
        QVERIFY2(problems.contains("主类"), qPrintable(problems));
        const auto result = app.importSelected(preview, {}, "缺主类", fixture.java);
        QVERIFY(!result.ok);
        QVERIFY2(result.error.contains("待处理"), qPrintable(result.error));
        QCOMPARE(store.instances().size(), 0);
        QVERIFY(!QFileInfo::exists(preview.managedRoot));

        // 无法解析的描述同样说明原因。
        const auto broken = fixture.downloads + "/坏描述.zip";
        const auto brokenId = QStringLiteral("1.20.1-exp-broken");
        putFile(broken, buildZip({{(brokenId + '/' + brokenId + ".json").toUtf8(),
                                   QByteArray("{ not json"), true}}));
        QVERIFY2(app.preview(broken, &preview, &error), qPrintable(error));
        QVERIFY2(preview.problems.join("；").contains("解析"),
                 qPrintable(preview.problems.join("；")));
        QVERIFY(!app.importSelected(preview, {}, "坏描述", fixture.java).ok);
    }

    void cancelingDuringImportLeavesEverythingIntact()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto kept = store.create({fixture.version, "已有实例", fixture.java}, nullptr);
        QVERIFY(kept.isValid());
        const auto gameBefore = treeSizes(fixture.game);
        const auto id = QStringLiteral("1.20.1-exp-cancel");
        const auto archive = fixture.completeZip(id);
        const auto archiveBefore = fileContents(archive);

        ImportApp app(&store);
        ImportPreview preview;
        QString error;
        QVERIFY2(app.preview(archive, &preview, &error), qPrintable(error));
        const auto result = app.importSelected(preview, {}, "取消", fixture.java,
                                               [](int, int) { return false; });
        QVERIFY(result.canceled);
        QVERIFY(!result.ok);
        QVERIFY2(!result.error.isEmpty(), "取消需要说明原因");
        QCOMPARE(store.instances().size(), 1);
        QCOMPARE(store.selected().id, kept.id);
        QVERIFY(!QFileInfo::exists(preview.managedRoot));
        QCOMPARE(treeSizes(fixture.game), gameBefore);
        QCOMPARE(fileContents(archive), archiveBefore);
    }

    void dialogImportsExperimentalZipAndShowsPendingContent()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto id = QStringLiteral("1.20.1-exp-dialog");
        const auto archive = fixture.completeZip(id);

        ImportDialog dialog(&store, fixture.java);
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        auto *sourceField = dialog.findChild<QLineEdit *>("importSource");
        auto *problems = dialog.findChild<QLabel *>("importProblems");
        auto *summary = dialog.findChild<QLabel *>("importSummary");
        auto *start = dialog.findChild<QPushButton *>("importStart");
        QVERIFY(sourceField);
        QVERIFY(problems);
        QVERIFY(summary);
        QVERIFY(start);
        // 压缩包来源有独立的「选择压缩包」入口。
        QVERIFY(dialog.findChild<QPushButton *>("importBrowseZip"));

        sourceField->setText(archive);
        clickWidget(&dialog, "importPreview");
        QCOMPARE(dialog.preview().kind, ImportKind::ZipArchive);
        QCOMPARE(dialog.preview().version, id);
        QVERIFY2(summary->text().contains(id), qPrintable(summary->text()));
        QVERIFY2(problems->text().contains("可启动") || problems->text().contains("齐备"),
                 qPrintable(problems->text()));
        QVERIFY(start->isEnabled());
        clickWidget(&dialog, "importStart");
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        QVERIFY(dialog.wasImported());
        const auto created = dialog.importedInstance();
        QVERIFY(created.isValid());
        QCOMPARE(created.gameVersion, id);
        QVERIFY(QFileInfo(created.versionDirectory + '/' + id + ".jar").isFile());

        // 只提供描述的包：窗口列出待补内容，仍允许导入。
        Fixture second;
        InstanceStore secondStore(second.storeFile);
        const auto secondId = QStringLiteral("1.20.1-exp-pending-dialog");
        const auto secondArchive = second.descriptorOnlyZip(secondId, "只有描述.zip");
        ImportDialog pendingDialog(&secondStore, second.java);
        pendingDialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&pendingDialog));
        pendingDialog.findChild<QLineEdit *>("importSource")->setText(secondArchive);
        clickWidget(&pendingDialog, "importPreview");
        auto *pendingProblems = pendingDialog.findChild<QLabel *>("importProblems");
        QVERIFY(pendingProblems);
        QVERIFY2(pendingProblems->text().contains("待补"),
                 qPrintable(pendingProblems->text()));
        QVERIFY(pendingDialog.findChild<QPushButton *>("importStart")->isEnabled());
        clickWidget(&pendingDialog, "importStart");
        QCOMPARE(pendingDialog.result(), int(QDialog::Accepted));
        QCOMPARE(pendingDialog.importedInstance().gameVersion, secondId);

        // 损坏的压缩包：窗口说明原因，导入按钮不可用。
        ImportDialog badDialog(&secondStore, second.java);
        badDialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&badDialog));
        const auto corrupt = second.downloads + "/坏.zip";
        putFile(corrupt, "这不是压缩包");
        badDialog.findChild<QLineEdit *>("importSource")->setText(corrupt);
        clickWidget(&badDialog, "importPreview");
        auto *badProblems = badDialog.findChild<QLabel *>("importProblems");
        QVERIFY(badProblems);
        QVERIFY2(badProblems->text().contains("zip"), qPrintable(badProblems->text()));
        QVERIFY(!badDialog.findChild<QPushButton *>("importStart")->isEnabled());
        clickWidget(&badDialog, "importCancel");
        QCOMPARE(badDialog.result(), int(QDialog::Rejected));
        QCOMPARE(secondStore.instances().size(), 1);
    }

    void zipWithoutOfficialCatalogEntryIsStillImportable()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto id = QStringLiteral("24w14potato");
        const auto archive = fixture.completeZip(id);
        const auto archiveBefore = fileContents(archive);

        ImportApp app(&store);
        ImportPreview preview;
        QString error;
        QVERIFY2(app.preview(archive, &preview, &error), qPrintable(error));
        QCOMPARE(preview.version, id);
        const auto result = app.importSelected(preview, {}, {}, fixture.java);
        QVERIFY2(result.ok, qPrintable(result.error));
        // 名称留空时使用版本标识。
        QCOMPARE(result.instance.name, id);
        QCOMPARE(result.instance.gameVersion, id);
        // 压缩包本身从未被写入。
        QCOMPARE(fileContents(archive), archiveBefore);
    }

    // 只提供版本描述的包：按描述声明的地址准备客户端、依赖库、资源与日志配置，
    // 结果放进托管隔离目录并能直接启动。
    void descriptorOnlyZipIsPreparedFromDeclaredSources()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto id = QStringLiteral("1.20.1-exp-prepared");
        const auto archive = fixture.downloads + "/只提供描述.zip";
        putFile(archive, buildZip({{(id + '/' + id + ".json").toUtf8(),
                                    sourcedExperimentalJson(id), true}}));
        const auto archiveBefore = fileContents(archive);

        FakeSources sources;
        sources.metadata.insert(indexUrl, indexJson);
        sources.files.insert(clientUrl, "abc");
        sources.files.insert(libraryUrl, "lib");
        sources.files.insert(logUrl, "cfg");
        sources.files.insert(assetUrl, "abc");

        ImportApp app(&store);
        ImportPreviewOptions options;
        options.setup = sources.setup();
        ImportPreview preview;
        QString error;
        QVERIFY2(app.preview(archive, options, &preview, &error), qPrintable(error));
        QVERIFY2(preview.problems.isEmpty(), qPrintable(preview.problems.join("；")));
        QVERIFY2(preview.pending.isEmpty(), qPrintable(preview.pending.join("；")));
        QVERIFY(preview.canPrepare);
        // 客户端、依赖库、日志配置与一项资源对象需要准备；索引是元数据，不算下载项。
        QCOMPARE(preview.downloadFiles, 4);
        QCOMPARE(preview.downloadBytes, qint64(3 + 3 + 3 + 3));

        const auto result = app.importSelected(preview, {}, "准备好", fixture.java);
        QVERIFY2(result.ok, qPrintable(result.error));
        const auto created = result.instance;
        QCOMPARE(created.gameVersion, id);
        QVERIFY2(created.versionDirectory.startsWith(preview.managedRoot),
                 qPrintable(created.versionDirectory));
        // 托管隔离目录里按清单落盘：描述、客户端、依赖库、资源索引、资源对象与日志配置。
        QVERIFY(QFileInfo(created.versionDirectory + '/' + id + ".json").isFile());
        QCOMPARE(fileContents(created.versionDirectory + '/' + id + ".jar"), QByteArray("abc"));
        QCOMPARE(fileContents(created.gameRoot + "/libraries/core.jar"), QByteArray("lib"));
        QCOMPARE(fileContents(created.gameRoot + "/assets/indexes/5.json"), indexJson);
        QCOMPARE(fileContents(created.gameRoot
                              + "/assets/objects/a9/"
                                "a9993e364706816aba3e25717850c26c9cd0d89d"),
                 QByteArray("abc"));
        QCOMPARE(fileContents(created.gameRoot + "/assets/log_configs/client-1.12.xml"),
                 QByteArray("cfg"));
        // 来源压缩包没有被改动，录制的地址都被真实请求过。
        QCOMPARE(fileContents(archive), archiveBefore);
        QVERIFY2(sources.requestedFiles.contains(clientUrl), "应请求声明的客户端地址");
        QVERIFY2(sources.requestedFiles.contains(libraryUrl), "应请求声明的依赖库地址");
        QVERIFY2(sources.requestedMetadata.contains(indexUrl), "应取声明的资源索引");

        // 准备好的实例按实验版标识启动。
#ifndef Q_OS_UNIX
        QSKIP("假 Java 是 POSIX 脚本。");
#else
        qputenv("CAPTURE", fixture.capture.toUtf8());
        // 现代版本的可信运行信号是资源重载 + 图集创建（工单 17）；只输出 Setting user 不算已运行。
        fixture.fakeJava("printf 'Setting user: Steve\\n'\n"
                         "printf 'Reloading ResourceManager: vanilla\\n'\n"
                         "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                         "sleep 5\n");
        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        launcher.start({created.versionDirectory, fixture.java, QStringLiteral("Steve"),
                        created.directory});
        QCOMPARE(waitForPhase(spy, LaunchPhase::Running), LaunchPhase::Running);
        launcher.stop();
        const auto lines = QString::fromUtf8(fixture.captured("args.txt"))
                               .split('\n', Qt::SkipEmptyParts);
        const int versionIndex = lines.indexOf(QStringLiteral("--version"));
        QVERIFY(versionIndex >= 0);
        QCOMPARE(lines.value(versionIndex + 1), id);
#endif
    }

    // 描述声明的文件与校验值不一致：准备失败，不建立实例，也不留下半成品托管目录。
    void declaredContentThatFailsVerificationBlocksImport()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto kept = store.create({fixture.version, "已有实例", fixture.java}, nullptr);
        QVERIFY(kept.isValid());
        const auto id = QStringLiteral("1.20.1-exp-verification");
        const auto archive = fixture.downloads + "/校验失败.zip";
        putFile(archive, buildZip({{(id + '/' + id + ".json").toUtf8(),
                                    sourcedExperimentalJson(id), true}}));
        const auto archiveBefore = fileContents(archive);

        FakeSources sources;
        sources.metadata.insert(indexUrl, indexJson);
        sources.files.insert(clientUrl, "abc");
        sources.files.insert(logUrl, "cfg");
        sources.files.insert(assetUrl, "abc");
        sources.files.insert(libraryUrl, "这不是 core.jar");  // 与声明的 SHA1 不符

        ImportApp app(&store);
        ImportPreviewOptions options;
        options.setup = sources.setup();
        options.useSelectedInstance = false;  // 只看这次准备的文件，不借用已有实例的内容
        ImportPreview preview;
        QString error;
        QVERIFY2(app.preview(archive, options, &preview, &error), qPrintable(error));
        const auto result = app.importSelected(preview, {}, "校验失败", fixture.java);
        QVERIFY(!result.ok);
        QVERIFY2(result.error.contains("失败") || result.error.contains("校验"),
                 qPrintable(result.error));
        // 已有实例与选择保持原样，没有新增实例，托管目录被清理，压缩包未改动。
        QCOMPARE(store.instances().size(), 1);
        QCOMPARE(store.selected().id, kept.id);
        QVERIFY(!QFileInfo::exists(preview.managedRoot));
        QCOMPARE(fileContents(archive), archiveBefore);
    }

    // 导入窗口在有下载实现时说明将要准备的内容，并按同一路径完成导入。
    void dialogPreparesDescriptorOnlyZip()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto id = QStringLiteral("1.20.1-exp-dialog-prepared");
        const auto archive = fixture.downloads + "/窗口准备.zip";
        putFile(archive, buildZip({{(id + '/' + id + ".json").toUtf8(),
                                    sourcedExperimentalJson(id), true}}));
        FakeSources sources;
        sources.metadata.insert(indexUrl, indexJson);
        sources.files.insert(clientUrl, "abc");
        sources.files.insert(libraryUrl, "lib");
        sources.files.insert(logUrl, "cfg");
        sources.files.insert(assetUrl, "abc");

        ImportDialog dialog(&store, fixture.java, sources.setup());
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        dialog.findChild<QLineEdit *>("importSource")->setText(archive);
        clickWidget(&dialog, "importPreview");
        QCOMPARE(dialog.preview().kind, ImportKind::ZipArchive);
        QCOMPARE(dialog.preview().version, id);
        QVERIFY(dialog.preview().canPrepare);
        auto *problems = dialog.findChild<QLabel *>("importProblems");
        QVERIFY(problems);
        QVERIFY2(problems->text().contains("准备"), qPrintable(problems->text()));
        auto *start = dialog.findChild<QPushButton *>("importStart");
        QVERIFY(start->isEnabled());
        clickWidget(&dialog, "importStart");
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        const auto created = dialog.importedInstance();
        QVERIFY(created.isValid());
        QCOMPARE(created.gameVersion, id);
        QVERIFY(QFileInfo(created.versionDirectory + '/' + id + ".jar").isFile());
        QCOMPARE(store.instances().size(), 1);
    }

    // 再次导入只含描述的包（这次没有下载实现）时，先前准备的文件不能被删掉。
    void reimportingDescriptorOnlyKeepsPreparedFiles()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto id = QStringLiteral("1.20.1-exp-reimport");
        const auto archive = fixture.downloads + "/再次导入.zip";
        putFile(archive, buildZip({{(id + '/' + id + ".json").toUtf8(),
                                    sourcedExperimentalJson(id), true}}));
        FakeSources sources;
        sources.metadata.insert(indexUrl, indexJson);
        sources.files.insert(clientUrl, "abc");
        sources.files.insert(libraryUrl, "lib");
        sources.files.insert(logUrl, "cfg");
        sources.files.insert(assetUrl, "abc");

        ImportApp app(&store);
        ImportPreviewOptions prepared;
        prepared.setup = sources.setup();
        ImportPreview first;
        QString error;
        QVERIFY2(app.preview(archive, prepared, &first, &error), qPrintable(error));
        const auto done = app.importSelected(first, {}, "第一次", fixture.java);
        QVERIFY2(done.ok, qPrintable(done.error));
        const auto managedRoot = first.managedRoot;
        QCOMPARE(fileContents(managedRoot + "/versions/" + id + '/' + id + ".jar"),
                 QByteArray("abc"));

        // 这次没有取数与下载实现：只按包内描述与已有文件导入。
        ImportPreviewOptions local;
        local.useSelectedInstance = false;
        ImportPreview second;
        QVERIFY2(app.preview(archive, local, &second, &error), qPrintable(error));
        QVERIFY(!second.canPrepare);
        const auto again = app.importSelected(second, {}, "第二次", fixture.java);
        QVERIFY2(again.ok, qPrintable(again.error));
        // 描述更新后仍然保留先前准备好的客户端与依赖库。
        QCOMPARE(fileContents(managedRoot + "/versions/" + id + '/' + id + ".jar"),
                 QByteArray("abc"));
        QCOMPARE(fileContents(managedRoot + "/libraries/core.jar"), QByteArray("lib"));
        QCOMPARE(store.instances().size(), 2);
    }

    // 重复导入同一实验版时，失败或取消不能让已有托管内容、实验版实例与存档受损，
    // 也不能留下半成品工作目录。
    void duplicateImportFailureAndCancelKeepPreparedInstance()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto id = QStringLiteral("1.20.1-exp-duplicate");
        const auto archive = fixture.downloads + "/重复导入.zip";
        putFile(archive, buildZip({{(id + '/' + id + ".json").toUtf8(),
                                    sourcedExperimentalJson(id), true}}));
        FakeSources sources;
        sources.metadata.insert(indexUrl, indexJson);
        sources.files.insert(clientUrl, "abc");
        sources.files.insert(libraryUrl, "lib");
        sources.files.insert(logUrl, "cfg");
        sources.files.insert(assetUrl, "abc");

        ImportApp app(&store);
        ImportPreviewOptions prepared;
        prepared.setup = sources.setup();
        prepared.useSelectedInstance = false;
        ImportPreview first;
        QString error;
        QVERIFY2(app.preview(archive, prepared, &first, &error), qPrintable(error));
        const auto done = app.importSelected(first, {}, "第一次", fixture.java);
        QVERIFY2(done.ok, qPrintable(done.error));
        const auto managedRoot = first.managedRoot;
        const auto worldFile = done.instance.directory + "/saves/world/level.dat";
        putFile(worldFile, "world-data");
        const auto managedBefore = treeSizes(managedRoot);
        QVERIFY(managedBefore.contains(QStringLiteral("versions/") + id + '/' + id + ".jar"));
        QVERIFY(managedBefore.contains(QStringLiteral("libraries/core.jar")));
        QVERIFY(managedBefore.contains(QStringLiteral("assets/indexes/5.json")));
        const auto instanceCount = store.instances().size();
        const auto selectedId = store.selected().id;

        // 第二次导入的包多声明一个旧托管树里没有的依赖库：下载失败必然发生在
        // 工作目录已经组装了一部分之后，用来验证旧内容与旧实例不受影响。
        const auto extraUrl = QStringLiteral("https://libraries.minecraft.net/extra.jar");
        auto descriptor = QJsonDocument::fromJson(sourcedExperimentalJson(id)).object();
        auto libraries = descriptor.value(QStringLiteral("libraries")).toArray();
        libraries.append(QJsonObject{
            {QStringLiteral("name"), QStringLiteral("org.example:extra:1.0")},
            {QStringLiteral("downloads"),
             QJsonObject{{QStringLiteral("artifact"),
                          QJsonObject{{QStringLiteral("path"), QStringLiteral("extra.jar")},
                                      {QStringLiteral("size"), 5},
                                      {QStringLiteral("sha1"), sha1("extra")},
                                      {QStringLiteral("url"), extraUrl}}}}}});
        descriptor.insert(QStringLiteral("libraries"), libraries);
        const auto updated = fixture.downloads + "/重复导入-变化.zip";
        putFile(updated, buildZip({{(id + '/' + id + ".json").toUtf8(),
                                    QJsonDocument(descriptor).toJson(), true}}));

        // 失败：新依赖库的响应缺失，准备阶段必然失败。
        ImportPreviewOptions failing;
        failing.setup = sources.setup();
        failing.useSelectedInstance = false;
        ImportPreview second;
        QVERIFY2(app.preview(updated, failing, &second, &error), qPrintable(error));
        QVERIFY(second.canPrepare);
        const auto failed = app.importSelected(second, {}, "第二次失败", fixture.java);
        QVERIFY(!failed.ok);
        QVERIFY(!failed.canceled);
        QVERIFY2(failed.error.contains(QStringLiteral("失败")), qPrintable(failed.error));
        QCOMPARE(treeSizes(managedRoot), managedBefore);
        QCOMPARE(fileContents(worldFile), QByteArray("world-data"));
        QCOMPARE(store.instances().size(), instanceCount);
        QCOMPARE(store.selected().id, selectedId);
        QVERIFY2(strayManagedWorkingEntries(managedRoot).isEmpty(),
                 qPrintable(strayManagedWorkingEntries(managedRoot).join(QStringLiteral(","))));
        QVERIFY(!QFileInfo::exists(store.instancesRoot() + "/.import-staging"));

        // 取消：新依赖库可用，但下载进度回调在准备阶段取消，同样只丢弃工作目录。
        sources.files.insert(extraUrl, "extra");
        ImportPreviewOptions canceling;
        canceling.setup = sources.setup();
        canceling.useSelectedInstance = false;
        ImportPreview third;
        QVERIFY2(app.preview(updated, canceling, &third, &error), qPrintable(error));
        QVERIFY(third.canPrepare);
        const auto canceled = app.importSelected(
            third, {}, "第二次取消", fixture.java,
            [](int, int total) { return total <= 1; });
        QVERIFY(canceled.canceled);
        QVERIFY(!canceled.ok);
        QCOMPARE(treeSizes(managedRoot), managedBefore);
        QCOMPARE(fileContents(worldFile), QByteArray("world-data"));
        QCOMPARE(store.instances().size(), instanceCount);
        QCOMPARE(store.selected().id, selectedId);
        QVERIFY(strayManagedWorkingEntries(managedRoot).isEmpty());
        QVERIFY(!QFileInfo::exists(store.instancesRoot() + "/.import-staging"));

        // 无下载实现的重复导入路径：托管树已切换后建立实例失败（非法实例名），
        // 也必须恢复旧托管树，不留下半成品或丢失已准备内容。
        ImportPreviewOptions localOnly;
        localOnly.useSelectedInstance = false;
        ImportPreview fourth;
        QVERIFY2(app.preview(archive, localOnly, &fourth, &error), qPrintable(error));
        QVERIFY(!fourth.canPrepare);
        QVERIFY(fourth.problems.isEmpty());
        const auto badInstance = app.importSelected(fourth, {},
                                                    QStringLiteral("坏\n名字"), fixture.java);
        QVERIFY(!badInstance.ok);
        QVERIFY2(badInstance.error.contains(QStringLiteral("实例名")),
                 qPrintable(badInstance.error));
        QCOMPARE(treeSizes(managedRoot), managedBefore);
        QCOMPARE(fileContents(worldFile), QByteArray("world-data"));
        QCOMPARE(store.instances().size(), instanceCount);
        QCOMPARE(store.selected().id, selectedId);
        QVERIFY2(strayManagedWorkingEntries(managedRoot).isEmpty(),
                 qPrintable(strayManagedWorkingEntries(managedRoot).join(QStringLiteral(","))));
        QVERIFY(!QFileInfo::exists(store.instancesRoot() + "/.import-staging"));
    }

    // 真实材料：官方的实验版描述包 + 本机已按描述声明的地址准备好的文件。
    // 未设置环境变量时跳过，自动化测试始终使用上面的自造样例。
    void realExperimentalZipRun()
    {
        const auto archive = qEnvironmentVariable("LAUNCHER_REAL_EXPERIMENTAL_ZIP");
        const auto reuseRoot = qEnvironmentVariable("LAUNCHER_REAL_GAME_ROOT");
        const auto java = qEnvironmentVariable("LAUNCHER_REAL_JAVA");
        const auto storeDir = qEnvironmentVariable("LAUNCHER_REAL_STORE_DIR");
        if (archive.isEmpty()) QSKIP("未指定真实实验版包（LAUNCHER_REAL_EXPERIMENTAL_ZIP）");

        QTemporaryDir work;
        QVERIFY(work.isValid());
        if (!storeDir.isEmpty()) QDir().mkpath(storeDir);
        const auto storeFile = storeDir.isEmpty() ? work.filePath("数据/instances.json")
                                                  : storeDir + "/instances.json";
        InstanceStore store(storeFile);
        ImportApp app(&store);
        ImportPreviewOptions options;
        options.reuseRoot = reuseRoot;
        // 真实网络：版本描述来自压缩包，其余文件按描述声明的官方地址取。
        if (qEnvironmentVariableIsSet("LAUNCHER_REAL_NETWORK"))
            options.setup = ImportSetup{httpFetch(), httpDownloadFetch(),
                                        downloadSourceFromEnvironment()};
        ImportPreview preview;
        QString error;
        QVERIFY2(app.preview(archive, options, &preview, &error), qPrintable(error));
        qInfo().noquote() << "真实实验版标识:" << preview.version;
        qInfo().noquote() << "继承:" << (preview.inheritedFrom.isEmpty() ? "无" : preview.inheritedFrom);
        qInfo().noquote() << "复用来源:" << preview.reuseRoot;
        qInfo().noquote() << "可识别内容:" << preview.items.size() << "项";
        qInfo().noquote() << "准备方式:" << (preview.canPrepare ? "按声明地址准备" : "只复用已有文件")
                          << "需准备" << preview.downloadFiles << "项"
                          << preview.downloadBytes << "字节，可复用" << preview.reusableFiles << "项";
        for (const auto &pendingItem : preview.pending)
            qInfo().noquote() << "待补:" << pendingItem;
        QVERIFY2(preview.problems.isEmpty(),
                 qPrintable(preview.problems.join(QStringLiteral("；"))));
        QVERIFY2(preview.version.contains("experimental") || !preview.version.isEmpty(),
                 qPrintable(preview.version));

        if (java.isEmpty()) {
            qInfo().noquote() << "未指定 LAUNCHER_REAL_JAVA：只核对预览与待补内容。";
            return;
        }
        const auto result = app.importSelected(preview, {}, QStringLiteral("真实实验版"), java);
        QVERIFY2(result.ok, qPrintable(result.error));
        const auto created = result.instance;
        QCOMPARE(created.gameVersion, preview.version);
        QCOMPARE(created.versionDirectory,
                 QDir(preview.managedRoot).absoluteFilePath("versions/" + preview.version));
        qInfo().noquote() << "托管版本目录:" << created.versionDirectory;

        GameLauncher launcher;
        QSignalSpy spy(&launcher, &GameLauncher::phaseChanged);
        QVERIFY(spy.isValid());
        launcher.start({created.versionDirectory, java, QStringLiteral("Steve"), created.directory});
        auto reached = LaunchPhase::Preparing;
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 120000) {
            for (const auto &arguments : spy) {
                const auto phase = arguments.first().value<LaunchPhase>();
                if (phase != LaunchPhase::Running && phase != LaunchPhase::Failed) continue;
                reached = phase;
                qInfo().noquote() << "启动阶段:"
                                  << (phase == LaunchPhase::Running ? "运行中" : "失败")
                                  << arguments.at(1).toString().left(600);
                break;
            }
            if (reached != LaunchPhase::Preparing) break;
            QTest::qWait(200);
        }
        const int waitSeconds = qEnvironmentVariableIntValue("LAUNCHER_REAL_WAIT_SECONDS");
        if (reached == LaunchPhase::Running && waitSeconds > 0) {
            qInfo().noquote() << "保持运行" << waitSeconds << "秒，供窗口标题与截图核对";
            QElapsedTimer hold;
            hold.start();
            while (hold.elapsed() < qint64(waitSeconds) * 1000) QTest::qWait(500);
            qInfo().noquote() << "运行日志片段:" << launcher.logExcerpt().left(300);
        }
        const auto command = launcher.commandLine();
        qInfo().noquote() << "命令行版本参数:"
                          << command.section(QStringLiteral(" --version "), 1).section(' ', 0, 0);
        qInfo().noquote() << "启动日志:" << launcher.logPath();
        launcher.stop();
        if (qEnvironmentVariableIsSet("LAUNCHER_REAL_EXPECT_RUNNING"))
            QCOMPARE(reached, LaunchPhase::Running);
        else if (reached == LaunchPhase::Preparing)
            qInfo().noquote() << "启动没有在 120 秒内给出运行或失败信号。";
    }
};

int main(int argc, char **argv)
{
    static QTemporaryDir userHome;
    // 假 Java 通过环境变量找到捕获目录。
    qputenv("HOME", userHome.path().toUtf8());
    qputenv("XDG_DATA_HOME", (userHome.path() + "/share").toUtf8());
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    ImportZipTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_importzip.moc"
