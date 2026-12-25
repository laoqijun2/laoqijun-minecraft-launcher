#include "modscontroller.h"

#include "appcontroller.h"
#include "downloadsupport.h"
#include "instances.h"
#include "moddeps.h"
#include "versionmeta.h"

#include <QGuiApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

namespace {

struct TempHome {
    QTemporaryDir dir;
    QByteArray oldHome;
    QByteArray oldXdg;
    bool hadHome = false;
    bool hadXdg = false;

    TempHome()
    {
        hadHome = qEnvironmentVariableIsSet("HOME");
        hadXdg = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        oldHome = qgetenv("HOME");
        oldXdg = qgetenv("XDG_DATA_HOME");
        qputenv("HOME", dir.path().toUtf8());
        qputenv("XDG_DATA_HOME", (dir.path() + "/share").toUtf8());
    }
    ~TempHome()
    {
        if (hadHome) qputenv("HOME", oldHome); else qunsetenv("HOME");
        if (hadXdg) qputenv("XDG_DATA_HOME", oldXdg); else qunsetenv("XDG_DATA_HOME");
    }
};

bool writeFile(const QString &path, const QByteArray &bytes, bool executable = false)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    if (file.write(bytes) != bytes.size()) return false;
    file.close();
    if (executable)
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                        | QFileDevice::ExeOwner);
    return true;
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

void put16(QByteArray &out, quint16 value)
{
    for (int index = 0; index < 2; ++index) out.append(char((value >> (8 * index)) & 0xff));
}

void put32(QByteArray &out, quint32 value)
{
    for (int index = 0; index < 4; ++index) out.append(char((value >> (8 * index)) & 0xff));
}

// 生成未压缩的小 JAR（含 fabric.mod.json）；读取路径与真实 ZIP 相同。
QByteArray buildJar(const QByteArray &metadata)
{
    const QByteArray name = "fabric.mod.json";
    const QByteArray content = metadata;
    QByteArray bodies;
    QByteArray directory;
    const quint32 localOffset = 0;
    put32(bodies, 0x04034b50);
    put16(bodies, 20);
    put16(bodies, 0);
    put16(bodies, 0);
    put16(bodies, 0);
    put16(bodies, 0);
    put32(bodies, 0);
    put32(bodies, quint32(content.size()));
    put32(bodies, quint32(content.size()));
    put16(bodies, quint16(name.size()));
    put16(bodies, 0);
    bodies += name;
    bodies += content;

    put32(directory, 0x02014b50);
    put16(directory, 20);
    put16(directory, 20);
    put16(directory, 0);
    put16(directory, 0);
    put16(directory, 0);
    put16(directory, 0);
    put32(directory, 0);
    put32(directory, quint32(content.size()));
    put32(directory, quint32(content.size()));
    put16(directory, quint16(name.size()));
    put16(directory, 0);
    put16(directory, 0);
    put16(directory, 0);
    put16(directory, 0);
    put32(directory, 0);
    put32(directory, localOffset);
    directory += name;

    QByteArray archive = bodies + directory;
    put32(archive, 0x06054b50);
    put16(archive, 0);
    put16(archive, 0);
    put16(archive, 1);
    put16(archive, 1);
    put32(archive, quint32(directory.size()));
    put32(archive, quint32(bodies.size()));
    put16(archive, 0);
    return archive;
}

QByteArray fabricApiJar()
{
    return buildJar(QByteArrayLiteral(
        R"({"schemaVersion":1,"id":"fabric-api","provides":["fabric"],"name":"Fabric API","version":"0.92.13+1.20.1","depends":{"fabricloader":">=0.16.10","java":">=17","minecraft":">=1.20 <1.20.2-"}})"));
}

QByteArray appleSkinJar()
{
    return buildJar(QByteArrayLiteral(
        R"({"schemaVersion":1,"id":"appleskin","name":"AppleSkin","version":"2.5.2+mc1.20.1","depends":{"fabricloader":">=0.14.21","fabric-api":"*"}})"));
}

