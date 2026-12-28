#include "importcontroller.h"
#include "import.h"
#include "instances.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QMutex>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

namespace {

void putFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("sample file could not be written");
}

QByteArray contents(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QMap<QString, qint64> treeSizes(const QString &root)
{
    QMap<QString, qint64> sizes;
    QDirIterator it(root, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        sizes.insert(it.filePath(), it.fileInfo().size());
    }
    return sizes;
}

QByteArray storedZip(const QList<QPair<QByteArray, QByteArray>> &entries)
{
    QByteArray bodies;
    QByteArray directory;
    auto put16 = [](QByteArray &out, quint16 value) {
        for (int index = 0; index < 2; ++index) out.append(char((value >> (8 * index)) & 0xff));
    };
    auto put32 = [](QByteArray &out, quint32 value) {
        for (int index = 0; index < 4; ++index) out.append(char((value >> (8 * index)) & 0xff));
    };
    for (const auto &entry : entries) {
        const quint32 offset = quint32(bodies.size());
        put32(bodies, 0x04034b50);
        put16(bodies, 20);
        put16(bodies, 0);
        put16(bodies, 0);
        put16(bodies, 0);
        put16(bodies, 0);
        put32(bodies, 0);
        put32(bodies, quint32(entry.second.size()));
        put32(bodies, quint32(entry.second.size()));
        put16(bodies, quint16(entry.first.size()));
        put16(bodies, 0);
        bodies += entry.first;
        bodies += entry.second;
        put32(directory, 0x02014b50);
        put16(directory, 20);
        put16(directory, 20);
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0);
        put32(directory, 0);
        put32(directory, quint32(entry.second.size()));
        put32(directory, quint32(entry.second.size()));
        put16(directory, quint16(entry.first.size()));
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0);
        put32(directory, 0);
        put32(directory, offset);
        directory += entry.first;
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

// 描述声明的下载地址：客户端、依赖库、资源索引、日志配置与资源对象（沿用 tst_importzip 夹具）。
const QString clientUrl = "https://launcher.mojang.com/v1/objects/aa/client.jar";
const QString libraryUrl = "https://libraries.minecraft.net/core.jar";
const QString indexUrl = "https://launchermeta.mojang.com/v1/packages/5.json";
const QString logUrl = "https://launcher.mojang.com/v1/objects/bb/client-1.12.xml";
const QString assetUrl =
    "https://resources.download.minecraft.net/a9/a9993e364706816aba3e25717850c26c9cd0d89d";

const QByteArray sourcedIndexJson =
    R"({"objects":{"a.ogg":{"hash":"a9993e364706816aba3e25717850c26c9cd0d89d","size":3}}})";

QString sha1Hex(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

// 只提供版本描述、但描述里带齐地址与校验值：导入按声明的地址准备全部文件。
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
                                                   {"sha1", sha1Hex("abc")},
                                                   {"url", clientUrl}}}});
    root.insert("logging",
                QJsonObject{{"client",
                             QJsonObject{
                                 {"argument", "-Dlog4j.configurationFile=${path}"},
                                 {"file", QJsonObject{{"id", "client-1.12.xml"},
                                                      {"size", 3},
                                                      {"sha1", sha1Hex("cfg")},
                                                      {"url", logUrl}}}}}});
    root.insert("assetIndex", QJsonObject{{"id", "5"},
                                          {"size", sourcedIndexJson.size()},
                                          {"sha1", sha1Hex(sourcedIndexJson)},
                                          {"url", indexUrl}});
    root.insert("libraries",
                QJsonArray{QJsonObject{
                    {"name", "org.example:core:1.0"},
                    {"downloads",
                     QJsonObject{{"artifact", QJsonObject{{"path", "core.jar"},
                                                          {"size", 3},
                                                          {"sha1", sha1Hex("lib")},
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
                if (error) *error = QString("没有录制的元数据 %1").arg(url.toString());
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
                if (error) *error = QString("没有录制的文件 %1").arg(url.toString());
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

// 测试夹具：真实的本地游戏目录（版本、依赖库、资源、存档、模组、配置）与假 Java。
class Fixture {
public:
    QTemporaryDir temp;
    QString game = temp.filePath("game");
    QString version = game + "/versions/1.20.1";
    QString java = temp.filePath("jdk") + "/bin/java";
    QString instancesFile = temp.filePath("instances.json");
    QString instancesRoot = temp.filePath("instances");
    QString managedRoot = instancesRoot + "/.games";

    Fixture()
    {
        putFile(version + "/1.20.1.json", QByteArray(R"({"id":"1.20.1","mainClass":"net.minecraft.client.main.Main",)"
            R"("arguments":{"game":["--version","--username","${auth_player_name}",)"
            R"("--gameDir","${game_directory}","--uuid","${auth_uuid}",)"
            R"("--accessToken","${auth_access_token}","--userType","${user_type}",)"
            R"("--xuid","${auth_xuid}","--clientId","${clientid}"],"jvm":["-cp"]},)"
            R"("javaVersion":{"majorVersion":17},"downloads":{"client":{"size":3}},)"
            R"("libraries":[{"downloads":{"artifact":{"path":"core.jar","size":3}}}],)"
            R"("assetIndex":{"id":"5"}})"));
        putFile(version + "/1.20.1.jar", "abc");
        putFile(game + "/libraries/core.jar", "lib");
        putFile(game + "/assets/indexes/5.json", QByteArray(R"({"objects":{"a.ogg":{"hash":"a9993e364706816aba3e25717850c26c9cd0d89d","size":3}}})"));
        putFile(game + "/assets/objects/a9/a9993e364706816aba3e25717850c26c9cd0d89d", "abc");
        putFile(game + "/saves/world/level.dat", "level");
        putFile(game + "/mods/先装.jar", "first-mod");
        putFile(game + "/mods/后装.jar", "second-mod");
        putFile(game + "/config/options.txt", "fov=90");
        putFile(game + "/config/键位.txt", "keys");
        putFile(java, "#!/bin/sh\nexit 0\n");
        QFile::setPermissions(java, QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    }

    static void makeVersion(const QString &directory, const QString &id)
    {
        const QJsonObject root{
            {"id", id},
            {"type", "release"},
            {"mainClass", "net.minecraft.client.main.Main"},
            {"arguments", QJsonObject{
                {"game", QJsonArray{"--version", "--username", "${auth_player_name}",
                                    "--gameDir", "${game_directory}"}},
                {"jvm", QJsonArray{"-cp"}}}},
            {"javaVersion", QJsonObject{{"majorVersion", 17}}},
            {"downloads", QJsonObject{{"client", QJsonObject{{"size", 3}}}}},
            {"libraries", QJsonArray{QJsonObject{
                {"downloads", QJsonObject{{"artifact", QJsonObject{
                    {"path", "core.jar"}, {"size", 3}}}}}}}},
            {"assetIndex", QJsonObject{{"id", "5"}}},
        };
        putFile(directory + "/" + id + ".json", QJsonDocument(root).toJson());
        putFile(directory + "/" + id + ".jar", "abc");
    }

    // 完整实验版 ZIP：描述、客户端、依赖库、资源索引与日志配置都在包内。
    QString completeZip(const QString &id)
    {
        const auto path = temp.filePath(id + ".zip");
        const auto descriptor = QByteArray(R"({"id":"ID","type":"snapshot","mainClass":"net.minecraft.client.main.Main",)"
            R"("arguments":{"jvm":["-Djava.library.path=${natives_directory}","-cp","${classpath}"],)"
            R"("game":["--username","${auth_player_name}","--version","${version_name}",)"
            R"("--gameDir","${game_directory}","--assetsDir","${assets_root}","--assetIndex","${assets_index_name}"]},)"
            R"("javaVersion":{"majorVersion":17},"downloads":{"client":{"size":3}},)"
            R"("logging":{"client":{"argument":"-Dlog4j.configurationFile=${path}","file":{"id":"client-1.12.xml","size":3}}},)"
            R"("assetIndex":{"id":"5","size":62},)"
            R"("libraries":[{"name":"org.example:core:1.0","downloads":{"artifact":{"path":"core.jar","size":3}}}]})").replace("ID", id.toUtf8());
        const QByteArray index = R"({"objects":{"a.ogg":{"hash":"a9993e364706816aba3e25717850c26c9cd0d89d","size":3}}})";
        putFile(path, storedZip({
            {(id + '/' + id + ".json").toUtf8(), descriptor},
            {(id + '/' + id + ".jar").toUtf8(), "abc"},
            {QByteArray("libraries/core.jar"), "lib"},
            {QByteArray("assets/indexes/5.json"), index},
            {QByteArray("assets/log_configs/client-1.12.xml"), "cfg"},
        }));
        return path;
    }
};

} // namespace

class ImportControllerTests : public QObject {
    Q_OBJECT

private slots:
    // 目录来源：预览可复制的项与大小、按勾选只复制子集、不移动/改动原件。
    void directoryPreviewImportSubsetAndNoMove()
    {
        Fixture fixture;
        const auto before = treeSizes(fixture.game);
        ImportControllerOptions options;
        options.instancesFile = fixture.instancesFile;
        options.instancesRoot = fixture.instancesRoot;
        options.javaExecutable = fixture.java;
        options.readOnboardingJava = false;
        ImportController controller(options);
        QStringList importedIds;
        controller.setOnImported([&importedIds](const QString &id) { importedIds << id; });
        QSignalSpy importedSpy(&controller, &ImportController::instanceImported);
        QVERIFY(!controller.canImport());
        QVERIFY(!controller.preview());
        QVERIFY2(controller.problemsText().contains("请选择"), qPrintable(controller.problemsText()));

        controller.setSourcePath(fixture.game);
        QVERIFY(controller.preview());
        QVERIFY(controller.previewReady());
        // 来源是包含 versions 的游戏目录：按游戏目录识别，目标版本是 sources/versions 下的版本。
        QCOMPARE(controller.previewKind(), QString("game"));
        QCOMPARE(controller.previewVersion(), QString("1.20.1"));
        QCOMPARE(controller.versions().size(), 1);
        QCOMPARE(controller.copyCount(), 5);
        QVERIFY(controller.reuseCount() >= 4);
        QCOMPARE(controller.selectedItems().size(), 5);
        QVERIFY(controller.selectedItems().contains("mods/先装.jar"));
        // 存档按顶层条目复制（saves/world 整个目录作为一项）。
        QVERIFY(controller.selectedItems().contains("saves/world"));
        QVERIFY(controller.summary().contains("可复制 5 项"));
        QVERIFY(controller.summary().contains("只读复用"));
        QCOMPARE(controller.problemsText(), QString("文件齐备，可启动。"));
        QCOMPARE(controller.problemsLevel(), 1);
        QVERIFY(controller.canImport());
        QVERIFY(controller.statusText().contains("已识别 1 个版本"));
        QVERIFY(!controller.items().isEmpty());

        // 取消勾选一个模组：只复制选定的内容。
        controller.setItemSelected("mods/后装.jar", false);
        QCOMPARE(controller.selectedItems().size(), 4);
        QVERIFY(!controller.selectedItems().contains("mods/后装.jar"));
        QVERIFY(!controller.sourcePath().isEmpty());

        controller.setTargetName("导入实例");
        controller.startImport();
        QVERIFY(controller.importing());
        QTRY_VERIFY_WITH_TIMEOUT(!controller.importing(), 8000);
        QVERIFY(controller.imported());
        QVERIFY(!controller.canceled());
        QVERIFY(controller.error().isEmpty());
        QVERIFY2(controller.resultText().contains("已导入实例 导入实例"), qPrintable(controller.resultText()));
        QVERIFY(controller.resultText().contains("原件保持原样"));
        QVERIFY(!controller.importedInstanceId().isEmpty());
        QCOMPARE(controller.importedInstanceName(), QString("导入实例"));
        QCOMPARE(importedIds.size(), 1);
        QCOMPARE(importedIds.first(), controller.importedInstanceId());
        QCOMPARE(importedSpy.count(), 1);
        QVERIFY(!controller.canImport());
        // 导入完成后再次 startImport 不会重复导入。
        controller.startImport();
        QTest::qWait(50);
        QCOMPARE(importedSpy.count(), 1);

        InstanceStore store(fixture.instancesFile, fixture.instancesRoot);
        QCOMPARE(store.instances().size(), 1);
        const auto created = store.instance(controller.importedInstanceId());
        QVERIFY(created.isValid());
        QCOMPARE(created.name, QString("导入实例"));
        QCOMPARE(created.versionDirectory, fixture.version);
        QVERIFY(QFileInfo(created.savesDirectory() + "/world/level.dat").isFile());
        QVERIFY(QFileInfo(created.modsDirectory() + "/先装.jar").isFile());
        QVERIFY(QFileInfo(created.configDirectory() + "/options.txt").isFile());
        QVERIFY(QFileInfo(created.configDirectory() + "/键位.txt").isFile());
        // 未勾选的模组不复制；只读内容复用原件，不复制进实例目录。
        QVERIFY(!QFileInfo::exists(created.modsDirectory() + "/后装.jar"));
        QVERIFY(!QFileInfo::exists(created.directory + "/assets"));
        QVERIFY(!QFileInfo::exists(created.directory + "/libraries"));
        QVERIFY(!QFileInfo::exists(created.directory + "/versions"));
        // 原件保持原样（不移动、不改写），来源文件仍可读。
        QCOMPARE(treeSizes(fixture.game), before);
        QCOMPARE(contents(fixture.game + "/mods/后装.jar"), QByteArray("second-mod"));
        QVERIFY(!QFileInfo::exists(fixture.instancesRoot + "/.import-staging"));
    }

    // 重复导入：同一来源再次导入建立另一个实例，已准备文件与原件保持原样。
    void duplicateImportKeepsPreparedAndOriginals()
    {
        Fixture fixture;
        const auto before = treeSizes(fixture.game);
        ImportControllerOptions options;
        options.instancesFile = fixture.instancesFile;
        options.instancesRoot = fixture.instancesRoot;
        options.javaExecutable = fixture.java;
        options.readOnboardingJava = false;
        ImportController controller(options);
        QSignalSpy importedSpy(&controller, &ImportController::instanceImported);
        controller.setSourcePath(fixture.game);
        QVERIFY(controller.preview());
        controller.setTargetName("第一份");
        controller.startImport();
        QTRY_VERIFY_WITH_TIMEOUT(controller.imported(), 8000);
        const auto firstId = controller.importedInstanceId();
        QVERIFY(!firstId.isEmpty());
        QCOMPARE(importedSpy.count(), 1);

        // 重新打开对话框并导入同一来源到新实例：重复导入成功，已有实例与原件不变。
        controller.reset();
        QVERIFY(!controller.previewReady());
        QVERIFY(!controller.imported());
        QVERIFY(controller.error().isEmpty());
        controller.setSourcePath(fixture.game);
        QVERIFY(controller.preview());
        controller.setTargetName("第二份");
        controller.startImport();
        QTRY_VERIFY_WITH_TIMEOUT(controller.imported() && !controller.importing(), 8000);
        QCOMPARE(importedSpy.count(), 2);
        const auto secondId = controller.importedInstanceId();
        QVERIFY(!secondId.isEmpty());
        QVERIFY(secondId != firstId);
        InstanceStore store(fixture.instancesFile, fixture.instancesRoot);
        QCOMPARE(store.instances().size(), 2);
        QVERIFY(store.instance(firstId).isValid());
        QVERIFY(store.instance(firstId).savesDirectory() != store.instance(secondId).savesDirectory());
        QVERIFY(QFileInfo(store.instance(firstId).savesDirectory() + "/world/level.dat").isFile());
        QCOMPARE(treeSizes(fixture.game), before);
    }

    // 复制途中取消：不产生半成品实例，临时内容清理，原件与已有实例保持原样。
    void cancelDuringCopyKeepsEverythingUntouched()
    {
        Fixture fixture;
        // 造出足够多的模组文件，让取消请求能在复制过程中生效。
        for (int index = 0; index < 240; ++index) {
            putFile(fixture.game + QString("/mods/模组-%1.jar").arg(index, 3, 10, QLatin1Char('0')),
                    QByteArray(32 * 1024, char('a' + index % 26)));
        }
        InstanceStore store(fixture.instancesFile, fixture.instancesRoot);
        const auto kept = store.create({fixture.version, "已有", fixture.java});
        QVERIFY(kept.isValid());
        const auto gameBefore = treeSizes(fixture.game);
        ImportControllerOptions options;
        options.instancesFile = fixture.instancesFile;
        options.instancesRoot = fixture.instancesRoot;
        options.javaExecutable = fixture.java;
        options.readOnboardingJava = false;
        ImportController controller(options);
        QStringList importedIds;
        controller.setOnImported([&importedIds](const QString &id) { importedIds << id; });
        controller.setSourcePath(fixture.game);
        QVERIFY(controller.preview());
        QVERIFY(controller.copyCount() > 240);
        controller.setTargetName("半途");
        // 开始导入后立刻请求取消（进度回调也会再次取消），复制在文件之间放弃并清理临时目录。
        bool cancelRequested = false;
        QTimer::singleShot(0, &controller, [&controller, &cancelRequested] {
            if (!cancelRequested) { cancelRequested = true; controller.cancelImport(); }
        });
        QObject::connect(&controller, &ImportController::progressChanged, &controller, [&controller, &cancelRequested] {
            if (!cancelRequested && controller.importing()) { cancelRequested = true; controller.cancelImport(); }
        });
        controller.startImport();
        QTRY_VERIFY_WITH_TIMEOUT(!controller.importing(), 15000);
        QVERIFY(controller.canceled());
        QVERIFY(!controller.imported());
        QVERIFY(!controller.error().isEmpty());
        QVERIFY2(controller.error().contains("取消"), qPrintable(controller.error()));
        QVERIFY(controller.resultText().isEmpty());
        QVERIFY(importedIds.isEmpty());
        QVERIFY(controller.canImport()); // 取消后可重新尝试
        store.load();
        QCOMPARE(store.instances().size(), 1);
        QCOMPARE(store.selected().id, kept.id);
        QCOMPARE(treeSizes(fixture.game), gameBefore);
        QVERIFY(!QFileInfo::exists(fixture.instancesRoot + "/半途"));
        QVERIFY(!QFileInfo::exists(fixture.instancesRoot + "/.import-staging"));
    }

    // 复制失败回滚：无法读取的条目导致中途失败，不创建半成品实例，已有实例与原件保持原样。
    void interruptedCopyRollsBack()
    {
        Fixture fixture;
        InstanceStore store(fixture.instancesFile, fixture.instancesRoot);
        const auto kept = store.create({fixture.version, "已有", fixture.java});
        QVERIFY(kept.isValid());
        const auto unreadable = fixture.game + "/mods/损坏.jar";
        putFile(unreadable, "mod");
        QFile::setPermissions(unreadable, QFileDevice::Permissions());
        {
            QFile probe(unreadable);
            if (probe.open(QIODevice::ReadOnly)) QSKIP("当前身份可以读取无权限文件，无法制造复制中断");
        }
        const auto gameBefore = treeSizes(fixture.game);
        ImportControllerOptions options;
        options.instancesFile = fixture.instancesFile;
        options.instancesRoot = fixture.instancesRoot;
        options.javaExecutable = fixture.java;
        options.readOnboardingJava = false;
        ImportController controller(options);
        controller.setSourcePath(fixture.game);
        QVERIFY(controller.preview());
        QVERIFY(controller.selectedItems().contains("mods/损坏.jar"));
        controller.setTargetName("中断");
        controller.startImport();
        QTRY_VERIFY_WITH_TIMEOUT(!controller.importing(), 10000);
        QVERIFY(!controller.imported());
        QVERIFY(!controller.canceled());
        QVERIFY2(controller.error().contains("导入失败"), qPrintable(controller.error()));
        QVERIFY2(controller.error().contains("损坏") || controller.error().contains("无法复制"),
                 qPrintable(controller.error()));
        store.load();
        QCOMPARE(store.instances().size(), 1);
        QCOMPARE(store.selected().id, kept.id);
        QVERIFY(!QFileInfo::exists(fixture.instancesRoot + "/中断"));
        QVERIFY(!QFileInfo::exists(fixture.instancesRoot + "/.import-staging"));
        QCOMPARE(treeSizes(fixture.game), gameBefore);
        // 失败后重新核对来源，问题列表更新；可再次尝试。
        QVERIFY(controller.previewReady());
    }

    // 实验版压缩包：预览摘要/可启动判断、导入后托管版本可启动；压缩包与已有实例保持原样。
    void zipPreviewAndImport()
    {
        Fixture fixture;
        const auto id = QString("1.20.1-exp");
        const auto archive = fixture.completeZip(id);
        const auto archiveBefore = contents(archive);
        ImportControllerOptions options;
        options.instancesFile = fixture.instancesFile;
        options.instancesRoot = fixture.instancesRoot;
        options.javaExecutable = fixture.java;
        options.readOnboardingJava = false;
        ImportController controller(options);
        QStringList importedIds;
        controller.setOnImported([&importedIds](const QString &id) { importedIds << id; });
        controller.setSourcePath(archive);
        QVERIFY(controller.preview());
        QVERIFY(controller.previewReady());
        QCOMPARE(controller.previewKind(), QString("zip"));
        QCOMPARE(controller.previewVersion(), id);
        QVERIFY2(controller.summary().contains(QString("实验版 ") + id), qPrintable(controller.summary()));
        QVERIFY2(controller.problemsText().contains("文件齐备") || controller.problemsText().contains("可启动"),
                 qPrintable(controller.problemsText()));
        QVERIFY(controller.canImport());
        QCOMPARE(controller.copyCount(), 0);
        controller.setTargetName("实验版实例");
        controller.startImport();
        QVERIFY(controller.importing());
        QTRY_VERIFY_WITH_TIMEOUT(!controller.importing(), 15000);
        QVERIFY2(controller.imported(), qPrintable(controller.error()));
        QVERIFY(controller.resultText().contains("已导入实验版实例 实验版实例"));
        QVERIFY(controller.resultText().contains("压缩包与已有实例保持原样"));
        QCOMPARE(importedIds.size(), 1);
        InstanceStore store(fixture.instancesFile, fixture.instancesRoot);
        QCOMPARE(store.instances().size(), 1);
        const auto created = store.instance(controller.importedInstanceId());
        QVERIFY(created.isValid());
        QCOMPARE(created.gameVersion, id);
        QVERIFY(created.versionDirectory.contains("/.games/" + id + "/"));
        QVERIFY(QFileInfo(created.versionDirectory + '/' + id + ".json").isFile());
        QVERIFY(QFileInfo(created.versionDirectory + '/' + id + ".jar").isFile());
        QVERIFY(QFileInfo(created.gameRoot + "/libraries/core.jar").isFile());
        QVERIFY(QFileInfo(created.gameRoot + "/assets/indexes/5.json").isFile());
        // 压缩包原件未被改动或移动。
        QVERIFY(QFileInfo::exists(archive));
        QCOMPARE(contents(archive), archiveBefore);
        // 托管的游戏文件在实例目录之外（共享只读），不复制进实例目录。
        QVERIFY(!QFileInfo::exists(created.directory + "/libraries"));
        QVERIFY(!QFileInfo::exists(created.directory + "/assets"));
    }

    // 来源不可读、Java 缺失与预览作废：说明原因、不可导入；改来源后旧预览作废。
    void previewErrorsAndJavaRequirement()
    {
        Fixture fixture;
        ImportControllerOptions options;
        options.instancesFile = fixture.instancesFile;
        options.instancesRoot = fixture.instancesRoot;
        options.javaExecutable = fixture.java;
        options.readOnboardingJava = false;
        ImportController controller(options);
        QVERIFY(controller.preview() == false);
        QVERIFY(!controller.previewReady());
        controller.setSourcePath(fixture.temp.filePath("不存在的目录"));
        QVERIFY(!controller.preview());
        QVERIFY(!controller.previewReady());
        QVERIFY2(controller.problemsText().contains("无法读取来源"), qPrintable(controller.problemsText()));
        QCOMPARE(controller.problemsLevel(), 2);
        QVERIFY(!controller.canImport());
        // 不可读来源直接开始导入：拒绝并说明先预览。
        controller.startImport();
        QVERIFY(controller.error().contains("预览"));

        // 缺少 Java：预览仍识别来源，但说明待处理且不能导入。
        controller.setSourcePath(fixture.game);
        QVERIFY(controller.preview());
        controller.setJavaExecutable("");
        QVERIFY(!controller.canImport());
        QVERIFY2(controller.problemsText().contains("Java"), qPrintable(controller.problemsText()));
        controller.startImport();
        QVERIFY2(controller.error().contains("Java"), qPrintable(controller.error()));
        controller.setJavaExecutable(fixture.java);
        QVERIFY(controller.canImport());

        // 来源改变后旧预览立即作废，避免按过期内容导入。
        controller.setSourcePath(fixture.version);
        QVERIFY(!controller.previewReady());
        QVERIFY(controller.items().isEmpty());
        QVERIFY(controller.summary().isEmpty());
        QVERIFY(controller.canImport() == false);
        QVERIFY(controller.selectedItems().isEmpty());
        // 直接指向版本文件夹也可以导入。
        QVERIFY(controller.preview());
        QCOMPARE(controller.previewKind(), QString("version"));
        QCOMPARE(controller.previewVersion(), QString("1.20.1"));
        QVERIFY(controller.canImport());
    }

    // Java 提供者：主程序注入 instances.effectiveJavaExecutable() 时优先使用；导入使用它。
    void javaProviderAndSetupSeam()
    {
        Fixture fixture;
        QString provided = fixture.java;
        ImportControllerOptions options;
        options.instancesFile = fixture.instancesFile;
        options.instancesRoot = fixture.instancesRoot;
        options.readOnboardingJava = false;
        ImportController controller(options);
        controller.setJavaExecutableProvider([&provided] { return provided; });
        controller.setSourcePath(fixture.game);
        QVERIFY(controller.preview());
        QVERIFY(controller.canImport());
        QVERIFY(!controller.effectiveJavaExecutable().isEmpty());
        // 提供者暂时给出不可用路径：不可导入；恢复后可导入。
        provided = fixture.temp.filePath("missing-java");
        controller.setSourcePath(fixture.game);
        QVERIFY(controller.preview());
        QVERIFY(!controller.canImport());
        provided = fixture.java;
        controller.setSourcePath(fixture.game);
        QVERIFY(controller.preview());
        QVERIFY(controller.canImport());
    }

    // 游戏目录里有多个版本：预览默认取排序靠前的版本，chooseVersion 切换后按选定版本导入。
    void chooseVersionSwitchesGameDirectoryVersion()
    {
        Fixture fixture;
        const auto older = fixture.game + "/versions/1.19.2";
        Fixture::makeVersion(older, "1.19.2");
        ImportControllerOptions options;
        options.instancesFile = fixture.instancesFile;
        options.instancesRoot = fixture.instancesRoot;
        options.javaExecutable = fixture.java;
        options.readOnboardingJava = false;
        ImportController controller(options);
        controller.setSourcePath(fixture.game);
        QVERIFY(controller.preview());
        QVERIFY(controller.previewReady());
        QCOMPARE(controller.previewKind(), QString("game"));
        QCOMPARE(controller.versions().size(), 2);
        QVERIFY(controller.versions().contains(fixture.version));
        QVERIFY(controller.versions().contains(older));
        // 默认选排序在前的 1.19.2；切换版本后预览与待复制内容随之更新。
        QCOMPARE(controller.problemsText(), QString("文件齐备，可启动。"));
        QCOMPARE(controller.previewVersion(), QString("1.19.2"));
        QCOMPARE(controller.selectedVersion(), older);
        QVERIFY(controller.selectedItems().contains("mods/先装.jar"));
        QVERIFY(controller.canImport());

        QVERIFY(controller.chooseVersion(fixture.version));
        QCOMPARE(controller.previewVersion(), QString("1.20.1"));
        QCOMPARE(controller.selectedVersion(), fixture.version);
        QCOMPARE(controller.problemsText(), QString("文件齐备，可启动。"));
        QVERIFY(controller.canImport());
        QVERIFY(controller.selectedItems().contains("mods/先装.jar"));
        QVERIFY(controller.selectedItems().contains("mods/后装.jar"));

        controller.setTargetName("切换版本");
        controller.startImport();
        QTRY_VERIFY_WITH_TIMEOUT(controller.imported() && !controller.importing(), 8000);
        QVERIFY2(controller.imported(), qPrintable(controller.error()));
        InstanceStore store(fixture.instancesFile, fixture.instancesRoot);
        QCOMPARE(store.instances().size(), 1);
        const auto created = store.instance(controller.importedInstanceId());
        QVERIFY(created.isValid());
        QCOMPARE(created.gameVersion, QString("1.20.1"));
        QCOMPARE(created.versionDirectory, fixture.version);
        QVERIFY(QFileInfo(created.savesDirectory() + "/world/level.dat").isFile());
        QVERIFY(QFileInfo(created.modsDirectory() + "/先装.jar").isFile());
        QVERIFY(QFileInfo(created.modsDirectory() + "/后装.jar").isFile());
    }

    // 只提供描述的实验版包：控制器按声明的地址准备缺失文件并建立可启动实例，压缩包原样保留。
    void descriptorOnlyZipPreparedThroughController()
    {
        Fixture fixture;
        const auto id = QString("1.20.1-exp-prepared");
        const auto archive = fixture.temp.filePath("只提供描述.zip");
        putFile(archive, storedZip({{(id + '/' + id + ".json").toUtf8(),
                                     sourcedExperimentalJson(id)}}));
        const auto archiveBefore = contents(archive);
        FakeSources sources;
        sources.metadata.insert(indexUrl, sourcedIndexJson);
        sources.files.insert(clientUrl, "abc");
        sources.files.insert(libraryUrl, "lib");
        sources.files.insert(logUrl, "cfg");
        sources.files.insert(assetUrl, "abc");

        ImportControllerOptions options;
        options.instancesFile = fixture.instancesFile;
        options.instancesRoot = fixture.instancesRoot;
        options.javaExecutable = fixture.java;
        options.readOnboardingJava = false;
        options.setup = sources.setup();
        ImportController controller(options);
        QSignalSpy importedSpy(&controller, &ImportController::instanceImported);
        controller.setSourcePath(archive);
        QVERIFY(controller.preview());
        QVERIFY(controller.previewReady());
        QCOMPARE(controller.previewKind(), QString("zip"));
        QCOMPARE(controller.previewVersion(), id);
        QVERIFY2(controller.problemsText().contains("准备"), qPrintable(controller.problemsText()));
        QVERIFY(controller.canImport());
        QCOMPARE(controller.copyCount(), 0);
        // 有下载实现时，缺失文件已进入「需准备」清单而不是待补项。
        QCOMPARE(controller.pendingCount(), 0);
        QVERIFY2(controller.summary().contains("需准备"), qPrintable(controller.summary()));

        controller.setTargetName("准备好");
        controller.startImport();
        QVERIFY(controller.importing());
        QTRY_VERIFY_WITH_TIMEOUT(!controller.importing(), 15000);
        QVERIFY2(controller.imported(), qPrintable(controller.error()));
        QCOMPARE(importedSpy.count(), 1);
        QVERIFY(controller.resultText().contains("已导入实验版实例 准备好"));
        InstanceStore store(fixture.instancesFile, fixture.instancesRoot);
        QCOMPARE(store.instances().size(), 1);
        const auto created = store.instance(controller.importedInstanceId());
        QVERIFY(created.isValid());
        QCOMPARE(created.gameVersion, id);
        QVERIFY2(created.versionDirectory.startsWith(fixture.managedRoot),
                 qPrintable(created.versionDirectory));
        // 托管隔离目录里按清单落盘：描述、客户端、依赖库、资源索引、资源对象与日志配置。
        QVERIFY(QFileInfo(created.versionDirectory + '/' + id + ".json").isFile());
        QCOMPARE(contents(created.versionDirectory + '/' + id + ".jar"), QByteArray("abc"));
        QCOMPARE(contents(created.gameRoot + "/libraries/core.jar"), QByteArray("lib"));
        QCOMPARE(contents(created.gameRoot + "/assets/indexes/5.json"), sourcedIndexJson);
        QCOMPARE(contents(created.gameRoot + "/assets/objects/a9/"
                          "a9993e364706816aba3e25717850c26c9cd0d89d"),
                 QByteArray("abc"));
        QCOMPARE(contents(created.gameRoot + "/assets/log_configs/client-1.12.xml"),
                 QByteArray("cfg"));
        QCOMPARE(contents(archive), archiveBefore);
        QVERIFY2(sources.requestedFiles.contains(clientUrl), "应请求声明的客户端地址");
        QVERIFY2(sources.requestedFiles.contains(libraryUrl), "应请求声明的依赖库地址");
        QVERIFY2(sources.requestedMetadata.contains(indexUrl), "应取声明的资源索引");
    }

    // 损坏的压缩包：预览直接失败并说明原因，不可导入，也不建立实例。
    void corruptZipRejectedByController()
    {
        Fixture fixture;
        ImportControllerOptions options;
        options.instancesFile = fixture.instancesFile;
        options.instancesRoot = fixture.instancesRoot;
        options.javaExecutable = fixture.java;
        options.readOnboardingJava = false;
        ImportController controller(options);
        const auto corrupt = fixture.temp.filePath("坏.zip");
        putFile(corrupt, "这不是压缩包");
        controller.setSourcePath(corrupt);
        QVERIFY(!controller.preview());
        QVERIFY(!controller.previewReady());
        QVERIFY2(controller.problemsText().contains("zip"), qPrintable(controller.problemsText()));
        QCOMPARE(controller.problemsLevel(), 2);
        QVERIFY(!controller.canImport());
        // 未成功预览时直接开始导入：拒绝并说明先预览。
        controller.startImport();
        QVERIFY2(controller.error().contains("预览"), qPrintable(controller.error()));
        QVERIFY(!controller.importing());
        QVERIFY(!controller.imported());
        InstanceStore store(fixture.instancesFile, fixture.instancesRoot);
        QCOMPARE(store.instances().size(), 0);
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    ImportControllerTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_importcontroller.moc"