QString sha1Of(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

QByteArray modrinthResponse(const QByteArray &apiJar)
{
    QJsonObject file;
    file.insert("id", "testfile");
    file.insert("filename", "fabric-api-0.92.13+1.20.1.jar");
    file.insert("url", "https://cdn.modrinth.com/data/P7dR8mSH/versions/testver/fabric-api-0.92.13+1.20.1.jar");
    file.insert("hashes", QJsonObject{{"sha1", sha1Of(apiJar)}});
    file.insert("size", apiJar.size());
    file.insert("primary", true);
    QJsonObject version;
    version.insert("project_id", "P7dR8mSH");
    version.insert("id", "testver");
    version.insert("version_number", "0.92.13+1.20.1");
    version.insert("status", "listed");
    version.insert("date_published", "2026-12-04T14:09:30Z");
    version.insert("loaders", QJsonArray{"fabric"});
    version.insert("game_versions", QJsonArray{"1.20.1"});
    version.insert("files", QJsonArray{file});
    return QJsonDocument(QJsonArray{version}).toJson(QJsonDocument::Compact);
}

// 可控的 Modrinth 取数/下载接缝：记录请求、模拟失败、模拟阻塞直到取消。
struct ModSource {
    QByteArray response;
    QByteArray downloadBody;
    mutable int apiRequests = 0;
    mutable int downloads = 0;
    bool failApi = false;
    bool failDownload = false;
    bool blockApi = false;
    bool blockDownload = false;

    ModDependencySetup setup(const QString &cache) const
    {
        ModDependencySetup result;
        result.fetch = [this](const QUrl &url, QByteArray *body, QString *error) {
            ++apiRequests;
            if (url.host() != "api.modrinth.com") {
                *error = "非官方 Modrinth 地址";
                return false;
            }
            if (failApi) {
                *error = "模拟查询失败";
                return false;
            }
            if (blockApi) {
                const auto cancel = currentMetadataCancel();
                for (int index = 0; index < 800; ++index) {
                    if (cancel && cancel->isCancelled()) {
                        *error = "已取消";
                        return false;
                    }
                    QThread::msleep(5);
                }
            }
            *body = response;
            return true;
        };
        result.download = [this](const QUrl &url, const DownloadResume &resume,
                                 DownloadResponse *downloadResponse, QString *error) {
            ++downloads;
            if (url.host() != "cdn.modrinth.com" || resume.offset != 0) {
                *error = "非官方 Modrinth CDN 地址";
                return false;
            }
            if (failDownload) {
                *error = "模拟下载失败";
                return false;
            }
            if (blockDownload) {
                for (int index = 0; index < 800; ++index) {
                    if (resume.cancel && resume.cancel->isCancelled()) {
                        downloadResponse->cancelled = true;
                        *error = "已取消";
                        return false;
                    }
                    QThread::msleep(5);
                }
            }
            downloadResponse->body = downloadBody;
            downloadResponse->partial = false;
            downloadResponse->validator = QByteArrayLiteral("etag-mods-test");
            downloadResponse->totalSize = downloadBody.size();
            return true;
        };
        result.cacheDirectory = cache;
        return result;
    }
};

struct Fixture {
    TempHome home;
    QString game = home.dir.filePath("游戏");
    QString baseVersion = game + "/versions/1.20.1";
    QString fabricVersion = game + "/versions/fabric-loader-0.20.1-1.20.1";
    QString javaRoot = home.dir.filePath("jdk17");
    QString javaExecutable = javaRoot + "/bin/java";
    QString cache = home.dir.filePath("modcache");
    QString applePath = home.dir.filePath("AppleSkin.jar");

    Fixture()
    {
        // 假 JDK：inspectJava 读取 release 的 JAVA_VERSION 与 bin/java。
        writeFile(javaRoot + "/release",
                  "JAVA_VERSION=\"17.0.21\"\nOS_ARCH=\"x86_64\"\n", false);
        writeFile(javaExecutable, "#!/bin/sh\nexit 0\n", true);
        writeFile(baseVersion + "/1.20.1.json", QByteArrayLiteral(
            R"({"id":"1.20.1","mainClass":"net.minecraft.client.main.Main","libraries":[]})"));
        writeFile(fabricVersion + "/fabric-loader-0.20.1-1.20.1.json", QByteArrayLiteral(
            R"({"id":"fabric-loader-0.20.1-1.20.1","inheritsFrom":"1.20.1","mainClass":"net.fabricmc.loader.impl.launch.knot.KnotClient","libraries":[{"name":"net.fabricmc:fabric-loader:0.20.1"}]})"));
    }

    GameInstance createInstance(const QString &name = "模组实例")
    {
        InstanceStore store;
        QString error;
        const auto created = store.create({fabricVersion, name, javaExecutable}, &error);
        if (!created.isValid()) qWarning("createInstance failed: %s", qPrintable(error));
        return created;
    }
};

QStringList jarNames(const QString &directory)
{
    return QDir(directory).entryList(QDir::Files | QDir::Hidden, QDir::Name);
}

QStringList visibleFiles(const QString &directory)
{
    return QDir(directory).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name);
}

QVariantMap previewItem(const ModsController &mods, const QString &id)
{
    const auto items = mods.previewItems();
    for (const auto &entry : items) {
        const auto map = entry.toMap();
        if (map.value("id").toString() == id) return map;
    }
    return {};
}

} // namespace

class ModsControllerTests : public QObject {
    Q_OBJECT

private slots:
    // 没有实例：空态、不能查询/补齐，给出可执行引导；不发起任何网络请求。
    void noInstancesShowsEmptyStateAndGuards()
    {
        Fixture fixture;
        ModSource source;
        ModsController mods(source.setup(fixture.cache));
        QCOMPARE(mods.hasInstances(), false);
        QCOMPARE(mods.instanceOptions().size(), 0);
        QCOMPARE(mods.currentInstanceId(), QString());
        QCOMPARE(mods.state(), QString("idle"));
        QCOMPARE(mods.canInstall(), false);
        QVERIFY(mods.installBlockedReason().contains("请先选择游戏实例"));
        QVERIFY(!mods.selectInstance("missing"));
        mods.query();
        QCOMPARE(mods.state(), QString("error"));
        QVERIFY(mods.errorText().contains("请先选择游戏实例"));
        QVERIFY(!mods.errorSuggestion().isEmpty());
        QVERIFY(mods.installBlockedReason().contains("请先选择游戏实例"));
        mods.start();
        QCOMPARE(mods.state(), QString("error"));
        mods.retry();
        QCOMPARE(mods.state(), QString("error"));
        QCOMPARE(source.apiRequests, 0);
        QCOMPARE(source.downloads, 0);
    }

    // 刷新实例列表并解析目标信息：mods 目录、版本目录、游戏版本、加载器、Java。
    void refreshDiscoversInstancesAndTargetInfo()
    {
        Fixture fixture;
        const auto first = fixture.createInstance("模组实例");
        QVERIFY(first.isValid());
        ModSource source;
        ModsController mods(source.setup(fixture.cache));
        QCOMPARE(mods.hasInstances(), true);
        QCOMPARE(mods.currentInstanceId(), first.id);
        QCOMPARE(mods.currentInstanceName(), QString("模组实例"));
        QCOMPARE(mods.modsDirectory(), first.modsDirectory());
        QCOMPARE(mods.versionDirectory(), fixture.fabricVersion);
        QCOMPARE(mods.gameVersion(), QString("1.20.1"));
        QVERIFY(mods.loaderName().contains("Fabric"));
        QVERIFY2(mods.javaText().contains("Java 17"), qPrintable(mods.javaText()));
        QVERIFY(mods.javaText().contains("17.0.21"));
        QSignalSpy instanceSpy(&mods, &ModsController::currentInstanceChanged);
        QSignalSpy stateSpy(&mods, &ModsController::stateChanged);

        // 实例选项包含名称、版本、加载器、Java 与选中状态。
        const auto options = mods.instanceOptions();
        QCOMPARE(options.size(), 1);
        const auto option = options.first().toMap();
        QCOMPARE(option.value("id").toString(), first.id);
        QCOMPARE(option.value("name").toString(), QString("模组实例"));
        QCOMPARE(option.value("gameVersion").toString(), QString("1.20.1"));
        QVERIFY(option.value("loaderName").toString().contains("Fabric"));
        QVERIFY(option.value("javaText").toString().contains("Java 17"));
        QCOMPARE(option.value("selected").toBool(), true);
        QVERIFY(option.value("label").toString().contains("模组实例"));

        // 新建第二个实例：refresh 保留仍存在的当前选择；切换后持久化到实例选择。
        const auto second = fixture.createInstance("第二个实例");
        QVERIFY(second.isValid());
        mods.refresh();
        QCOMPARE(mods.instanceOptions().size(), 2);
        QCOMPARE(mods.currentInstanceId(), first.id);
        QVERIFY(!mods.selectInstance("no-such-instance"));
        QVERIFY(mods.statusText().contains("没有找到"));
        QCOMPARE(mods.currentInstanceId(), first.id);
        QVERIFY(mods.selectInstance(second.id));
        QCOMPARE(mods.currentInstanceId(), second.id);
        QCOMPARE(mods.currentInstanceName(), QString("第二个实例"));
        QVERIFY(mods.statusText().contains("已选择实例 第二个实例"));
        QCOMPARE(InstanceStore().selected().id, second.id);
        QVERIFY(instanceSpy.count() >= 1);
        QVERIFY(stateSpy.count() >= 1);
        QCOMPARE(mods.state(), QString("idle"));

        // 删除当前实例后 refresh 回落到仍存在的实例。
        QVERIFY(InstanceStore().remove(second.id));
        mods.refresh();
        QCOMPARE(mods.instanceOptions().size(), 1);
        QCOMPARE(mods.currentInstanceId(), first.id);
    }

    // 模组文件选择：去重、规范化、移除、清空；改变选择会清空上一次预览。
    void modFileSelectionManagement()
    {
        Fixture fixture;
        fixture.createInstance();
        writeFile(fixture.applePath, appleSkinJar());
        ModSource source;
        source.response = modrinthResponse(fabricApiJar());
        ModsController mods(source.setup(fixture.cache));
        QSignalSpy filesSpy(&mods, &ModsController::modFilesChanged);
        QSignalSpy stateSpy(&mods, &ModsController::stateChanged);

        mods.setModFiles({fixture.applePath, fixture.applePath, "  "});
        QCOMPARE(mods.modFileCount(), 1);
        QCOMPARE(mods.modFiles().size(), 1);
        QCOMPARE(mods.modFiles().first().toMap().value("fileName").toString(), QString("AppleSkin.jar"));
        QCOMPARE(mods.modFiles().first().toMap().value("path").toString(),
                 QFileInfo(fixture.applePath).absoluteFilePath());
        QVERIFY(filesSpy.count() >= 1);

        // 选择后预览已过期，查询按钮）。
        QCOMPARE(mods.state(), QString("idle"));
        QCOMPARE(mods.canInstall(), false);
        QVERIFY(mods.installBlockedReason().contains("查询前置库"));

        mods.addModFile(fixture.applePath);
        QCOMPARE(mods.modFileCount(), 1);
        const QString secondPath = fixture.home.dir.filePath("Other.jar");
        mods.addModFile(secondPath);
        QCOMPARE(mods.modFileCount(), 2);
        mods.removeModFile(fixture.applePath);
        QCOMPARE(mods.modFileCount(), 1);
        QCOMPARE(mods.modFiles().first().toMap().value("fileName").toString(), QString("Other.jar"));
        mods.clearModFiles();
        QCOMPARE(mods.modFileCount(), 0);
        QCOMPARE(mods.state(), QString("idle"));
        QVERIFY(stateSpy.count() >= 1);
    }

    // 查询 → 预览（Fabric API 待下载；SHA1/大小/说明）→ 补齐 → 结果与写入文件。
    void previewAndInstallFlow()
    {
        Fixture fixture;
        const auto instance = fixture.createInstance();
        const auto apiJar = fabricApiJar();
        const auto appleJar = appleSkinJar();
        writeFile(fixture.applePath, appleJar);
        ModSource source;
        source.response = modrinthResponse(apiJar);
        source.downloadBody = apiJar;
        ModsController mods(source.setup(fixture.cache));
        QSignalSpy stateSpy(&mods, &ModsController::stateChanged);
        QSignalSpy resultSpy(&mods, &ModsController::resultChanged);
        mods.setModFiles({fixture.applePath});
        QCOMPARE(mods.state(), QString("idle"));

        mods.query();
        QCOMPARE(mods.state(), QString("querying"));
        QVERIFY(mods.busy());
        QVERIFY(mods.progressText().contains("查询"));
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "preview" && !mods.busy(), 8000);
        QCOMPARE(mods.busy(), false);
        QCOMPARE(mods.progressText(), QString());
        QCOMPARE(mods.canInstall(), true);
        QCOMPARE(mods.installBlockedReason(), QString());
        QVERIFY(mods.previewSummary().contains("待写入 1 个所选模组"));
        QVERIFY(mods.previewSummary().contains("需下载 1 个前置库"));
        QVERIFY(mods.previewSummary().contains("预计下载"));
        QVERIFY(mods.statusText().contains("预览完成"));
        QCOMPARE(mods.errorText(), QString());
        QVERIFY(!mods.previewText().isEmpty());
        QVERIFY(source.apiRequests >= 1);
        QCOMPARE(source.downloads, 0);  // 预览不下载前置库 JAR

        // 预览项：Fabric API 待下载、可安装、大小与说明来自官方元数据；环境项已满足。
        const auto apiItem = previewItem(mods, "fabric-api");
        QVERIFY2(!apiItem.isEmpty(), "预览缺少 fabric-api 项");
        QCOMPARE(apiItem.value("name").toString(), QString("Fabric API"));
        QCOMPARE(apiItem.value("role").toString(), QString("api"));
        QCOMPARE(apiItem.value("roleLabel").toString(), QString("前置库（API）"));
        QCOMPARE(apiItem.value("state").toString(), QString("missing"));
        QCOMPARE(apiItem.value("stateLabel").toString(), QString("待下载"));
        QCOMPARE(apiItem.value("version").toString(), QString("0.92.13+1.20.1"));
        QCOMPARE(apiItem.value("fileName").toString(), QString("fabric-api-0.92.13+1.20.1.jar"));
        QCOMPARE(apiItem.value("size").toLongLong(), qint64(apiJar.size()));
        QVERIFY(!apiItem.value("sizeText").toString().isEmpty());
        QCOMPARE(apiItem.value("installable").toBool(), true);
        QCOMPARE(apiItem.value("blocking").toBool(), false);
        QVERIFY(apiItem.value("source").toString().contains("Modrinth"));
        QVERIFY(!apiItem.value("note").toString().isEmpty());
        QVERIFY(!apiItem.value("requiredBy").toStringList().isEmpty());
        QCOMPARE(previewItem(mods, "fabricloader").value("state").toString(), QString("satisfied"));
        QCOMPARE(previewItem(mods, "minecraft").value("state").toString(), QString("satisfied"));
        QCOMPARE(previewItem(mods, "java").value("state").toString(), QString("satisfied"));
        // 预览不改动实例 mods 目录。
        QCOMPARE(jarNames(instance.modsDirectory()), QStringList());

        // 补齐到实例：异步、进入 installing，完成后写入两个文件（所选模组 + 下载的前置库）。
        mods.start();
        QCOMPARE(mods.state(), QString("installing"));
        QVERIFY(mods.busy());
        QVERIFY(mods.progressText().contains("写入实例 mods 目录"));
        QCOMPARE(mods.canInstall(), false);
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "done" && !mods.busy(), 8000);
        QCOMPARE(mods.busy(), false);
        QCOMPARE(mods.errorText(), QString());
        QCOMPARE(mods.addedCount(), 2);
        QCOMPARE(mods.downloadedCount(), 1);
        QCOMPARE(mods.reusedCount(), 0);
        QCOMPARE(mods.addedFiles(), (QStringList{"AppleSkin.jar", "fabric-api-0.92.13+1.20.1.jar"}));
        QVERIFY(mods.resultText().contains("已向实例 模组实例 写入 2 个文件"));
        QVERIFY(mods.resultText().contains("下载前置库 1 个"));
        QVERIFY(mods.resultText().contains("fabric-api-0.92.13+1.20.1.jar"));
        QVERIFY(mods.statusText().contains("已向实例"));
        const auto result = mods.installResult();
        QCOMPARE(result.value("ok").toBool(), true);
        QCOMPARE(result.value("added").toInt(), 2);
        QCOMPARE(result.value("downloaded").toInt(), 1);
        QCOMPARE(result.value("addedFiles").toStringList(),
                 (QStringList{"AppleSkin.jar", "fabric-api-0.92.13+1.20.1.jar"}));
        QCOMPARE(source.downloads, 1);
        QCOMPARE(jarNames(instance.modsDirectory()),
                 (QStringList{"AppleSkin.jar", "fabric-api-0.92.13+1.20.1.jar"}));
        QCOMPARE(readFile(instance.modsDirectory() + "/AppleSkin.jar"), appleJar);
        QCOMPARE(readFile(instance.modsDirectory() + "/fabric-api-0.92.13+1.20.1.jar"), apiJar);
        // 只写实例 mods 目录：共享版本目录保持不变。
        QCOMPARE(visibleFiles(fixture.fabricVersion), QStringList{"fabric-loader-0.20.1-1.20.1.json"});
        QVERIFY(stateSpy.count() >= 2);
        QVERIFY(resultSpy.count() >= 1);

        // 重新查询：全部就绪，无需写入（ready），不再提供补齐。
        mods.query();
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "ready" && !mods.busy(), 8000);
        QCOMPARE(mods.canInstall(), false);
        QVERIFY(mods.installBlockedReason().contains("已就绪"));
        QCOMPARE(previewItem(mods, "fabric-api").value("state").toString(), QString("satisfied"));
        QCOMPARE(source.downloads, 1);
        // ready 时 start() 不写入、不下载。
        mods.start();
        QCOMPARE(mods.state(), QString("ready"));
        QVERIFY(mods.statusText().contains("没有需要写入的文件"));
        QCOMPARE(source.downloads, 1);
        // 完成后重新查询：retry() 对 done/ready 重新查询，保持 ready。
        mods.retry();
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "ready" && !mods.busy(), 8000);
    }

    // 冲突：已有同名但内容不同的文件 → 预览列出冲突并阻止补齐；不覆盖旧文件、不下载。
    void conflictBlocksInstall()
    {
        Fixture fixture;
        const auto instance = fixture.createInstance();
        const auto apiJar = fabricApiJar();
        const auto appleJar = appleSkinJar();
        writeFile(fixture.applePath, appleJar);
        writeFile(instance.modsDirectory() + "/AppleSkin.jar", QByteArrayLiteral("旧模组内容"));
        const auto oldBytes = readFile(instance.modsDirectory() + "/AppleSkin.jar");
        ModSource source;
        source.response = modrinthResponse(apiJar);
        source.downloadBody = apiJar;
        ModsController mods(source.setup(fixture.cache));
        mods.setModFiles({fixture.applePath});
        mods.query();
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "preview" && !mods.busy(), 8000);
        QCOMPARE(mods.canInstall(), false);
        QVERIFY(mods.installBlockedReason().contains("待处理项"));
        QVERIFY(mods.statusText().contains("待处理项"));
        // 冲突在所选模组一侧：预览仍列出环境项，整体不可补齐。
        QVERIFY(!mods.previewItems().isEmpty());
        QCOMPARE(mods.previewItems().size(), 3);
        QCOMPARE(previewItem(mods, "fabricloader").value("state").toString(), QString("satisfied"));
        QCOMPARE(previewItem(mods, "minecraft").value("state").toString(), QString("satisfied"));

        mods.start();
        QCOMPARE(mods.state(), QString("error"));
        QVERIFY(mods.errorText().contains("待处理项"));
        QVERIFY(!mods.errorSuggestion().isEmpty());
        QCOMPARE(source.downloads, 0);
        QCOMPARE(readFile(instance.modsDirectory() + "/AppleSkin.jar"), oldBytes);
        QCOMPARE(jarNames(instance.modsDirectory()), QStringList{"AppleSkin.jar"});
    }

    // 查询失败：错误态 + 恢复建议；重试后成功。
    void queryFailureShowsErrorAndRetry()
    {
        Fixture fixture;
        fixture.createInstance();
        writeFile(fixture.applePath, appleSkinJar());
        ModSource source;
        source.response = modrinthResponse(fabricApiJar());
        source.downloadBody = fabricApiJar();
        source.failApi = true;
        ModsController mods(source.setup(fixture.cache));
        mods.setModFiles({fixture.applePath});
        mods.query();
        // Fabric API 查询失败会作为待处理项出现在预览里（不猜测来源），整体不可补齐；
        // 原因与恢复建议保留在条目说明与提示里，重试后恢复可补齐。
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "preview" && !mods.busy(), 8000);
        QCOMPARE(mods.canInstall(), false);
        QVERIFY(mods.installBlockedReason().contains("待处理项"));
        QVERIFY(mods.statusText().contains("待处理项"));
        QCOMPARE(mods.errorText(), QString());
        const auto apiItem = previewItem(mods, "fabric-api");
        QVERIFY(!apiItem.isEmpty());
        QCOMPARE(apiItem.value("blocking").toBool(), true);
        QCOMPARE(apiItem.value("installable").toBool(), false);
        QVERIFY(apiItem.value("state").toString() != "missing");
        QVERIFY2(apiItem.value("note").toString().contains("模拟查询失败"),
                 qPrintable(apiItem.value("note").toString()));
        QCOMPARE(previewItem(mods, "fabricloader").value("state").toString(), QString("satisfied"));
        QCOMPARE(source.downloads, 0);

        source.failApi = false;
        mods.retry();
        QCOMPARE(mods.state(), QString("querying"));
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "preview" && !mods.busy(), 8000);
        QCOMPARE(mods.errorText(), QString());
        QCOMPARE(mods.canInstall(), true);
        QVERIFY(source.apiRequests >= 2);
    }

    // 补齐失败：本次新增文件回滚、旧文件与实例保持原样；重试成功后写入。
    void installFailureRollsBackAndRetry()
    {
        Fixture fixture;
        const auto instance = fixture.createInstance();
        const auto apiJar = fabricApiJar();
        writeFile(fixture.applePath, appleSkinJar());
        ModSource source;
        source.response = modrinthResponse(apiJar);
        source.downloadBody = apiJar;
        source.failDownload = true;
        ModsController mods(source.setup(fixture.cache));
        mods.setModFiles({fixture.applePath});
        mods.query();
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "preview" && !mods.busy(), 8000);
        QCOMPARE(mods.canInstall(), true);

        mods.start();
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "error" && !mods.busy(), 8000);
        QVERIFY2(mods.errorText().contains("模拟下载失败"), qPrintable(mods.errorText()));
        QVERIFY(!mods.errorSuggestion().isEmpty());
        QVERIFY(mods.errorSuggestion().contains("重试"));
        QCOMPARE(mods.statusText(), QString("补齐到实例失败；本次新增的文件已回滚。"));
        QCOMPARE(mods.addedCount(), 0);
        QCOMPARE(mods.addedFiles(), QStringList());
        QVERIFY(mods.resultText().isEmpty());
        QCOMPARE(mods.canInstall(), false);
        QVERIFY(source.downloads >= 1);
        // 回滚：实例 mods 目录没有任何本次新增的文件。
        QCOMPARE(jarNames(instance.modsDirectory()), QStringList());
        QCOMPARE(visibleFiles(fixture.fabricVersion), QStringList{"fabric-loader-0.20.1-1.20.1.json"});

        // 重试：复用同一份预览，只重试补齐。
        source.failDownload = false;
        const int downloadsBefore = source.downloads;
        mods.retry();
        QCOMPARE(mods.state(), QString("installing"));
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "done" && !mods.busy(), 8000);
        QCOMPARE(mods.errorText(), QString());
        QCOMPARE(mods.addedCount(), 2);
        QCOMPARE(mods.downloadedCount(), 1);
        QCOMPARE(readFile(instance.modsDirectory() + "/AppleSkin.jar"), appleSkinJar());
        QCOMPARE(readFile(instance.modsDirectory() + "/fabric-api-0.92.13+1.20.1.jar"), apiJar);
        QVERIFY(source.downloads > downloadsBefore);
    }

    // 下载源锁定仅 BMCLAPI：不静默改用 Modrinth，Fabric API 列为受下载源限制并阻止补齐。
    void sourcePolicyLockedBmclBlocksModrinth()
    {
        Fixture fixture;
        fixture.createInstance();
        writeFile(fixture.applePath, appleSkinJar());
        ModSource source;
        source.response = modrinthResponse(fabricApiJar());
        source.downloadBody = fabricApiJar();
        ModsController mods(source.setup(fixture.cache));
        mods.setSourcePolicy(DownloadSourcePolicy::locked(DownloadSource::BmclApi));
        mods.setModFiles({fixture.applePath});
        mods.query();
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "preview" && !mods.busy(), 8000);
        QCOMPARE(mods.canInstall(), false);
        QVERIFY(mods.installBlockedReason().contains("待处理项"));
        const auto apiItem = previewItem(mods, "fabric-api");
        QCOMPARE(apiItem.value("state").toString(), QString("blocked"));
        QCOMPARE(apiItem.value("stateLabel").toString(), QString("受下载源限制"));
        QCOMPARE(apiItem.value("blocking").toBool(), true);
        QCOMPARE(apiItem.value("installable").toBool(), false);
        QVERIFY(!apiItem.value("note").toString().isEmpty());
        QCOMPARE(previewItem(mods, "fabricloader").value("state").toString(), QString("satisfied"));
        QCOMPARE(source.downloads, 0);

        mods.start();
        QCOMPARE(mods.state(), QString("error"));
        QVERIFY(mods.errorText().contains("待处理项"));
        QCOMPARE(source.downloads, 0);

        // 切换回自动：旧预览作废并提示重新查询；重新查询后可补齐。
        mods.setSourcePolicy(DownloadSourcePolicy::automatic(DownloadSource::Official));
        QCOMPARE(mods.state(), QString("idle"));
        QVERIFY(mods.statusText().contains("下载源已变更"));
        QCOMPARE(mods.previewItems().size(), 0);
        mods.query();
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "preview" && !mods.busy(), 8000);
        QCOMPARE(mods.canInstall(), true);
    }

    // 取消查询：在途取数被中止，结果被丢弃，实例保持不变；可重试。
    void cancelQueryAndRetry()
    {
        Fixture fixture;
        const auto instance = fixture.createInstance();
        writeFile(fixture.applePath, appleSkinJar());
        ModSource source;
        source.response = modrinthResponse(fabricApiJar());
        source.downloadBody = fabricApiJar();
        source.blockApi = true;
        AppController app(fixture.home.dir.filePath("quit.json"));
        ModsController mods(source.setup(fixture.cache), &app);
        mods.setModFiles({fixture.applePath});
        mods.query();
        QCOMPARE(mods.state(), QString("querying"));
        QTRY_VERIFY_WITH_TIMEOUT(source.apiRequests >= 1, 3000);
        QCOMPARE(app.activeTaskCount(), 1);
        QVERIFY(app.busySummary().contains("模组前置库"));

        mods.cancel();
        QCOMPARE(mods.state(), QString("cancelling"));
        QVERIFY(mods.busy());
        QVERIFY(mods.statusText().contains("正在取消"));
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "cancelled" && !mods.busy(), 5000);
        QCOMPARE(app.activeTaskCount(), 0);
        QCOMPARE(mods.errorText(), QString());
        QVERIFY(mods.previewItems().isEmpty());
        QVERIFY(mods.statusText().contains("已取消查询前置库"));
        QCOMPARE(jarNames(instance.modsDirectory()), QStringList());
        QCOMPARE(source.downloads, 0);
        // 取消后任务可重试：这次不再阻塞，查询成功进入预览。
        source.blockApi = false;
        mods.retry();
        QCOMPARE(mods.state(), QString("querying"));
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "preview" && !mods.busy(), 8000);
        QCOMPARE(mods.canInstall(), true);
        QCOMPARE(app.activeTaskCount(), 0);
    }

    // 取消补齐：下载被中止、不留下新增文件；可重试并完成。
    void cancelInstallAndRetry()
    {
        Fixture fixture;
        const auto instance = fixture.createInstance();
        const auto apiJar = fabricApiJar();
        writeFile(fixture.applePath, appleSkinJar());
        ModSource source;
        source.response = modrinthResponse(apiJar);
        source.downloadBody = apiJar;
        source.blockDownload = true;
        AppController app(fixture.home.dir.filePath("quit.json"));
        ModsController mods(source.setup(fixture.cache), &app);
        mods.setModFiles({fixture.applePath});
        mods.query();
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "preview" && !mods.busy(), 8000);
        QCOMPARE(mods.canInstall(), true);

        mods.start();
        QCOMPARE(mods.state(), QString("installing"));
        QTRY_VERIFY_WITH_TIMEOUT(source.downloads >= 1 && app.activeTaskCount() == 1, 3000);
        mods.cancel();
        QCOMPARE(mods.state(), QString("cancelling"));
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "cancelled" && !mods.busy(), 5000);
        QCOMPARE(app.activeTaskCount(), 0);
        QCOMPARE(mods.errorText(), QString());
        QCOMPARE(mods.addedCount(), 0);
        QVERIFY(mods.resultText().contains("已取消补齐"));
        QVERIFY(mods.resultText().contains("保持原样"));
        QCOMPARE(jarNames(instance.modsDirectory()), QStringList());
        // 预览仍保留：retry 走补齐而非重新查询。
        const int apiBefore = source.apiRequests;
        source.blockDownload = false;
        mods.retry();
        QCOMPARE(mods.state(), QString("installing"));
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "done" && !mods.busy(), 8000);
        QCOMPARE(source.apiRequests, apiBefore);
        QCOMPARE(mods.addedCount(), 2);
        QCOMPARE(jarNames(instance.modsDirectory()),
                 (QStringList{"AppleSkin.jar", "fabric-api-0.92.13+1.20.1.jar"}));
        QCOMPARE(app.activeTaskCount(), 0);
    }

    // 没有取数/下载接缝：预览失败不崩溃，提示切换下载源/检查配置；不联网。
    void missingFetchReportsErrorWithoutNetwork()
    {
        Fixture fixture;
        fixture.createInstance();
        writeFile(fixture.applePath, appleSkinJar());
        ModsController mods(ModDependencySetup{});
        mods.setModFiles({fixture.applePath});
        mods.query();
        QTRY_VERIFY_WITH_TIMEOUT(mods.state() == "preview" && !mods.busy(), 5000);
        QCOMPARE(mods.canInstall(), false);
        QVERIFY(mods.installBlockedReason().contains("待处理项"));
        const auto apiItem = previewItem(mods, "fabric-api");
        QVERIFY(!apiItem.isEmpty());
        QCOMPARE(apiItem.value("blocking").toBool(), true);
        QVERIFY2(apiItem.value("note").toString().contains("未配置"),
                 qPrintable(apiItem.value("note").toString()));
        // 不写入、不下载。
        mods.start();
        QCOMPARE(mods.state(), QString("error"));
        QVERIFY(mods.errorText().contains("待处理项"));
        QCOMPARE(mods.addedCount(), 0);
    }
};

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName("laoqijun");
    QCoreApplication::setApplicationName("tst_modscontroller");
    ModsControllerTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_modscontroller.moc"
