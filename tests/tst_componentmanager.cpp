#include "componentmanager.h"

#include "downloadcontroller.h"
#include "i18n.h"
#include "instances.h"
#include "versionmeta.h"

#include <QGuiApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

// tst_componentmanager：实例组件管理（信息/行能力/启用禁用/补丁/替换/回滚/本机版本/
// 冲突候选/安装会话/guard）。不访问真实游戏目录与外网：所有游戏文件都在 QTemporaryDir
// 中自行构造，安装器只使用假取数（不发起真实网络请求）。

namespace {

struct RestoreChineseLanguage {
    ~RestoreChineseLanguage()
    {
        QString ignored;
        i18n::selectLanguage(QStringLiteral("zh_CN"), &ignored);
    }
};

void writeBytes(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    QVERIFY2(file.open(QIODevice::WriteOnly), qPrintable(path));
    QCOMPARE(file.write(data), data.size());
    file.close();
}

QByteArray readBytes(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QString sha256Hex(const QByteArray &data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QString fixturesDir()
{
    static const QString anchor = QFINDTESTDATA("fixtures/optifine/downloads.html");
    return QFileInfo(QFileInfo(anchor).absolutePath()).absolutePath();
}

QByteArray fixtureFile(const QString &relative)
{
    return readBytes(fixturesDir() + QLatin1Char('/') + relative);
}

quint32 crc32Of(const QByteArray &data)
{
    quint32 crc = 0xFFFFFFFFu;
    for (const char raw : data) {
        crc ^= static_cast<unsigned char>(raw);
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc ^ 0xFFFFFFFFu;
}

void append16(QByteArray &out, quint32 value) { out.append(char(value & 0xff)); out.append(char((value >> 8) & 0xff)); }
void append32(QByteArray &out, quint32 value) { for (int i = 0; i < 4; ++i) out.append(char((value >> (8 * i)) & 0xff)); }

// 最小 JAR（store 方式 ZIP），仅用于补丁/替换导入；独立实现，不调用被测代码。
bool writeJar(const QString &path, const QList<QPair<QString, QByteArray>> &entries)
{
    QByteArray out;
    struct Central { quint32 offset = 0; quint32 crc = 0; quint32 size = 0; QByteArray name; };
    QList<Central> centrals;
    for (const auto &item : entries) {
        Central central;
        central.offset = quint32(out.size());
        central.name = item.first.toUtf8();
        central.size = quint32(item.second.size());
        central.crc = crc32Of(item.second);
        append32(out, 0x04034b50u);
        append16(out, 20);
        append16(out, 0x0800);
        append16(out, 0);
        append16(out, 0);
        append16(out, 0);
        append32(out, central.crc);
        append32(out, central.size);
        append32(out, central.size);
        append16(out, quint32(central.name.size()));
        append16(out, 0);
        out.append(central.name);
        out.append(item.second);
        centrals.append(central);
    }
    const quint32 cdOffset = quint32(out.size());
    for (const Central &central : centrals) {
        append32(out, 0x02014b50u);
        append16(out, 0x031E);
        append16(out, 20);
        append16(out, 0x0800);
        append16(out, 0);
        append16(out, 0);
        append16(out, 0);
        append32(out, central.crc);
        append32(out, central.size);
        append32(out, central.size);
        append16(out, quint32(central.name.size()));
        append16(out, 0);
        append16(out, 0);
        append16(out, 0);
        append16(out, 0);
        append32(out, 0100644u << 16);
        append32(out, central.offset);
        out.append(central.name);
    }
    const quint32 cdSize = quint32(out.size()) - cdOffset;
    append32(out, 0x06054b50u);
    append16(out, 0);
    append16(out, 0);
    append16(out, quint32(centrals.size()));
    append16(out, quint32(centrals.size()));
    append32(out, cdSize);
    append32(out, cdOffset);
    append16(out, 0);
    writeBytes(path, out);
    return true;
}

QString fileUrl(const QString &path)
{
    return QUrl::fromLocalFile(path).toString();
}

struct Env {
    QTemporaryDir temp;
    QString gameRoot;
    QString versions;
    QString instancesRoot;
    QString indexFile;
    QString javaPath;
    std::unique_ptr<InstanceStore> store;

    Env()
    {
        gameRoot = temp.filePath(QStringLiteral("game"));
        versions = gameRoot + QStringLiteral("/versions");
        instancesRoot = temp.filePath(QStringLiteral("instances"));
        indexFile = temp.filePath(QStringLiteral("instances.json"));
        QDir().mkpath(versions);
        QDir().mkpath(gameRoot + QStringLiteral("/libraries"));
        QDir().mkpath(gameRoot + QStringLiteral("/assets"));
        javaPath = temp.filePath(QStringLiteral("java"));
        writeBytes(javaPath, "#!/bin/sh\nexit 0\n");
        QFile::setPermissions(javaPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        store = std::make_unique<InstanceStore>(indexFile, instancesRoot);
    }

    QString writeProfile(const QString &id, const QJsonObject &profile = {})
    {
        const QString dir = versions + QLatin1Char('/') + id;
        QDir().mkpath(dir);
        QJsonObject object = profile;
        if (object.isEmpty()) {
            object.insert(QStringLiteral("id"), id);
            object.insert(QStringLiteral("type"), QStringLiteral("release"));
            object.insert(QStringLiteral("mainClass"), QStringLiteral("net.minecraft.client.main.Main"));
            object.insert(QStringLiteral("arguments"), QJsonObject{{QStringLiteral("game"), QJsonArray{}}, {QStringLiteral("jvm"), QJsonArray{}}});
            object.insert(QStringLiteral("libraries"), QJsonArray{});
        }
        writeBytes(dir + QLatin1Char('/') + id + QStringLiteral(".json"), QJsonDocument(object).toJson());
        return dir;
    }

    QString writeVanilla(const QString &id) { return writeProfile(id); }

    QString writeLoaderProfile(const QString &id, const QString &inherits, const QString &mainClass,
                               const QString &library, const QString &gameArgumentKey = {},
                               const QString &gameArgumentValue = {})
    {
        QJsonObject profile;
        profile.insert(QStringLiteral("id"), id);
        profile.insert(QStringLiteral("type"), QStringLiteral("release"));
        profile.insert(QStringLiteral("inheritsFrom"), inherits);
        profile.insert(QStringLiteral("mainClass"), mainClass);
        QJsonArray gameArguments;
        if (!gameArgumentKey.isEmpty()) {
            gameArguments.append(gameArgumentKey);
            gameArguments.append(gameArgumentValue);
        }
        profile.insert(QStringLiteral("arguments"), QJsonObject{{QStringLiteral("game"), gameArguments}, {QStringLiteral("jvm"), QJsonArray{}}});
        QJsonArray libraries;
        QStringList libs = library.split(QLatin1Char(';'));
        for (const auto &name : libs) {
            if (!name.isEmpty()) libraries.append(QJsonObject{{QStringLiteral("name"), name}});
        }
        profile.insert(QStringLiteral("libraries"), libraries);
        return writeProfile(id, profile);
    }

    QString forgeProfile(const QString &build)
    {
        return writeLoaderProfile(QStringLiteral("1.20.1-forge-") + build, QStringLiteral("1.20.1"),
                                  QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher"),
                                  QStringLiteral("net.minecraftforge:fmlloader:1.20.1-") + build,
                                  QStringLiteral("--fml.forgeVersion"), build);
    }

    QString neoForgeProfile(const QString &build)
    {
        return writeLoaderProfile(QStringLiteral("1.20.1-forge-") + build, QStringLiteral("1.20.1"),
                                  QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher"),
                                  QStringLiteral("net.neoforged:fmlloader:1.20.1-") + build,
                                  QStringLiteral("--fml.neoForgeVersion"), build);
    }

    QString fabricProfile(const QString &build)
    {
        return writeLoaderProfile(QStringLiteral("fabric-loader-") + build + QStringLiteral("-1.20.1"),
                                  QStringLiteral("1.20.1"),
                                  QStringLiteral("net.fabricmc.loader.impl.launch.knot.KnotClient"),
                                  QStringLiteral("net.fabricmc:fabric-loader:") + build + QStringLiteral(";net.fabricmc:intermediary:1.20.1"));
    }

    QString optiFineProfile(const QString &build)
    {
        return writeLoaderProfile(QStringLiteral("1.20.1-OptiFine_") + build, QStringLiteral("1.20.1"),
                                  QStringLiteral("net.minecraft.client.main.Main"), QString());
    }

    QString liteLoaderProfile(const QString &version)
    {
        return writeLoaderProfile(QStringLiteral("liteloader-") + version, QStringLiteral("1.12.2"),
                                  QStringLiteral("net.minecraft.launchwrapper.Launch"),
                                  QStringLiteral("com.mumfrey:liteloader:") + version);
    }

    GameInstance create(const QString &name, const QString &versionDirectory,
                        const components::Plan &plan = {})
    {
        InstanceRequest request;
        request.versionDirectory = versionDirectory;
        request.name = name;
        request.javaExecutable = javaPath;
        request.components = plan;
        QString error;
        const auto instance = store->create(request, &error);
        if (!instance.isValid()) qWarning() << "create failed:" << error;
        return instance;
    }
};

components::Plan planFor(const QString &versionDirectory, const QString &loader = {},
                         const QString &loaderVersion = {}, const QString &optiFine = {})
{
    components::Plan plan;
    plan.versionDirectory = versionDirectory;
    plan.loader = loader.isEmpty() ? QStringLiteral("none") : loader;
    plan.loaderVersion = loaderVersion;
    plan.optiFine = optiFine;
    return plan;
}

// 假取数：只应答显式登记过的 URL，其余一律失败（测试不触网）。
// 假取数由后台线程调用；状态用 shared_ptr 共享，测试对象先析构时后台读取也不会悬空。
// 可用 shared 注入延迟（模拟真实 DownloadController 的后台刷新）与慢速/失败下载。
class FakeNet {
public:
    struct Shared {
        mutable QMutex mutex;
        int jsonDelayMs = 0;        // 每次版本清单/版本描述/列表取数前的延迟
        int slowDownloadMs = 0;     // 前 slowDownloadTimes 次文件下载用慢速（可取消）
        int slowDownloadTimes = 0;
        bool failDownloads = false; // 文件下载一律失败
    };
    std::shared_ptr<QHash<QString, QByteArray>> bodies = std::make_shared<QHash<QString, QByteArray>>();
    std::shared_ptr<Shared> shared = std::make_shared<Shared>();
    CatalogFetch catalogFetch()
    {
        auto state = bodies;
        auto options = shared;
        return [state, options](const QUrl &url, QByteArray *body, QString *error) {
            int delay = 0;
            {
                QMutexLocker lock(&options->mutex);
                delay = options->jsonDelayMs;
            }
            if (delay > 0) QThread::msleep(static_cast<unsigned long>(delay));
            const auto it = state->constFind(url.toString());
            if (it == state->constEnd()) {
                if (error) *error = QStringLiteral("没有为 %1 准备测试数据").arg(url.toString());
                return false;
            }
            if (body) *body = it.value();
            return true;
        };
    }
    DownloadFetch downloadFetch()
    {
        auto state = bodies;
        auto options = shared;
        return [state, options](const QUrl &url, const DownloadResume &resume, DownloadResponse *response,
                                QString *error) {
            const QString key = url.toString();
            int slowLeft = 0;
            int slowMs = 0;
            bool fail = false;
            {
                QMutexLocker lock(&options->mutex);
                fail = options->failDownloads;
                slowLeft = options->slowDownloadTimes;
                slowMs = options->slowDownloadMs;
                if (slowLeft > 0) options->slowDownloadTimes = slowLeft - 1;
            }
            const auto it = state->constFind(key);
            if (fail || it == state->constEnd()) {
                if (error) *error = fail ? QStringLiteral("模拟下载失败")
                                         : QStringLiteral("没有为 %1 准备测试数据").arg(key);
                return false;
            }
            const QByteArray content = it.value();
            const qint64 offset = resume.offset;
            if (slowLeft > 0 && slowMs > 0 && content.size() > 0) {
                // 慢速下载：分步回报进度并响应取消；取消时返回已收到部分，供引擎保留断点。
                const int steps = 6;
                for (int step = 1; step <= steps; ++step) {
                    QThread::msleep(static_cast<unsigned long>(slowMs / steps));
                    const qint64 received = qint64(content.size() - offset) * step / steps;
                    bool abort = false;
                    if (resume.cancel && resume.cancel->isCancelled()) abort = true;
                    if (!abort && resume.onProgress && resume.onProgress(received)) abort = true;
                    if (abort) {
                        response->body = content.mid(offset, received);
                        response->partial = offset > 0;
                        response->validator = key.toUtf8();
                        response->totalSize = content.size();
                        response->cancelled = true;
                        if (error) *error = QStringLiteral("已取消");
                        return false;
                    }
                }
            }
            if (offset > 0) {
                if (offset >= content.size()) {
                    if (error) *error = QStringLiteral("HTTP 416");
                    return false;
                }
                response->body = content.mid(offset);
                response->partial = true;
            } else {
                response->body = content;
                response->partial = false;
            }
            response->validator = key.toUtf8();
            response->totalSize = content.size();
            return true;
        };
    }
};

} // namespace

QString cleanPath(const QString &path)
{
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

QVariantMap rowOf(const QVariantMap &info, const QString &key)
{
    const auto rows = info.value(QStringLiteral("rows")).toList();
    for (const auto &value : rows) {
        const auto row = value.toMap();
        if (row.value(QStringLiteral("key")).toString() == key) return row;
    }
    return {};
}

int alternativeIndex(const QVariantList &alternatives, const QString &needle)
{
    for (int i = 0; i < alternatives.size(); ++i) {
        if (alternatives.at(i).toMap().value(QStringLiteral("title")).toString().contains(needle)) return i;
    }
    return -1;
}

// 填充假网络：版本清单/版本描述 + Fabric/Quilt/Forge 目录 + OptiFine 下载页；其余 URL 失败。
void prepareNetwork(Env &env, FakeNet &net)
{
    const QString manifestUrl = QStringLiteral("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json");
    const QString releaseUrl = QStringLiteral("https://piston-meta.mojang.com/v1/packages/aaaa/1.20.1.json");
    const QString clientUrl = QStringLiteral("https://piston-meta.mojang.com/v1/packages/aaaa/client.jar");
    const QString indexUrl = QStringLiteral("https://piston-meta.mojang.com/v1/packages/aaaa/index.json");
    const QString logUrl = QStringLiteral("https://piston-meta.mojang.com/v1/packages/aaaa/logging.xml");
    const QByteArray client("fake-client");
    // 资源索引含一个可下载资源对象：成功安装需要索引非空且资源可校验。
    const QByteArray asset("fake-asset");
    const QString assetHash = QString::fromLatin1(QCryptographicHash::hash(asset, QCryptographicHash::Sha1).toHex());
    const QString assetUrl = QStringLiteral("https://resources.download.minecraft.net/") + assetHash.left(2)
        + QLatin1Char('/') + assetHash;
    const QByteArray index = QJsonDocument(QJsonObject{{QStringLiteral("objects"), QJsonObject{
        {QStringLiteral("test/a.txt"), QJsonObject{{QStringLiteral("hash"), assetHash}, {QStringLiteral("size"), asset.size()}}}}}}).toJson();
    const QByteArray logging("<log/>");
    auto entry = [](const QString &url, const QByteArray &data) {
        return QJsonObject{{QStringLiteral("sha1"), QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex())},
                           {QStringLiteral("size"), data.size()},
                           {QStringLiteral("url"), url}};
    };
    const QJsonObject versionJson{
        {QStringLiteral("id"), QStringLiteral("1.20.1")},
        {QStringLiteral("type"), QStringLiteral("release")},
        {QStringLiteral("mainClass"), QStringLiteral("net.minecraft.client.main.Main")},
        {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("game"), QJsonArray{}}, {QStringLiteral("jvm"), QJsonArray{}}}},
        {QStringLiteral("javaVersion"), QJsonObject{{QStringLiteral("majorVersion"), 17}, {QStringLiteral("component"), QStringLiteral("java-runtime-gamma")}}},
        {QStringLiteral("downloads"), QJsonObject{{QStringLiteral("client"), entry(clientUrl, client)}}},
        {QStringLiteral("libraries"), QJsonArray{}},
        {QStringLiteral("assetIndex"), QJsonObject{{QStringLiteral("id"), QStringLiteral("5")},
                                                    {QStringLiteral("sha1"), QString::fromLatin1(QCryptographicHash::hash(index, QCryptographicHash::Sha1).toHex())},
                                                    {QStringLiteral("size"), index.size()},
                                                    {QStringLiteral("url"), indexUrl}}},
        {QStringLiteral("logging"), QJsonObject{{QStringLiteral("client"), QJsonObject{{QStringLiteral("file"), QJsonObject{{QStringLiteral("id"), QStringLiteral("client-1.12.xml")},
                                                                                                         {QStringLiteral("sha1"), QString::fromLatin1(QCryptographicHash::hash(logging, QCryptographicHash::Sha1).toHex())},
                                                                                                         {QStringLiteral("size"), logging.size()},
                                                                                                         {QStringLiteral("url"), logUrl}}}}}}},
    };
    const QByteArray releaseBody = QJsonDocument(versionJson).toJson();
    const QJsonArray versions{QJsonObject{{QStringLiteral("id"), QStringLiteral("1.20.1")},
                                          {QStringLiteral("type"), QStringLiteral("release")},
                                          {QStringLiteral("url"), releaseUrl},
                                          {QStringLiteral("releaseTime"), QStringLiteral("2023-06-12T13:25:51+00:00")},
                                          {QStringLiteral("sha1"), QString::fromLatin1(QCryptographicHash::hash(releaseBody, QCryptographicHash::Sha1).toHex())}}};
    const QByteArray manifest = QJsonDocument(QJsonObject{
        {QStringLiteral("latest"), QJsonObject{{QStringLiteral("release"), QStringLiteral("1.20.1")}, {QStringLiteral("snapshot"), QString()}}},
        {QStringLiteral("versions"), versions}}).toJson();
    auto &b = *net.bodies;
    b.insert(manifestUrl, manifest);
    b.insert(releaseUrl, releaseBody);
    b.insert(clientUrl, client);
    b.insert(indexUrl, index);
    b.insert(logUrl, logging);
    b.insert(assetUrl, asset);

    const QString fabricList = QStringLiteral("https://meta.fabricmc.net/v2/versions/loader/1.20.1");
    const QString fabricSingle = fabricList + QStringLiteral("/0.20.1");
    b.insert(fabricList, fixtureFile(QStringLiteral("fabric/loader-list-1.20.1.json")));
    b.insert(fabricSingle, fixtureFile(QStringLiteral("fabric/loader-1.20.1-0.20.1.json")));
    b.insert(fabricSingle + QStringLiteral("/profile/json"), fixtureFile(QStringLiteral("fabric/profile-1.20.1-0.20.1.json")));
    b.insert(QStringLiteral("https://maven.fabricmc.net/net/fabricmc/intermediary/1.20.1/intermediary-1.20.1.jar.sha1"),
             fixtureFile(QStringLiteral("fabric/intermediary-1.20.1.jar.sha1")));
    b.insert(QStringLiteral("https://maven.fabricmc.net/net/fabricmc/fabric-loader/0.20.1/fabric-loader-0.20.1.jar.sha1"),
             fixtureFile(QStringLiteral("fabric/fabric-loader-0.20.1.jar.sha1")));
    b.insert(QStringLiteral("https://meta.quiltmc.org/v3/versions/loader/1.20.1"),
             fixtureFile(QStringLiteral("quilt/loader-list-1.20.1.json")));
    QByteArray forgeXml = fixtureFile(QStringLiteral("forge/maven-metadata.xml"));
    const QByteArray anchor = "      <version>1.20.1-47.4.0</version>";
    if (forgeXml.contains(anchor)) {
        QByteArray extra = anchor;
        extra += "\n      <version>1.20.1-47.2.18</version>\n      <version>1.20.1-47.0.35</version>";
        forgeXml.replace(anchor, extra);
    }
    b.insert(QStringLiteral("https://maven.minecraftforge.net/net/minecraftforge/forge/maven-metadata.xml"), forgeXml);
    b.insert(QStringLiteral("https://files.minecraftforge.net/net/minecraftforge/forge/promotions_slim.json"),
             fixtureFile(QStringLiteral("forge/promotions_slim.json")));
    b.insert(optiFineDownloadsUrl().toString(), fixtureFile(QStringLiteral("optifine/downloads.html")));
    Q_UNUSED(env);
}

std::unique_ptr<DownloadController> makeInstaller(Env &env, FakeNet &net, bool allowDownload = false)
{
    prepareNetwork(env, net);
    CatalogSetup catalog;
    catalog.fetch = net.catalogFetch();
    catalog.cache.directory = env.temp.filePath(QStringLiteral("cache"));
    QDir().mkpath(catalog.cache.directory);
    catalog.reuseRoot = env.gameRoot;
    catalog.source = DownloadSourcePolicy::automatic(DownloadSource::Official);
    InstallSetup install;
    install.fetch = catalog.fetch;
    if (allowDownload) {
        // 可成功安装的假安装器：有效 JDK 复用本机 Java，文件走假下载（不触网）。
        const QString jdk = env.temp.filePath(QStringLiteral("system-jdk"));
        writeBytes(jdk + QStringLiteral("/bin/java"), "#!/bin/sh\n");
        QFile::setPermissions(jdk + QStringLiteral("/bin/java"),
                              QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        writeBytes(jdk + QStringLiteral("/release"),
                   QStringLiteral("JAVA_VERSION=\"17.0.2\"\nOS_ARCH=\"%1\"\n")
                       .arg(mcmeta::nativeArchitecture())
                       .toUtf8());
        install.download = net.downloadFetch();
        net.bodies->insert(QStringLiteral("https://launchermeta.mojang.com/v1/products/java-runtime/"
                                          "2ec0cc96c44e5a76b9c8b7c39df7210883d12871/all.json"),
                           QByteArray("{}"));
        install.systemJava = jdk;
    } else {
        install.download = [](const QUrl &, const DownloadResume &, DownloadResponse *, QString *error) {
            if (error) *error = QStringLiteral("离线测试不下载文件");
            return false;
        };
        install.systemJava = env.javaPath;
    }
    install.source = catalog.source;
    install.gameRoot = env.gameRoot;
    install.javaRoot = env.temp.filePath(QStringLiteral("java-root"));
    auto controller = std::make_unique<DownloadController>();
    controller->setCatalogSetup(catalog);
    controller->setInstallSetup(install);
    return controller;
}

bool waitPrefilled(DownloadController &installer, const QString &version, bool needOptiFine)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 10000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (installer.catalogLoaded() && installer.selectedVersionId() == version
            && !installer.loadersLoading() && !installer.optiFineLoading()) {
            if (!needOptiFine || (installer.optiFineCatalog().loaded && !installer.optiFineBuilds().empty())) {
                QTest::qWait(40);
                return true;
            }
        }
        QTest::qWait(10);
    }
    return false;
}

class TestComponentManager : public QObject {
    Q_OBJECT

private slots:
    void infoShapeAndCapabilities();
    void loaderToggleRestoreAndRollback();
    void optiFineStandaloneToggle();
    void optiFineComboManagedMod();
    void patchesOrderToggleAndBootstrap();
    void replaceClientAndLwjgl();
    void localVersionAdopt();
    void conflictAlternativesAndChoose();
    void applyInstallReusesInstalledProfile();
    void guardAndSessionIsolation();
    void repairFailureDoesNotWriteHistory();
    void missingCoreFileCannotBeEnabled();
    void installResultManagedOptiFineMod();
    void repairAutoStartWaitsForRealSignalsAndReleases();
    void repairFailureReleasesSessionWithoutHistory();
    void repairCancelReleasesSession();
    void repairCancelDuringPrepareReleasesSession();
    void repairWithOpenPanelKeepsSessionUntilEndInstall();
    void repairRequiresExactComponentMatch();
    void standaloneConflictBoundToOwner();
    void cleanPreselectAfterForeignOptiFine();
    void languageSwitchRetranslatesStateWithoutBusinessChanges();
    void languageSwitchRetranslatesAlternativesWithoutResetting();
};

void TestComponentManager::infoShapeAndCapabilities()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    env.forgeProfile(QStringLiteral("47.4.0"));
    env.fabricProfile(QStringLiteral("0.20.1"));
    env.optiFineProfile(QStringLiteral("HD_U_I6"));
    const auto instance = env.create(QStringLiteral("原版实例"), vanilla);
    QVERIFY(instance.isValid());
    ComponentManager manager;
    manager.setStore(env.store.get());
    QVERIFY(!manager.busy());
    QVERIFY(manager.activeId().isEmpty());
    QVERIFY(manager.alternatives().isEmpty());

    const auto info = manager.info(instance.id);
    QCOMPARE(info.value(QStringLiteral("id")).toString(), instance.id);
    QCOMPARE(info.value(QStringLiteral("name")).toString(), QStringLiteral("原版实例"));
    QCOMPARE(info.value(QStringLiteral("minecraft")).toString(), QStringLiteral("1.20.1"));
    QCOMPARE(info.value(QStringLiteral("loader")).toString(), QStringLiteral("none"));
    QVERIFY(info.value(QStringLiteral("loaderVersion")).toString().isEmpty());
    QVERIFY(info.value(QStringLiteral("optiFine")).toString().isEmpty());
    QVERIFY(info.value(QStringLiteral("lwjgl")).toString().isEmpty());
    QVERIFY(!info.value(QStringLiteral("hasRollback")).toBool());
    QCOMPARE(cleanPath(info.value(QStringLiteral("versionDirectory")).toString()), cleanPath(vanilla));
    QCOMPARE(cleanPath(info.value(QStringLiteral("instanceDirectory")).toString()), cleanPath(instance.directory));
    QCOMPARE(cleanPath(info.value(QStringLiteral("librariesDirectory")).toString()), cleanPath(env.gameRoot + QStringLiteral("/libraries")));
    QVERIFY(info.value(QStringLiteral("lwjglChoices")).toList().isEmpty());

    QStringList keys;
    for (const auto &value : info.value(QStringLiteral("rows")).toList()) keys << value.toMap().value(QStringLiteral("key")).toString();
    QCOMPARE(keys, (QStringList{QStringLiteral("minecraft"), QStringLiteral("lwjgl"), QStringLiteral("loader"),
                               QStringLiteral("optifine"), QStringLiteral("replacement")}));

    // 基础项与必要 LWJGL：禁用/删除不可用，不能出现假按钮。
    const auto minecraftRow = rowOf(info, QStringLiteral("minecraft"));
    QVERIFY(minecraftRow.value(QStringLiteral("enabled")).toBool());
    QVERIFY(!minecraftRow.value(QStringLiteral("canToggle")).toBool());
    QVERIFY(!minecraftRow.value(QStringLiteral("canRemove")).toBool());
    QVERIFY(!minecraftRow.value(QStringLiteral("canMoveUp")).toBool());
    QVERIFY(!minecraftRow.value(QStringLiteral("canMoveDown")).toBool());
    const auto lwjglRow = rowOf(info, QStringLiteral("lwjgl"));
    QVERIFY(lwjglRow.value(QStringLiteral("enabled")).toBool());
    QVERIFY(!lwjglRow.value(QStringLiteral("canToggle")).toBool());
    QVERIFY(!lwjglRow.value(QStringLiteral("canRemove")).toBool());
    QVERIFY(!lwjglRow.value(QStringLiteral("canChange")).toBool());
    // 未安装的加载器/OptiFine：不能启用/移除，但可去安装面板选择。
    for (const auto &key : {QStringLiteral("loader"), QStringLiteral("optifine")}) {
        const auto row = rowOf(info, key);
        QCOMPARE(row.value(QStringLiteral("version")).toString(), QStringLiteral("未安装"));
        QVERIFY(!row.value(QStringLiteral("enabled")).toBool());
        QVERIFY(!row.value(QStringLiteral("canToggle")).toBool());
        QVERIFY(!row.value(QStringLiteral("canRemove")).toBool());
        QVERIFY(row.value(QStringLiteral("canChange")).toBool());
    }
    // 未设置的替换 JAR：可添加（canChange），不能启用/移除。
    const auto replacementRow = rowOf(info, QStringLiteral("replacement"));
    QVERIFY(!replacementRow.value(QStringLiteral("canToggle")).toBool());
    QVERIFY(!replacementRow.value(QStringLiteral("canRemove")).toBool());
    QVERIFY(replacementRow.value(QStringLiteral("canChange")).toBool());
    QVERIFY(replacementRow.value(QStringLiteral("version")).toString().contains(QStringLiteral("未设置")));

    // 本机同版本已装 profile（不含当前生效的目录）。
    const auto locals = info.value(QStringLiteral("localVersions")).toList();
    QCOMPARE(locals.size(), 3);
    QStringList localTitles;
    for (const auto &value : locals) {
        localTitles << value.toMap().value(QStringLiteral("title")).toString();
        QVERIFY(QFileInfo(value.toMap().value(QStringLiteral("path")).toString()).isDir());
    }
    QVERIFY2(localTitles.join(QStringLiteral("|")).contains(QStringLiteral("Forge 47.4.0")), qPrintable(localTitles.join(QStringLiteral("|"))));
    QVERIFY(localTitles.join(QStringLiteral("|")).contains(QStringLiteral("Fabric Loader 0.20.1")));
    QVERIFY(localTitles.join(QStringLiteral("|")).contains(QStringLiteral("OptiFine HD_U_I6")));
    QVERIFY(!localTitles.join(QStringLiteral("|")).contains(QStringLiteral("Minecraft 1.20.1|")));

    QVERIFY(manager.info(QStringLiteral("no-such-instance")).isEmpty());

    // 基础项拒绝禁用/删除/未知操作；失败时状态不变、无历史。
    QVERIFY(!manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("minecraft"), QString()));
    QVERIFY(!manager.error().isEmpty());
    QVERIFY(!manager.action(instance.id, QStringLiteral("remove"), QStringLiteral("minecraft"), QString()));
    QVERIFY(!manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("lwjgl"), QString()));
    QVERIFY(!manager.action(instance.id, QStringLiteral("remove"), QStringLiteral("lwjgl"), QString()));
    QVERIFY(!manager.action(instance.id, QStringLiteral("lwjgl"), QStringLiteral("lwjgl"), QStringLiteral("3.3.1")));
    QVERIFY(manager.error().contains(QStringLiteral("LWJGL")));
    QVERIFY(!manager.action(instance.id, QStringLiteral("no-such-op"), QString(), QString()));
    QVERIFY(!manager.info(instance.id).value(QStringLiteral("hasRollback")).toBool());
    QCOMPARE(cleanPath(manager.info(instance.id).value(QStringLiteral("versionDirectory")).toString()), cleanPath(vanilla));
    // 空的 LWJGL 值表示跟随版本：无变化成功。
    QVERIFY(manager.action(instance.id, QStringLiteral("lwjgl"), QStringLiteral("lwjgl"), QString()));
    QVERIFY(manager.error().isEmpty());

    // 没有安装器/没有打开安装会话时，安装相关入口说明原因且不写状态。
    QVERIFY(!manager.applyInstall(instance.id));
    QVERIFY(!manager.error().isEmpty());
    QVERIFY(!manager.beginInstall(instance.id));
    QVERIFY(!manager.error().isEmpty());
    QVERIFY(manager.activeId().isEmpty());
    QVERIFY(!manager.info(instance.id).value(QStringLiteral("hasRollback")).toBool());
    manager.endInstall(instance.id);
    QVERIFY(manager.activeId().isEmpty());

    // 打开目录：通过注入的打开器核对路径，不实际启动文件管理器；打开失败时报错。
    QStringList opened;
    manager.setUrlOpener([&opened](const QUrl &url) {
        opened << url.toLocalFile();
        return true;
    });
    QVERIFY2(manager.action(instance.id, QStringLiteral("openGame"), QString(), QString()), qPrintable(manager.error()));
    QCOMPARE(cleanPath(opened.last()), cleanPath(instance.directory));
    QVERIFY2(manager.action(instance.id, QStringLiteral("openLibraries"), QString(), QString()), qPrintable(manager.error()));
    QCOMPARE(cleanPath(opened.last()), cleanPath(env.gameRoot + QStringLiteral("/libraries")));
    manager.setUrlOpener([](const QUrl &) { return false; });
    QVERIFY(!manager.action(instance.id, QStringLiteral("openGame"), QString(), QString()));
    QVERIFY(!manager.error().isEmpty());
    QVERIFY(!manager.action(instance.id, QStringLiteral("openLibraries"), QString(), QString()));
    // reload 刷新只读：未知实例报错，已知实例成功。
    QVERIFY(!manager.action(QStringLiteral("no-such-instance"), QStringLiteral("reload"), QString(), QString()));
    QVERIFY(!manager.error().isEmpty());
    QVERIFY2(manager.action(instance.id, QStringLiteral("reload"), QString(), QString()), qPrintable(manager.error()));
}

void TestComponentManager::loaderToggleRestoreAndRollback()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto forge = env.forgeProfile(QStringLiteral("47.4.0"));
    const auto instance = env.create(QStringLiteral("Forge 实例"), forge, planFor(forge, QStringLiteral("forge"), QStringLiteral("47.4.0")));
    QVERIFY(instance.isValid());
    ComponentManager manager;
    manager.setStore(env.store.get());
    QSignalSpy changed(&manager, &ComponentManager::changed);

    auto info = manager.info(instance.id);
    QCOMPARE(info.value(QStringLiteral("loader")).toString(), QStringLiteral("forge"));
    QCOMPARE(info.value(QStringLiteral("loaderVersion")).toString(), QStringLiteral("47.4.0"));
    QCOMPARE(cleanPath(info.value(QStringLiteral("versionDirectory")).toString()), cleanPath(forge));
    auto row = rowOf(info, QStringLiteral("loader"));
    QVERIFY(row.value(QStringLiteral("enabled")).toBool());
    QVERIFY(row.value(QStringLiteral("canToggle")).toBool());
    QVERIFY(row.value(QStringLiteral("canRemove")).toBool());
    QVERIFY(row.value(QStringLiteral("version")).toString().contains(QStringLiteral("Forge 47.4.0")));
    QVERIFY(!info.value(QStringLiteral("hasRollback")).toBool());

    // 禁用加载器：保存原版/禁用槽，当前回到原版版本目录。
    QVERIFY2(manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("loader"), QString()), qPrintable(manager.error()));
    QCOMPARE(changed.count(), 1);
    QCOMPARE(changed.takeFirst().at(0).toString(), instance.id);
    GameInstance after = env.store->instance(instance.id);
    QCOMPARE(after.components.loader, QStringLiteral("none"));
    QVERIFY(after.components.loaderVersion.isEmpty());
    QCOMPARE(after.components.disabledLoader, QStringLiteral("forge"));
    QCOMPARE(after.components.disabledLoaderVersion, QStringLiteral("47.4.0"));
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(vanilla));
    QCOMPARE(cleanPath(after.components.versionDirectory), cleanPath(vanilla));
    QVERIFY(after.hasPreviousComponents);
    info = manager.info(instance.id);
    QVERIFY(info.value(QStringLiteral("hasRollback")).toBool());
    row = rowOf(info, QStringLiteral("loader"));
    QVERIFY(!row.value(QStringLiteral("enabled")).toBool());
    QVERIFY(row.value(QStringLiteral("canToggle")).toBool());
    QVERIFY(row.value(QStringLiteral("canRemove")).toBool());
    QVERIFY(row.value(QStringLiteral("version")).toString().contains(QStringLiteral("Forge 47.4.0")));
    QVERIFY(row.value(QStringLiteral("version")).toString().contains(QStringLiteral("已禁用")));

    // 重新启用：找回已安装的同版本加载器目录，不下载。
    QVERIFY2(manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("loader"), QString()), qPrintable(manager.error()));
    after = env.store->instance(instance.id);
    QCOMPARE(after.components.loader, QStringLiteral("forge"));
    QCOMPARE(after.components.loaderVersion, QStringLiteral("47.4.0"));
    QVERIFY(after.components.disabledLoader.isEmpty());
    QVERIFY(after.components.disabledLoaderVersion.isEmpty());
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(forge));
    QVERIFY(after.hasPreviousComponents);

    // 回滚一步：回到禁用状态；回滚后清空前态，第二次回滚失败且不改动。
    QVERIFY(manager.action(instance.id, QStringLiteral("rollback"), QString(), QString()));
    after = env.store->instance(instance.id);
    QCOMPARE(after.components.loader, QStringLiteral("none"));
    QCOMPARE(after.components.disabledLoader, QStringLiteral("forge"));
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(vanilla));
    QVERIFY(!after.hasPreviousComponents);
    QVERIFY(!manager.info(instance.id).value(QStringLiteral("hasRollback")).toBool());
    QVERIFY(!manager.action(instance.id, QStringLiteral("rollback"), QString(), QString()));
    QVERIFY(manager.error().contains(QStringLiteral("没有可撤销")));
    QCOMPARE(env.store->instance(instance.id).components.loader, QStringLiteral("none"));

    // 启用后移除：禁用槽一并清除，当前回到原版；回滚找回加载器。
    QVERIFY(manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("loader"), QString()));
    QVERIFY(manager.action(instance.id, QStringLiteral("remove"), QStringLiteral("loader"), QString()));
    after = env.store->instance(instance.id);
    QCOMPARE(after.components.loader, QStringLiteral("none"));
    QVERIFY(after.components.disabledLoader.isEmpty());
    QVERIFY(after.components.disabledLoaderVersion.isEmpty());
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(vanilla));
    QVERIFY(after.hasPreviousComponents);
    QVERIFY(manager.action(instance.id, QStringLiteral("rollback"), QString(), QString()));
    after = env.store->instance(instance.id);
    QCOMPARE(after.components.loader, QStringLiteral("forge"));
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(forge));
    QVERIFY(!after.hasPreviousComponents);

    // 没有可恢复的加载器时启用被拒绝（不下载、不写历史）。
    QVERIFY(manager.action(instance.id, QStringLiteral("remove"), QStringLiteral("loader"), QString()));
    QVERIFY(manager.info(instance.id).value(QStringLiteral("hasRollback")).toBool());
    QVERIFY(!manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("loader"), QString()));
    QVERIFY(manager.error().contains(QStringLiteral("没有可恢复")));
    const auto afterRefused = env.store->instance(instance.id);
    QCOMPARE(afterRefused.components.loader, QStringLiteral("none"));
    QVERIFY(afterRefused.hasPreviousComponents);
    QCOMPARE(afterRefused.previousComponents.loader, QStringLiteral("forge"));
    QVERIFY(QFileInfo::exists(env.versions + QStringLiteral("/1.20.1-forge-47.4.0/1.20.1-forge-47.4.0.json")));
}

void TestComponentManager::optiFineStandaloneToggle()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    env.forgeProfile(QStringLiteral("47.4.0"));
    const auto optiFine = env.optiFineProfile(QStringLiteral("HD_U_I6"));
    components::Plan plan = planFor(vanilla);
    plan.disabledOptiFine = QStringLiteral("HD_U_I6");
    const auto instance = env.create(QStringLiteral("OptiFine 实例"), vanilla, plan);
    QVERIFY(instance.isValid());
    ComponentManager manager;
    manager.setStore(env.store.get());

    auto info = manager.info(instance.id);
    auto row = rowOf(info, QStringLiteral("optifine"));
    QVERIFY(!row.value(QStringLiteral("enabled")).toBool());
    QVERIFY(row.value(QStringLiteral("canToggle")).toBool());
    QVERIFY(row.value(QStringLiteral("version")).toString().contains(QStringLiteral("HD_U_I6")));
    QVERIFY(row.value(QStringLiteral("version")).toString().contains(QStringLiteral("已禁用")));
    QCOMPARE(cleanPath(info.value(QStringLiteral("versionDirectory")).toString()), cleanPath(vanilla));

    // 启用：采用本机已安装的独立 OptiFine 版本目录（不下载、不加受管模组）。
    QVERIFY(manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("optifine"), QString()));
    GameInstance after = env.store->instance(instance.id);
    QCOMPARE(after.components.optiFine, QStringLiteral("HD_U_I6"));
    QCOMPARE(after.components.loader, QStringLiteral("none"));
    QVERIFY(after.components.disabledOptiFine.isEmpty());
    QVERIFY(after.components.optiFineMod.isEmpty());
    QVERIFY(after.components.optiFineHash.isEmpty());
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(optiFine));
    QCOMPARE(cleanPath(env.store->instance(instance.id).versionDirectory), cleanPath(optiFine));
    info = manager.info(instance.id);
    QCOMPARE(info.value(QStringLiteral("optiFine")).toString(), QStringLiteral("HD_U_I6"));
    QVERIFY(rowOf(info, QStringLiteral("optifine")).value(QStringLiteral("enabled")).toBool());
    QCOMPARE(cleanPath(info.value(QStringLiteral("versionDirectory")).toString()), cleanPath(optiFine));

    // 禁用：保留构建（禁用槽），当前回到原版目录。
    QVERIFY(manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("optifine"), QString()));
    after = env.store->instance(instance.id);
    QVERIFY(after.components.optiFine.isEmpty());
    QCOMPARE(after.components.disabledOptiFine, QStringLiteral("HD_U_I6"));
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(vanilla));
    QVERIFY(after.components.optiFineMod.isEmpty());

    // 移除：构建与禁用槽都清除，回到原版。
    QVERIFY(manager.action(instance.id, QStringLiteral("remove"), QStringLiteral("optifine"), QString()));
    after = env.store->instance(instance.id);
    QVERIFY(after.components.optiFine.isEmpty());
    QVERIFY(after.components.disabledOptiFine.isEmpty());
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(vanilla));
    info = manager.info(instance.id);
    row = rowOf(info, QStringLiteral("optifine"));
    QCOMPARE(row.value(QStringLiteral("version")).toString(), QStringLiteral("未安装"));
    QVERIFY(!row.value(QStringLiteral("canToggle")).toBool());
    QVERIFY(!row.value(QStringLiteral("canRemove")).toBool());
    QVERIFY(!manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("optifine"), QString()));
    QVERIFY(manager.error().contains(QStringLiteral("没有可恢复")));

    // 回滚：恢复为移除前的禁用状态（保留构建）。
    QVERIFY(manager.action(instance.id, QStringLiteral("rollback"), QString(), QString()));
    after = env.store->instance(instance.id);
    QVERIFY(after.components.optiFine.isEmpty());
    QCOMPARE(after.components.disabledOptiFine, QStringLiteral("HD_U_I6"));
    QVERIFY(!after.hasPreviousComponents);
}

void TestComponentManager::optiFineComboManagedMod()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto forge = env.forgeProfile(QStringLiteral("47.2.18"));
    env.optiFineProfile(QStringLiteral("HD_U_I6"));
    const auto instance = env.create(QStringLiteral("组合实例"), forge, planFor(forge, QStringLiteral("forge"), QStringLiteral("47.2.18")));
    QVERIFY(instance.isValid());
    const QString modName = QStringLiteral("OptiFine-1.20.1_HD_U_I6.jar");
    const QByteArray modBytes("OptiFine managed combo mod payload");
    const QString modHash = sha256Hex(modBytes);
    writeBytes(instance.directory + QStringLiteral("/.launcher/components/blobs/") + modHash + QStringLiteral(".jar"), modBytes);
    components::Plan combo = components::current(env.store->instance(instance.id));
    combo.optiFine = QStringLiteral("HD_U_I6");
    combo.optiFineMod = modName;
    combo.optiFineHash = modHash;
    QString storeError;
    QVERIFY2(env.store->applyComponents(instance.id, combo, &storeError), qPrintable(storeError));
    QCOMPARE(readBytes(instance.directory + QStringLiteral("/mods/") + modName), modBytes);

    ComponentManager manager;
    manager.setStore(env.store.get());
    const QString mods = instance.directory + QStringLiteral("/mods/");

    auto info = manager.info(instance.id);
    QCOMPARE(info.value(QStringLiteral("optiFine")).toString(), QStringLiteral("HD_U_I6"));
    QCOMPARE(info.value(QStringLiteral("loader")).toString(), QStringLiteral("forge"));
    QCOMPARE(cleanPath(info.value(QStringLiteral("versionDirectory")).toString()), cleanPath(forge));
    QVERIFY(rowOf(info, QStringLiteral("optifine")).value(QStringLiteral("enabled")).toBool());

    // 禁用 OptiFine（组合）：受管模组移入 .disabled，构建与受管记录保留；版本目录仍是加载器目录。
    QVERIFY(manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("optifine"), QString()));
    auto current = components::current(env.store->instance(instance.id));
    QVERIFY(current.optiFine.isEmpty());
    QCOMPARE(current.disabledOptiFine, QStringLiteral("HD_U_I6"));
    QCOMPARE(current.optiFineMod, modName);
    QCOMPARE(current.optiFineHash, modHash);
    QCOMPARE(current.loader, QStringLiteral("forge"));
    QCOMPARE(cleanPath(env.store->instance(instance.id).versionDirectory), cleanPath(forge));
    QVERIFY(!QFileInfo::exists(mods + modName));
    QCOMPARE(readBytes(mods + modName + QStringLiteral(".disabled")), modBytes);

    // 启用：从实例缓存恢复受管模组，仍不下载。
    QVERIFY(manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("optifine"), QString()));
    current = components::current(env.store->instance(instance.id));
    QCOMPARE(current.optiFine, QStringLiteral("HD_U_I6"));
    QVERIFY(current.disabledOptiFine.isEmpty());
    QCOMPARE(current.optiFineHash, modHash);
    QCOMPARE(readBytes(mods + modName), modBytes);
    QVERIFY(!QFileInfo::exists(mods + modName + QStringLiteral(".disabled")));

    // 移除：记录与受管模组（含禁用副本）清除，版本目录为加载器目录。
    QVERIFY(manager.action(instance.id, QStringLiteral("remove"), QStringLiteral("optifine"), QString()));
    current = components::current(env.store->instance(instance.id));
    QVERIFY(current.optiFine.isEmpty());
    QVERIFY(current.disabledOptiFine.isEmpty());
    QVERIFY(current.optiFineMod.isEmpty());
    QVERIFY(current.optiFineHash.isEmpty());
    QCOMPARE(current.loader, QStringLiteral("forge"));
    QVERIFY(!QFileInfo::exists(mods + modName));
    QVERIFY(!QFileInfo::exists(mods + modName + QStringLiteral(".disabled")));

    // 回滚：恢复受管模组与组合记录。
    QVERIFY(manager.action(instance.id, QStringLiteral("rollback"), QString(), QString()));
    current = components::current(env.store->instance(instance.id));
    QCOMPARE(current.optiFine, QStringLiteral("HD_U_I6"));
    QCOMPARE(current.optiFineHash, modHash);
    QCOMPARE(readBytes(mods + modName), modBytes);
    QVERIFY(!env.store->instance(instance.id).hasPreviousComponents);

    // 禁用加载器：依赖它的组合 OptiFine 一并禁用并保留构建与受管模组，当前回到原版。
    QVERIFY(manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("loader"), QString()));
    auto after = env.store->instance(instance.id);
    current = components::current(after);
    QCOMPARE(current.loader, QStringLiteral("none"));
    QVERIFY(current.loaderVersion.isEmpty());
    QCOMPARE(current.disabledLoader, QStringLiteral("forge"));
    QCOMPARE(current.disabledLoaderVersion, QStringLiteral("47.2.18"));
    QVERIFY(current.optiFine.isEmpty());
    QCOMPARE(current.disabledOptiFine, QStringLiteral("HD_U_I6"));
    QCOMPARE(current.optiFineMod, modName);
    QCOMPARE(current.optiFineHash, modHash);
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(vanilla));
    QVERIFY(!QFileInfo::exists(mods + modName));
    QCOMPARE(readBytes(mods + modName + QStringLiteral(".disabled")), modBytes);

    // 重新启用加载器：只恢复加载器，OptiFine 仍禁用。
    QVERIFY2(manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("loader"), QString()), qPrintable(manager.error()));
    after = env.store->instance(instance.id);
    current = components::current(after);
    QCOMPARE(current.loader, QStringLiteral("forge"));
    QCOMPARE(current.loaderVersion, QStringLiteral("47.2.18"));
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(forge));
    QVERIFY(current.optiFine.isEmpty());
    QCOMPARE(current.disabledOptiFine, QStringLiteral("HD_U_I6"));
    QVERIFY(!QFileInfo::exists(mods + modName));

    // 启用 OptiFine：组合恢复（使用缓存的受管模组）。
    QVERIFY(manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("optifine"), QString()));
    current = components::current(env.store->instance(instance.id));
    QCOMPARE(current.optiFine, QStringLiteral("HD_U_I6"));
    QVERIFY(current.disabledOptiFine.isEmpty());
    QCOMPARE(readBytes(mods + modName), modBytes);
    QVERIFY(!QFileInfo::exists(mods + modName + QStringLiteral(".disabled")));
}

void TestComponentManager::patchesOrderToggleAndBootstrap()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto forge = env.forgeProfile(QStringLiteral("47.4.0"));
    env.writeVanilla(QStringLiteral("1.12.2"));
    const auto lite = env.liteLoaderProfile(QStringLiteral("1.12.2"));
    const auto instance = env.create(QStringLiteral("补丁实例"), vanilla);
    QVERIFY(instance.isValid());
    const QString jarA = env.temp.filePath(QStringLiteral("patch-a.jar"));
    const QString jarB = env.temp.filePath(QStringLiteral("patch-b.jar"));
    const QString jarC = env.temp.filePath(QStringLiteral("patch-c.jar"));
    const QString jarReplace = env.temp.filePath(QStringLiteral("client-replace.jar"));
    const QString badJar = env.temp.filePath(QStringLiteral("not-a-jar.txt"));
    QVERIFY(writeJar(jarA, {{"patch/a.txt", QByteArray("A")}, {"META-INF/MANIFEST.MF", QByteArray("Manifest-Version: 1.0\r\n\r\n")}}));
    QVERIFY(writeJar(jarB, {{"patch/b.txt", QByteArray("B")}}));
    QVERIFY(writeJar(jarC, {{"patch/c.txt", QByteArray("C")}}));
    QVERIFY(writeJar(jarReplace, {{"net/minecraft/client/main/Main.class", QByteArray("fake")}}));
    writeBytes(badJar, "this is not a jar");

    ComponentManager manager;
    manager.setStore(env.store.get());
    QSignalSpy changed(&manager, &ComponentManager::changed);

    QVERIFY(manager.action(instance.id, QStringLiteral("patch"), QString(), fileUrl(jarA)));
    QVERIFY(manager.action(instance.id, QStringLiteral("patch"), QString(), fileUrl(jarB)));
    QVERIFY(manager.action(instance.id, QStringLiteral("patch"), QString(), fileUrl(jarC)));
    QCOMPARE(changed.count(), 3);
    auto info = manager.info(instance.id);
    QStringList keys;
    for (const auto &value : info.value(QStringLiteral("rows")).toList()) keys << value.toMap().value(QStringLiteral("key")).toString();
    QCOMPARE(keys.mid(keys.size() - 3), (QStringList{QStringLiteral("patch:0"), QStringLiteral("patch:1"), QStringLiteral("patch:2")}));
    auto row0 = rowOf(info, QStringLiteral("patch:0"));
    auto row1 = rowOf(info, QStringLiteral("patch:1"));
    auto row2 = rowOf(info, QStringLiteral("patch:2"));
    QVERIFY(row0.value(QStringLiteral("canToggle")).toBool());
    QVERIFY(row0.value(QStringLiteral("canRemove")).toBool());
    QVERIFY(!row0.value(QStringLiteral("canMoveUp")).toBool());
    QVERIFY(row0.value(QStringLiteral("canMoveDown")).toBool());
    QVERIFY(row1.value(QStringLiteral("canMoveUp")).toBool());
    QVERIFY(row1.value(QStringLiteral("canMoveDown")).toBool());
    QVERIFY(row2.value(QStringLiteral("canMoveUp")).toBool());
    QVERIFY(!row2.value(QStringLiteral("canMoveDown")).toBool());
    QCOMPARE(row0.value(QStringLiteral("name")).toString(), QStringLiteral("patch-a.jar"));
    QVERIFY(row0.value(QStringLiteral("enabled")).toBool());

    // 上下移：补丁顺序即覆盖顺序（后者优先）；越界移动被拒绝且不改动。
    QVERIFY(!manager.action(instance.id, QStringLiteral("up"), QStringLiteral("patch:0"), QString()));
    QVERIFY(manager.error().contains(QStringLiteral("最前")));
    QVERIFY(!manager.action(instance.id, QStringLiteral("down"), QStringLiteral("patch:2"), QString()));
    QVERIFY(manager.error().contains(QStringLiteral("最后")));
    QVERIFY(!manager.action(instance.id, QStringLiteral("up"), QStringLiteral("not-a-patch"), QString()));
    QVERIFY(manager.action(instance.id, QStringLiteral("down"), QStringLiteral("patch:0"), QString()));
    auto planNow = components::current(env.store->instance(instance.id));
    QCOMPARE(planNow.patches.size(), 3);
    QCOMPARE(planNow.patches.at(0).name, QStringLiteral("patch-b.jar"));
    QCOMPARE(planNow.patches.at(1).name, QStringLiteral("patch-a.jar"));
    QCOMPARE(planNow.patches.at(2).name, QStringLiteral("patch-c.jar"));
    QVERIFY(manager.action(instance.id, QStringLiteral("up"), QStringLiteral("patch:1"), QString()));
    planNow = components::current(env.store->instance(instance.id));
    QCOMPARE(planNow.patches.at(0).name, QStringLiteral("patch-a.jar"));
    QCOMPARE(planNow.patches.at(1).name, QStringLiteral("patch-b.jar"));

    // 禁用/启用补丁：禁用项保留但不参与运行。
    QVERIFY(manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("patch:1"), QString()));
    planNow = components::current(env.store->instance(instance.id));
    QVERIFY(!planNow.patches.at(1).enabled);
    info = manager.info(instance.id);
    QVERIFY(!rowOf(info, QStringLiteral("patch:1")).value(QStringLiteral("enabled")).toBool());
    QVERIFY(rowOf(info, QStringLiteral("patch:1")).value(QStringLiteral("canToggle")).toBool());
    QVERIFY(manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("patch:1"), QString()));
    planNow = components::current(env.store->instance(instance.id));
    QVERIFY(planNow.patches.at(1).enabled);

    // 重复导入与无效文件：拒绝且不改动状态/历史。
    const int changesBefore = changed.count();
    const bool hadRollback = env.store->instance(instance.id).hasPreviousComponents;
    QVERIFY(!manager.action(instance.id, QStringLiteral("patch"), QString(), fileUrl(jarA)));
    QVERIFY(manager.error().contains(QStringLiteral("已在列表")));
    QVERIFY(!manager.action(instance.id, QStringLiteral("patch"), QString(), fileUrl(badJar)));
    QVERIFY(!manager.error().isEmpty());
    QVERIFY(!manager.action(instance.id, QStringLiteral("patch"), QString(), QString()));
    QCOMPARE(changed.count(), changesBefore);
    QCOMPARE(env.store->instance(instance.id).hasPreviousComponents, hadRollback);
    QCOMPARE(components::current(env.store->instance(instance.id)).patches.size(), 3);

    // 移除补丁后回滚恢复。
    QVERIFY(manager.action(instance.id, QStringLiteral("remove"), QStringLiteral("patch:0"), QString()));
    planNow = components::current(env.store->instance(instance.id));
    QCOMPARE(planNow.patches.size(), 2);
    QCOMPARE(planNow.patches.at(0).name, QStringLiteral("patch-b.jar"));
    QVERIFY(manager.action(instance.id, QStringLiteral("rollback"), QString(), QString()));
    planNow = components::current(env.store->instance(instance.id));
    QCOMPARE(planNow.patches.size(), 3);
    QCOMPARE(planNow.patches.at(0).name, QStringLiteral("patch-a.jar"));
    QVERIFY(!env.store->instance(instance.id).hasPreviousComponents);

    // 已启用补丁的实例不能 adopt 到 BootstrapLauncher 的 Forge（补丁无法生效）：拒绝并保留现状。
    const auto forgeBefore = env.store->instance(instance.id);
    QVERIFY(!manager.action(instance.id, QStringLiteral("localVersion"), QString(), forge));
    QVERIFY(manager.error().contains(QStringLiteral("BootstrapLauncher")));
    QCOMPARE(cleanPath(env.store->instance(instance.id).versionDirectory), cleanPath(vanilla));
    QCOMPARE(env.store->instance(instance.id).components.loader, QStringLiteral("none"));
    QCOMPARE(env.store->instance(instance.id).hasPreviousComponents, forgeBefore.hasPreviousComponents);

    // Forge/NeoForge 实例上直接添加/替换被拒绝（不会出现无法生效的补丁）。
    const auto forgeInstance = env.create(QStringLiteral("Forge 补丁实例"), forge, planFor(forge, QStringLiteral("forge"), QStringLiteral("47.4.0")));
    QVERIFY(forgeInstance.isValid());
    QVERIFY(!manager.action(forgeInstance.id, QStringLiteral("patch"), QString(), fileUrl(jarA)));
    QVERIFY(manager.error().contains(QStringLiteral("BootstrapLauncher")));
    QVERIFY(!manager.action(forgeInstance.id, QStringLiteral("replace"), QString(), fileUrl(jarReplace)));
    QVERIFY(manager.error().contains(QStringLiteral("BootstrapLauncher")));
    QVERIFY(components::current(env.store->instance(forgeInstance.id)).patches.isEmpty());
    QVERIFY(components::current(env.store->instance(forgeInstance.id)).replacement.isEmpty());
    QVERIFY(!env.store->instance(forgeInstance.id).hasPreviousComponents);

    // LiteLoader（launchwrapper）客户端 JAR 在 classpath：补丁可以生效，允许添加。
    const auto liteInstance = env.create(QStringLiteral("LiteLoader 补丁实例"), lite, planFor(lite, QStringLiteral("liteloader"), QStringLiteral("1.12.2")));
    QVERIFY(liteInstance.isValid());
    QVERIFY2(manager.action(liteInstance.id, QStringLiteral("patch"), QString(), fileUrl(jarA)), qPrintable(manager.error()));
    QCOMPARE(components::current(env.store->instance(liteInstance.id)).patches.size(), 1);
}

void TestComponentManager::replaceClientAndLwjgl()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto instance = env.create(QStringLiteral("替换实例"), vanilla);
    QVERIFY(instance.isValid());
    const QString jarReplace = env.temp.filePath(QStringLiteral("client-replace.jar"));
    const QString badJar = env.temp.filePath(QStringLiteral("not-a-jar.jar"));
    QVERIFY(writeJar(jarReplace, {{"net/minecraft/client/main/Main.class", QByteArray("fake")}}));
    writeBytes(badJar, "definitely not a zip");
    const QString replaceHash = sha256Hex(readBytes(jarReplace));
    ComponentManager manager;
    manager.setStore(env.store.get());

    // 无效 JAR 被拒绝，不写状态、不写历史。
    QVERIFY(!manager.action(instance.id, QStringLiteral("replace"), QString(), fileUrl(badJar)));
    QVERIFY(!manager.error().isEmpty());
    QVERIFY(!env.store->instance(instance.id).hasPreviousComponents);
    QVERIFY(components::current(env.store->instance(instance.id)).replacement.isEmpty());

    // 设置替换 JAR：只记录实例缓存哈希与纯文件名。
    QVERIFY2(manager.action(instance.id, QStringLiteral("replace"), QString(), fileUrl(jarReplace)), qPrintable(manager.error()));
    auto current = components::current(env.store->instance(instance.id));
    QCOMPARE(current.replacement, replaceHash);
    QCOMPARE(current.replacementName, QStringLiteral("client-replace.jar"));
    QVERIFY(current.replacementEnabled);
    QVERIFY(QFileInfo(instance.directory + QStringLiteral("/.launcher/components/blobs/") + replaceHash + QStringLiteral(".jar")).isFile());
    auto info = manager.info(instance.id);
    auto row = rowOf(info, QStringLiteral("replacement"));
    QVERIFY(row.value(QStringLiteral("enabled")).toBool());
    QVERIFY(row.value(QStringLiteral("canToggle")).toBool());
    QVERIFY(row.value(QStringLiteral("canRemove")).toBool());
    QVERIFY2(row.value(QStringLiteral("version")).toString().contains(QStringLiteral("client-replace.jar")), qPrintable(row.value(QStringLiteral("version")).toString() + QStringLiteral("|") + manager.status()));

    // 相同文件重复替换：无变化成功、不新增历史。
    const bool hadRollback = env.store->instance(instance.id).hasPreviousComponents;
    QSignalSpy changed(&manager, &ComponentManager::changed);
    QVERIFY(manager.action(instance.id, QStringLiteral("replace"), QString(), fileUrl(jarReplace)));
    QCOMPARE(changed.count(), 0);
    QCOMPARE(env.store->instance(instance.id).hasPreviousComponents, hadRollback);

    // 禁用/启用替换；禁用项保留但不参与运行。
    QVERIFY(manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("replacement"), QString()));
    current = components::current(env.store->instance(instance.id));
    QVERIFY(!current.replacementEnabled);
    QCOMPARE(current.replacement, replaceHash);
    row = rowOf(manager.info(instance.id), QStringLiteral("replacement"));
    QVERIFY(!row.value(QStringLiteral("enabled")).toBool());
    QVERIFY(row.value(QStringLiteral("version")).toString().contains(QStringLiteral("已禁用")));
    QVERIFY(manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("replacement"), QString()));
    QVERIFY(components::current(env.store->instance(instance.id)).replacementEnabled);

    // 移除后回滚恢复。
    QVERIFY(manager.action(instance.id, QStringLiteral("remove"), QStringLiteral("replacement"), QString()));
    current = components::current(env.store->instance(instance.id));
    QVERIFY(current.replacement.isEmpty());
    QVERIFY(current.replacementName.isEmpty());
    QVERIFY(current.replacementEnabled);
    QVERIFY(!manager.action(instance.id, QStringLiteral("remove"), QStringLiteral("replacement"), QString()));
    QVERIFY(manager.error().contains(QStringLiteral("没有替换")));
    QVERIFY(manager.action(instance.id, QStringLiteral("rollback"), QString(), QString()));
    current = components::current(env.store->instance(instance.id));
    QCOMPARE(current.replacement, replaceHash);
    QVERIFY(current.replacementEnabled);

    // 没有任何可用 LWJGL 候选时，跨版本切换被拒绝并保留现状；空串（跟随版本）是无变化成功。
    const bool rollbackBefore = env.store->instance(instance.id).hasPreviousComponents;
    QVERIFY(!manager.action(instance.id, QStringLiteral("lwjgl"), QStringLiteral("lwjgl"), QStringLiteral("3.3.1")));
    QVERIFY(manager.error().contains(QStringLiteral("LWJGL")));
    QCOMPARE(components::current(env.store->instance(instance.id)).lwjgl, QString());
    QCOMPARE(env.store->instance(instance.id).hasPreviousComponents, rollbackBefore);
    QVERIFY(manager.action(instance.id, QStringLiteral("lwjgl"), QStringLiteral("lwjgl"), QString()));
    QVERIFY(manager.error().isEmpty());
}

void TestComponentManager::localVersionAdopt()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto forge = env.forgeProfile(QStringLiteral("47.4.0"));
    env.fabricProfile(QStringLiteral("0.20.1"));
    const auto optiFine = env.optiFineProfile(QStringLiteral("HD_U_I6"));
    env.writeVanilla(QStringLiteral("1.20.2"));
    const auto forgeCombo = env.forgeProfile(QStringLiteral("47.2.18"));
    const auto instance = env.create(QStringLiteral("本机版本实例"), vanilla);
    QVERIFY(instance.isValid());
    ComponentManager manager;
    manager.setStore(env.store.get());

    auto info = manager.info(instance.id);
    // 本机版本含同版本加载器/OptiFine profile 与本机已装的另一个游戏版本（1.20.2），不含当前生效目录。
    QCOMPARE(info.value(QStringLiteral("localVersions")).toList().size(), 5);

    // 采用已装 Forge profile：不下载、不新建实例。
    QVERIFY2(manager.action(instance.id, QStringLiteral("localVersion"), QString(), forge), qPrintable(manager.error()));
    auto after = env.store->instance(instance.id);
    QCOMPARE(after.components.loader, QStringLiteral("forge"));
    QCOMPARE(after.components.loaderVersion, QStringLiteral("47.4.0"));
    QCOMPARE(after.components.minecraft, QStringLiteral("1.20.1"));
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(forge));
    QCOMPARE(after.id, instance.id);
    QVERIFY(after.hasPreviousComponents);
    QCOMPARE(env.store->instances().size(), 1);
    info = manager.info(instance.id);
    QVERIFY(!info.value(QStringLiteral("localVersions")).toList().isEmpty());
    QVERIFY(!manager.info(instance.id).value(QStringLiteral("localVersions")).toList().contains(QVariantMap()));
    // 回滚回原版目录。
    QVERIFY(manager.action(instance.id, QStringLiteral("rollback"), QString(), QString()));
    QCOMPARE(cleanPath(env.store->instance(instance.id).versionDirectory), cleanPath(vanilla));
    QCOMPARE(env.store->instance(instance.id).components.loader, QStringLiteral("none"));

    // 采用独立 OptiFine profile：启用 OptiFine、不添加受管模组。
    QVERIFY2(manager.action(instance.id, QStringLiteral("localVersion"), QString(), optiFine), qPrintable(manager.error()));
    after = env.store->instance(instance.id);
    QCOMPARE(after.components.optiFine, QStringLiteral("HD_U_I6"));
    QCOMPARE(after.components.loader, QStringLiteral("none"));
    QVERIFY(after.components.optiFineMod.isEmpty());
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(optiFine));
    QVERIFY(manager.action(instance.id, QStringLiteral("rollback"), QString(), QString()));

    // 已是当前版本：无变化成功、不新增历史。
    QVERIFY(manager.action(instance.id, QStringLiteral("localVersion"), QString(), vanilla));
    QVERIFY(manager.status().contains(QStringLiteral("已在使用")));
    QVERIFY(!env.store->instance(instance.id).hasPreviousComponents);
    QCOMPARE(env.store->instances().size(), 1);

    // 采用本机已装的另一个游戏版本（1.20.2）：切换游戏版本；旧版本的 LWJGL 覆盖与禁用槽不沿用。
    QVERIFY2(manager.action(instance.id, QStringLiteral("localVersion"), QStringLiteral("minecraft"), env.versions + QStringLiteral("/1.20.2")), qPrintable(manager.error()));
    auto after202 = env.store->instance(instance.id);
    QCOMPARE(after202.components.minecraft, QStringLiteral("1.20.2"));
    QCOMPARE(after202.gameVersion, QStringLiteral("1.20.2"));
    QCOMPARE(cleanPath(after202.versionDirectory), cleanPath(env.versions + QStringLiteral("/1.20.2")));
    QCOMPARE(after202.components.loader, QStringLiteral("none"));
    QVERIFY(after202.components.disabledLoader.isEmpty());
    QVERIFY(after202.components.disabledLoaderVersion.isEmpty());
    QVERIFY(after202.components.disabledOptiFine.isEmpty());
    QVERIFY(after202.components.optiFine.isEmpty());
    QVERIFY(after202.hasPreviousComponents);
    QCOMPARE(cleanPath(manager.info(instance.id).value(QStringLiteral("versionDirectory")).toString()), cleanPath(env.versions + QStringLiteral("/1.20.2")));
    QVERIFY(manager.action(instance.id, QStringLiteral("rollback"), QString(), QString()));
    QCOMPARE(env.store->instance(instance.id).components.minecraft, QStringLiteral("1.20.1"));
    QCOMPARE(cleanPath(env.store->instance(instance.id).versionDirectory), cleanPath(vanilla));
    QVERIFY(!env.store->instance(instance.id).hasPreviousComponents);

    // 越界目录、未知目录：拒绝且保留现状。
    const QString outside = env.temp.filePath(QStringLiteral("outside-version"));
    QDir().mkpath(outside);
    QVERIFY(!manager.action(instance.id, QStringLiteral("localVersion"), QString(), outside));
    QVERIFY(manager.error().contains(QStringLiteral("versions")));
    QVERIFY(!manager.action(instance.id, QStringLiteral("localVersion"), QString(), env.temp.filePath(QStringLiteral("nope"))));
    QCOMPARE(cleanPath(env.store->instance(instance.id).versionDirectory), cleanPath(vanilla));
    QVERIFY(!env.store->instance(instance.id).hasPreviousComponents);

    // 组合实例改回原版 profile：加载器与组合 OptiFine 存入禁用槽与受管模组记录，模组移入 .disabled。
    const QString modName = QStringLiteral("OptiFine-1.20.1_HD_U_I6.jar");
    const QByteArray modBytes("combo mod bytes");
    const QString modHash = sha256Hex(modBytes);
    const auto comboInstance = env.create(QStringLiteral("组合切换实例"), forgeCombo,
                                          planFor(forgeCombo, QStringLiteral("forge"), QStringLiteral("47.2.18")));
    QVERIFY(comboInstance.isValid());
    writeBytes(comboInstance.directory + QStringLiteral("/.launcher/components/blobs/") + modHash + QStringLiteral(".jar"), modBytes);
    components::Plan combo = components::current(env.store->instance(comboInstance.id));
    combo.optiFine = QStringLiteral("HD_U_I6");
    combo.optiFineMod = modName;
    combo.optiFineHash = modHash;
    QString storeError;
    QVERIFY2(env.store->applyComponents(comboInstance.id, combo, &storeError), qPrintable(storeError));
    QVERIFY2(manager.action(comboInstance.id, QStringLiteral("localVersion"), QString(), vanilla), qPrintable(manager.error()));
    auto comboAfter = env.store->instance(comboInstance.id);
    auto comboPlan = components::current(comboAfter);
    QCOMPARE(comboPlan.loader, QStringLiteral("none"));
    QCOMPARE(comboPlan.disabledLoader, QStringLiteral("forge"));
    QCOMPARE(comboPlan.disabledLoaderVersion, QStringLiteral("47.2.18"));
    QVERIFY(comboPlan.optiFine.isEmpty());
    QCOMPARE(comboPlan.disabledOptiFine, QStringLiteral("HD_U_I6"));
    QCOMPARE(comboPlan.optiFineMod, modName);
    QCOMPARE(comboPlan.optiFineHash, modHash);
    QCOMPARE(cleanPath(comboAfter.versionDirectory), cleanPath(vanilla));
    QVERIFY(!QFileInfo::exists(comboInstance.directory + QStringLiteral("/mods/") + modName));
    QCOMPARE(readBytes(comboInstance.directory + QStringLiteral("/mods/") + modName + QStringLiteral(".disabled")), modBytes);
    // 找回原版/加载器目标：启用加载器，再启用 OptiFine，组合模组恢复。
    QVERIFY2(manager.action(comboInstance.id, QStringLiteral("toggle"), QStringLiteral("loader"), QString()), qPrintable(manager.error()));
    QCOMPARE(env.store->instance(comboInstance.id).components.loader, QStringLiteral("forge"));
    QCOMPARE(cleanPath(env.store->instance(comboInstance.id).versionDirectory), cleanPath(forgeCombo));
    QVERIFY2(manager.action(comboInstance.id, QStringLiteral("toggle"), QStringLiteral("optifine"), QString()), qPrintable(manager.error()));
    comboPlan = components::current(env.store->instance(comboInstance.id));
    QCOMPARE(comboPlan.optiFine, QStringLiteral("HD_U_I6"));
    QCOMPARE(readBytes(comboInstance.directory + QStringLiteral("/mods/") + modName), modBytes);
    QVERIFY(!QFileInfo::exists(comboInstance.directory + QStringLiteral("/mods/") + modName + QStringLiteral(".disabled")));
}

void TestComponentManager::conflictAlternativesAndChoose()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto fabric = env.fabricProfile(QStringLiteral("0.20.1"));
    env.forgeProfile(QStringLiteral("47.2.18"));
    env.forgeProfile(QStringLiteral("47.0.35"));
    env.neoForgeProfile(QStringLiteral("47.1.56"));
    const auto optiFine = env.optiFineProfile(QStringLiteral("HD_U_I6"));
    components::Plan fabricPlan = planFor(fabric, QStringLiteral("fabric"), QStringLiteral("0.20.1"));
    fabricPlan.disabledOptiFine = QStringLiteral("HD_U_I6");
    const auto instance = env.create(QStringLiteral("Fabric 实例"), fabric, fabricPlan);
    QVERIFY(instance.isValid());
    FakeNet net;
    auto installer = makeInstaller(env, net);
    ComponentManager manager;
    manager.setStore(env.store.get());
    manager.setInstaller(installer.get());
    QSignalSpy changed(&manager, &ComponentManager::changed);
    QSignalSpy alternativesSpy(&manager, &ComponentManager::alternativesChanged);

    QVERIFY(manager.beginInstall(instance.id));
    QCOMPARE(manager.activeId(), instance.id);
    QVERIFY2(waitPrefilled(*installer, QStringLiteral("1.20.1"), true), qPrintable(installer->loaderStatus()));
    QCOMPARE(installer->loaderSelection().kind, LoaderKind::Fabric);
    QCOMPARE(installer->loaderSelection().build, QStringLiteral("0.20.1"));
    QVERIFY(!installer->optiFineSelection().enabled);

    // 冲突：Fabric 与 OptiFine 没有发布方兼容依据。先说明原因，给出有依据备选，保留现状。
    QVERIFY(!manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("optifine"), QString()));
    const QString reason = manager.error();
    QVERIFY(!reason.isEmpty());
    QVERIFY2(reason.contains(QStringLiteral("没有")) || reason.contains(QStringLiteral("依据")), qPrintable(reason));
    const auto alternatives = manager.alternatives();
    QVERIFY2(alternatives.size() >= 4, qPrintable(QString::number(alternatives.size())));
    QVERIFY(alternativeIndex(alternatives, QStringLiteral("Forge 47.2.18")) >= 0);
    QVERIFY(alternativeIndex(alternatives, QStringLiteral("NeoForge 47.1.56")) >= 0);
    QVERIFY(alternativeIndex(alternatives, QStringLiteral("独立 OptiFine HD_U_I6")) >= 0);
    QVERIFY(alternativeIndex(alternatives, QStringLiteral("不使用 OptiFine")) >= 0);
    for (const auto &value : alternatives) {
        const auto alt = value.toMap();
        QVERIFY(!alt.value(QStringLiteral("title")).toString().isEmpty());
        QVERIFY(!alt.value(QStringLiteral("description")).toString().isEmpty());
    }
    auto storeNow = env.store->instance(instance.id);
    QCOMPARE(storeNow.components.loader, QStringLiteral("fabric"));
    QVERIFY(storeNow.components.optiFine.isEmpty());
    QCOMPARE(cleanPath(storeNow.versionDirectory), cleanPath(fabric));
    QVERIFY(!storeNow.hasPreviousComponents);
    QVERIFY(!changed.count());

    // offerAlternatives 对同一冲突再次给出候选（不写实例）。
    QVERIFY(manager.offerAlternatives(instance.id));
    QVERIFY(manager.alternatives().size() >= 4);
    QVERIFY(alternativesSpy.count() >= 1);
    QVERIFY(!manager.error().isEmpty());

    // 玩家确认“改成独立 OptiFine”：只调整安装选择，仍需显式 applyInstall；实例不变。
    const int standaloneIndex = alternativeIndex(manager.alternatives(), QStringLiteral("独立 OptiFine HD_U_I6"));
    QVERIFY(standaloneIndex >= 0);
    QVERIFY2(manager.chooseAlternative(instance.id, standaloneIndex), qPrintable(manager.error()));
    QVERIFY(manager.status().contains(QStringLiteral("请点击")));
    QVERIFY(installer->optiFineSelection().enabled);
    QCOMPARE(installer->optiFineSelection().build, QStringLiteral("HD_U_I6"));
    QCOMPARE(installer->loaderSelection().kind, LoaderKind::None);
    storeNow = env.store->instance(instance.id);
    QCOMPARE(storeNow.components.loader, QStringLiteral("fabric"));
    QVERIFY(storeNow.components.optiFine.isEmpty());
    QCOMPARE(cleanPath(storeNow.versionDirectory), cleanPath(fabric));
    QVERIFY(!storeNow.hasPreviousComponents);

    // 显式安装：同版本已装独立 OptiFine profile 直接复用（不下载），检查后切换。
    QVERIFY2(manager.applyInstall(instance.id), qPrintable(manager.error()));
    QVERIFY(!manager.busy());
    QVERIFY(!installer->installing());
    QVERIFY2(manager.error().isEmpty(), qPrintable(manager.error()));
    storeNow = env.store->instance(instance.id);
    QCOMPARE(storeNow.components.loader, QStringLiteral("none"));
    QCOMPARE(storeNow.components.optiFine, QStringLiteral("HD_U_I6"));
    QVERIFY(storeNow.components.disabledOptiFine.isEmpty());
    QVERIFY(storeNow.components.optiFineMod.isEmpty());
    QCOMPARE(cleanPath(storeNow.versionDirectory), cleanPath(optiFine));
    QVERIFY(storeNow.hasPreviousComponents);
    QCOMPARE(changed.count(), 1);
    QCOMPARE(cleanPath(manager.info(instance.id).value(QStringLiteral("versionDirectory")).toString()), cleanPath(optiFine));

    // 关闭安装面板释放 activeId；回滚恢复 Fabric。
    manager.endInstall(instance.id);
    QVERIFY(manager.activeId().isEmpty());
    QVERIFY(manager.status().contains(QStringLiteral("已关闭安装会话")));
    QVERIFY(manager.alternatives().isEmpty());
    QVERIFY(manager.action(instance.id, QStringLiteral("rollback"), QString(), QString()));
    storeNow = env.store->instance(instance.id);
    QCOMPARE(storeNow.components.loader, QStringLiteral("fabric"));
    QCOMPARE(cleanPath(storeNow.versionDirectory), cleanPath(fabric));
    QVERIFY(!storeNow.hasPreviousComponents);

    // 再次进入安装会话；选择官方配套组合 Forge 47.2.18 + OptiFine HD_U_I6 只调整选择。
    QVERIFY(manager.beginInstall(instance.id));
    QVERIFY2(waitPrefilled(*installer, QStringLiteral("1.20.1"), true), qPrintable(installer->loaderStatus()));
    QVERIFY(!manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("optifine"), QString()));
    const int forgeIndex = alternativeIndex(manager.alternatives(), QStringLiteral("Forge 47.2.18"));
    QVERIFY(forgeIndex >= 0);
    QVERIFY2(manager.chooseAlternative(instance.id, forgeIndex), qPrintable(manager.error()));
    QVERIFY(manager.status().contains(QStringLiteral("请点击")));
    QCOMPARE(installer->loaderSelection().kind, LoaderKind::Forge);
    QCOMPARE(installer->loaderSelection().build, QStringLiteral("47.2.18"));
    QCOMPARE(installer->optiFineSelection().build, QStringLiteral("HD_U_I6"));
    storeNow = env.store->instance(instance.id);
    QCOMPARE(storeNow.components.loader, QStringLiteral("fabric"));
    QVERIFY(storeNow.components.optiFine.isEmpty());
    QVERIFY(!storeNow.hasPreviousComponents);

    // 组合需要受管组合模组且当前没有缓存/本地包：applyInstall 被安装器拦下，不写实例、不写历史。
    const int changesBeforeBlocked = changed.count();
    QVERIFY(!manager.applyInstall(instance.id));
    QVERIFY(!manager.busy());
    QVERIFY(!manager.error().isEmpty());
    storeNow = env.store->instance(instance.id);
    QCOMPARE(storeNow.components.loader, QStringLiteral("fabric"));
    QCOMPARE(cleanPath(storeNow.versionDirectory), cleanPath(fabric));
    QVERIFY(!storeNow.hasPreviousComponents);
    QCOMPARE(changed.count(), changesBeforeBlocked);
    manager.endInstall(instance.id);
    QVERIFY(manager.activeId().isEmpty());

    // 没有冲突时 offerAlternatives 返回 false，不清空实例。
    QVERIFY(!manager.offerAlternatives(instance.id));
    QVERIFY(manager.error().isEmpty());
    QVERIFY(manager.alternatives().isEmpty());
    QCOMPARE(cleanPath(env.store->instance(instance.id).versionDirectory), cleanPath(fabric));

    // 回归：选择“保留加载器，不使用 OptiFine”后必须显式清除旧的 OptiFine 选择；
    // 应用前不写索引，基础版本与加载器仍与实例当前组件一致。
    QVERIFY(manager.beginInstall(instance.id));
    QVERIFY2(waitPrefilled(*installer, QStringLiteral("1.20.1"), true), qPrintable(installer->loaderStatus()));
    const int changesBeforeKeepNoOf = changed.count();
    QVERIFY(!manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("optifine"), QString()));
    const int keepNoOfIndex = alternativeIndex(manager.alternatives(), QStringLiteral("不使用 OptiFine"));
    QVERIFY2(keepNoOfIndex >= 0, qPrintable(manager.error()));
    QVERIFY2(manager.chooseAlternative(instance.id, keepNoOfIndex), qPrintable(manager.error()));
    QCOMPARE(installer->selectedVersionId(), QStringLiteral("1.20.1"));
    QCOMPARE(installer->loaderSelection().kind, LoaderKind::Fabric);
    QCOMPARE(installer->loaderSelection().build, QStringLiteral("0.20.1"));
    QVERIFY(!installer->optiFineSelection().enabled);
    storeNow = env.store->instance(instance.id);
    QCOMPARE(storeNow.components.loader, QStringLiteral("fabric"));
    QVERIFY(storeNow.components.optiFine.isEmpty());
    QVERIFY(!storeNow.components.disabledOptiFine.isEmpty());
    QCOMPARE(cleanPath(storeNow.versionDirectory), cleanPath(fabric));
    QVERIFY(!storeNow.hasPreviousComponents);
    QCOMPARE(changed.count(), changesBeforeKeepNoOf);
    // 显式安装后按 Fabric、无 OptiFine、1.20.1 生效；这是选择候选后唯一一次写入索引。
    QVERIFY2(manager.applyInstall(instance.id), qPrintable(manager.error()));
    QVERIFY(!manager.busy());
    QCOMPARE(changed.count(), changesBeforeKeepNoOf + 1);
    QCOMPARE(installer->selectedVersionId(), QStringLiteral("1.20.1"));
    QVERIFY(!installer->optiFineSelection().enabled);
    storeNow = env.store->instance(instance.id);
    QCOMPARE(storeNow.components.loader, QStringLiteral("fabric"));
    QVERIFY(storeNow.components.optiFine.isEmpty());
    QCOMPARE(cleanPath(storeNow.versionDirectory), cleanPath(fabric));
    manager.endInstall(instance.id);

    // 回归：带补丁（JAR 覆盖）的实例，冲突候选不得仍是 BootstrapLauncher 的加载器组合；
    // “保留当前组件”必须使用实例当前游戏版本，不能沿用下载页临时选择的版本。
    {
        Env env2;
        const auto vanilla2 = env2.writeVanilla(QStringLiteral("1.20.1"));
        env2.forgeProfile(QStringLiteral("47.2.18"));
        env2.optiFineProfile(QStringLiteral("HD_U_I6"));
        const auto patched = env2.create(QStringLiteral("补丁实例"), vanilla2);
        QVERIFY(patched.isValid());
        const QString patchJar = env2.temp.filePath(QStringLiteral("conflict-patch.jar"));
        QVERIFY(writeJar(patchJar, {{"patch/a.txt", QByteArray("A")}}));
        FakeNet net2;
        auto installer2 = makeInstaller(env2, net2);
        // 给假网络补一个 1.20.2 版本，用来模拟下载页临时切换到另一游戏版本。
        const QString manifestUrl = QStringLiteral("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json");
        const QString releaseUrl2 = QStringLiteral("https://piston-meta.mojang.com/v1/packages/aaaa/1.20.2.json");
        QJsonObject release2 = QJsonDocument::fromJson(net2.bodies->value(QStringLiteral("https://piston-meta.mojang.com/v1/packages/aaaa/1.20.1.json"))).object();
        release2.insert(QStringLiteral("id"), QStringLiteral("1.20.2"));
        const QByteArray releaseBody2 = QJsonDocument(release2).toJson();
        net2.bodies->insert(releaseUrl2, releaseBody2);
        QJsonObject manifest2 = QJsonDocument::fromJson(net2.bodies->value(manifestUrl)).object();
        QJsonArray versions2 = manifest2.value(QStringLiteral("versions")).toArray();
        versions2.prepend(QJsonObject{{QStringLiteral("id"), QStringLiteral("1.20.2")},
                                      {QStringLiteral("type"), QStringLiteral("release")},
                                      {QStringLiteral("url"), releaseUrl2},
                                      {QStringLiteral("releaseTime"), QStringLiteral("2023-09-21T13:00:00+00:00")},
                                      {QStringLiteral("sha1"), QString::fromLatin1(QCryptographicHash::hash(releaseBody2, QCryptographicHash::Sha1).toHex())}});
        manifest2.insert(QStringLiteral("versions"), versions2);
        net2.bodies->insert(manifestUrl, QJsonDocument(manifest2).toJson());

        ComponentManager manager2;
        manager2.setStore(env2.store.get());
        manager2.setInstaller(installer2.get());
        QSignalSpy changed2(&manager2, &ComponentManager::changed);
        QVERIFY2(manager2.action(patched.id, QStringLiteral("patch"), QString(), fileUrl(patchJar)), qPrintable(manager2.error()));
        QVERIFY(manager2.beginInstall(patched.id));
        QVERIFY2(waitPrefilled(*installer2, QStringLiteral("1.20.1"), true), qPrintable(installer2->loaderStatus()));
        const int changesBeforeConflict = changed2.count();
        const bool historyBeforeConflict = env2.store->instance(patched.id).hasPreviousComponents;

        // 1) 已启用补丁 + Forge（BootstrapLauncher）+ 配套 OptiFine：候选里不能仍有 Forge/NeoForge 方案。
        QVERIFY(installer2->selectLoaderFamily(QStringLiteral("forge")));
        QVERIFY(installer2->selectLoaderBuild(QStringLiteral("47.2.18")));
        QVERIFY(installer2->selectOptiFine(QStringLiteral("HD_U_I6")));
        QVERIFY(!manager2.applyInstall(patched.id));
        QVERIFY2(manager2.error().contains(QStringLiteral("BootstrapLauncher")), qPrintable(manager2.error()));
        const auto patchAlternatives = manager2.alternatives();
        QCOMPARE(alternativeIndex(patchAlternatives, QStringLiteral("Forge")), -1);
        QCOMPARE(alternativeIndex(patchAlternatives, QStringLiteral("NeoForge")), -1);
        QVERIFY(alternativeIndex(patchAlternatives, QStringLiteral("独立 OptiFine HD_U_I6")) >= 0);
        QVERIFY(alternativeIndex(patchAlternatives, QStringLiteral("保留当前组件")) >= 0);
        auto patchedNow = env2.store->instance(patched.id);
        QCOMPARE(patchedNow.components.loader, QStringLiteral("none"));
        QVERIFY(patchedNow.components.optiFine.isEmpty());
        QCOMPARE(components::current(env2.store->instance(patched.id)).patches.size(), 1);
        QCOMPARE(cleanPath(patchedNow.versionDirectory), cleanPath(vanilla2));
        QCOMPARE(patchedNow.hasPreviousComponents, historyBeforeConflict);
        QCOMPARE(changed2.count(), changesBeforeConflict);

        // 1b) 仍选 Forge（BootstrapLauncher）但取消 OptiFine：已无真正兼容候选，
        // 不得把“保留当前组件”或仍为 BootstrapLauncher 的方案当成兼容方案。
        QVERIFY(installer2->selectOptiFine(QString()));
        QVERIFY(!manager2.applyInstall(patched.id));
        QVERIFY2(manager2.error().contains(QStringLiteral("BootstrapLauncher")), qPrintable(manager2.error()));
        QVERIFY(manager2.alternatives().isEmpty());
        QVERIFY2(manager2.status().contains(QStringLiteral("没有可证明兼容的备选")), qPrintable(manager2.status()));
        patchedNow = env2.store->instance(patched.id);
        QCOMPARE(patchedNow.components.loader, QStringLiteral("none"));
        QVERIFY(patchedNow.components.optiFine.isEmpty());
        QCOMPARE(components::current(env2.store->instance(patched.id)).patches.size(), 1);
        QCOMPARE(cleanPath(patchedNow.versionDirectory), cleanPath(vanilla2));
        QCOMPARE(patchedNow.hasPreviousComponents, historyBeforeConflict);
        QCOMPARE(changed2.count(), changesBeforeConflict);

        // 2) 下载页临时切到 1.20.2 并选 Fabric + OptiFine：候选“保留当前组件”应指回 1.20.1。
        installer2->selectVersion(QStringLiteral("1.20.2"));
        QVERIFY2(waitPrefilled(*installer2, QStringLiteral("1.20.2"), true), qPrintable(installer2->loaderStatus()));
        QVERIFY(installer2->selectLoaderFamily(QStringLiteral("fabric")));
        QVERIFY(installer2->selectOptiFine(QStringLiteral("HD_U_I7_pre1")));
        QCOMPARE(installer2->selectedVersionId(), QStringLiteral("1.20.2"));
        QCOMPARE(installer2->loaderSelection().kind, LoaderKind::Fabric);
        QVERIFY(installer2->optiFineSelection().enabled);
        QCOMPARE(installer2->optiFineSelection().build, QStringLiteral("HD_U_I7_pre1"));
        QVERIFY(!manager2.applyInstall(patched.id));
        const auto crossVersionAlternatives = manager2.alternatives();
        const int keepCurrentIndex = alternativeIndex(crossVersionAlternatives, QStringLiteral("保留当前组件"));
        QVERIFY2(keepCurrentIndex >= 0, qPrintable(manager2.error()));
        const QString keepTitle = crossVersionAlternatives.at(keepCurrentIndex).toMap().value(QStringLiteral("title")).toString();
        QVERIFY2(keepTitle.contains(QStringLiteral("1.20.1")), qPrintable(keepTitle));
        QVERIFY2(!keepTitle.contains(QStringLiteral("1.20.2")), qPrintable(keepTitle));
        QVERIFY2(manager2.chooseAlternative(patched.id, keepCurrentIndex), qPrintable(manager2.error()));
        QCOMPARE(installer2->selectedVersionId(), QStringLiteral("1.20.1"));
        QCOMPARE(installer2->loaderSelection().kind, LoaderKind::None);
        QVERIFY(!installer2->optiFineSelection().enabled);
        QVERIFY2(waitPrefilled(*installer2, QStringLiteral("1.20.1"), false), qPrintable(installer2->loaderStatus()));
        patchedNow = env2.store->instance(patched.id);
        QCOMPARE(patchedNow.components.loader, QStringLiteral("none"));
        QVERIFY(patchedNow.components.optiFine.isEmpty());
        QCOMPARE(components::current(env2.store->instance(patched.id)).patches.size(), 1);
        QCOMPARE(cleanPath(patchedNow.versionDirectory), cleanPath(vanilla2));
        QCOMPARE(patchedNow.hasPreviousComponents, historyBeforeConflict);
        QCOMPARE(changed2.count(), changesBeforeConflict);
        QVERIFY2(manager2.applyInstall(patched.id), qPrintable(manager2.error()));
        QVERIFY(manager2.status().contains(QStringLiteral("无需更改")));
        QCOMPARE(changed2.count(), changesBeforeConflict);
        patchedNow = env2.store->instance(patched.id);
        QCOMPARE(cleanPath(patchedNow.versionDirectory), cleanPath(vanilla2));
        QCOMPARE(components::current(env2.store->instance(patched.id)).patches.size(), 1);
        QCOMPARE(patchedNow.hasPreviousComponents, historyBeforeConflict);
        manager2.endInstall(patched.id);
    }
}

void TestComponentManager::applyInstallReusesInstalledProfile()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto forge = env.forgeProfile(QStringLiteral("47.4.0"));
    const auto instance = env.create(QStringLiteral("复用实例"), vanilla);
    QVERIFY(instance.isValid());
    FakeNet net;
    auto installer = makeInstaller(env, net);
    ComponentManager manager;
    manager.setStore(env.store.get());
    manager.setInstaller(installer.get());
    QSignalSpy changed(&manager, &ComponentManager::changed);

    QVERIFY(manager.beginInstall(instance.id));
    QVERIFY2(waitPrefilled(*installer, QStringLiteral("1.20.1"), false), qPrintable(installer->loaderStatus()));
    QCOMPARE(installer->loaderSelection().kind, LoaderKind::None);
    // 玩家在安装面板选择已安装的 Forge 47.4.0。
    QVERIFY(installer->selectLoaderFamily(QStringLiteral("forge")));
    QVERIFY(installer->selectLoaderBuild(QStringLiteral("47.4.0")));
    QVERIFY2(manager.applyInstall(instance.id), qPrintable(manager.error()));
    QVERIFY(!manager.busy());
    QVERIFY(!installer->installing());
    QVERIFY2(manager.error().isEmpty(), qPrintable(manager.error()));
    auto after = env.store->instance(instance.id);
    QCOMPARE(after.components.loader, QStringLiteral("forge"));
    QCOMPARE(after.components.loaderVersion, QStringLiteral("47.4.0"));
    QVERIFY(after.components.disabledLoader.isEmpty());
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(forge));
    QVERIFY(after.hasPreviousComponents);
    QCOMPARE(changed.count(), 1);
    QCOMPARE(changed.takeFirst().at(0).toString(), instance.id);
    QVERIFY(manager.status().contains(QStringLiteral("复用")) || manager.status().contains(QStringLiteral("未下载")));
    QCOMPARE(manager.info(instance.id).value(QStringLiteral("loader")).toString(), QStringLiteral("forge"));

    // 同一会话再次 beginInstall：按当前组件重新预选（Forge 47.4.0）。
    QVERIFY(manager.beginInstall(instance.id));
    QVERIFY2(waitPrefilled(*installer, QStringLiteral("1.20.1"), false), qPrintable(installer->loaderStatus()));
    QCOMPARE(installer->loaderSelection().kind, LoaderKind::Forge);
    QCOMPARE(installer->loaderSelection().build, QStringLiteral("47.4.0"));
    // 没有改动时 applyInstall 不写状态、不覆盖可撤销历史。
    const auto beforeSame = env.store->instance(instance.id);
    QVERIFY2(manager.applyInstall(instance.id), qPrintable(manager.error()));
    QVERIFY(manager.status().contains(QStringLiteral("无需更改")));
    QCOMPARE(changed.count(), 0);
    QCOMPARE(env.store->instance(instance.id).hasPreviousComponents, beforeSame.hasPreviousComponents);
    QCOMPARE(env.store->instance(instance.id).previousComponents, beforeSame.previousComponents);

    manager.endInstall(instance.id);
    QVERIFY(manager.activeId().isEmpty());
    // 回滚回到原版。
    QVERIFY(manager.action(instance.id, QStringLiteral("rollback"), QString(), QString()));
    after = env.store->instance(instance.id);
    QCOMPARE(after.components.loader, QStringLiteral("none"));
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(vanilla));
}

void TestComponentManager::guardAndSessionIsolation()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto alpha = env.create(QStringLiteral("实例甲"), vanilla);
    const auto beta = env.create(QStringLiteral("实例乙"), vanilla);
    QVERIFY(alpha.isValid());
    QVERIFY(beta.isValid());
    QVERIFY(alpha.id != beta.id);
    FakeNet net;
    auto installer = makeInstaller(env, net);
    ComponentManager manager;
    manager.setStore(env.store.get());
    manager.setInstaller(installer.get());

    // 跨窗口任务守卫：返回非空时拒绝该实例的写操作与安装，保留现状并报告原因。
    const QString guardText = QStringLiteral("实例甲正在启动，完成后再修改组件。");
    manager.setGuard([&alpha, &guardText](const QString &id) {
        return id == alpha.id ? guardText : QString();
    });
    QVERIFY(!manager.action(alpha.id, QStringLiteral("replace"), QString(), QStringLiteral("file:///tmp/x.jar")));
    QCOMPARE(manager.error(), guardText);
    QVERIFY(!manager.action(alpha.id, QStringLiteral("lwjgl"), QStringLiteral("lwjgl"), QString()));
    QCOMPARE(manager.error(), guardText);
    QVERIFY(!manager.beginInstall(alpha.id));
    QCOMPARE(manager.error(), guardText);
    QVERIFY(manager.activeId().isEmpty());
    QVERIFY(!env.store->instance(alpha.id).hasPreviousComponents);
    // 其他实例不受该守卫影响：操作只作用于乙。
    QVERIFY2(manager.action(beta.id, QStringLiteral("lwjgl"), QStringLiteral("lwjgl"), QString()), qPrintable(manager.error()));
    // 没有触发冲突时可写：清空守卫后甲也可操作。
    manager.setGuard({});
    QVERIFY2(manager.action(alpha.id, QStringLiteral("lwjgl"), QStringLiteral("lwjgl"), QString()), qPrintable(manager.error()));
    QVERIFY(!env.store->instance(alpha.id).hasPreviousComponents);
    QVERIFY(!env.store->instance(beta.id).hasPreviousComponents);

    // 安装会话独占：activeId 只绑定发起实例，其他实例的窗口操作被拒绝且不改动任何一方。
    QVERIFY(manager.beginInstall(alpha.id));
    QCOMPARE(manager.activeId(), alpha.id);
    QVERIFY2(waitPrefilled(*installer, QStringLiteral("1.20.1"), false), qPrintable(installer->loaderStatus()));
    QVERIFY(!manager.beginInstall(beta.id));
    QVERIFY(manager.error().contains(QStringLiteral("另一个实例")));
    QCOMPARE(manager.activeId(), alpha.id);
    QVERIFY(!manager.applyInstall(beta.id));
    QVERIFY(!manager.error().isEmpty());
    QCOMPARE(manager.activeId(), alpha.id);
    QVERIFY(!manager.action(beta.id, QStringLiteral("lwjgl"), QStringLiteral("lwjgl"), QString()));
    QVERIFY(manager.error().contains(QStringLiteral("另一个实例")));
    QVERIFY(!manager.action(beta.id, QStringLiteral("toggle"), QStringLiteral("loader"), QString()));
    QVERIFY(!env.store->instance(beta.id).hasPreviousComponents);
    QVERIFY(!manager.info(beta.id).value(QStringLiteral("hasRollback")).toBool());
    QVERIFY(!manager.info(alpha.id).value(QStringLiteral("hasRollback")).toBool());
    // 只读操作对其他实例仍可用。
    QVERIFY(!manager.info(beta.id).isEmpty());
    QVERIFY(manager.action(beta.id, QStringLiteral("reload"), QString(), QString()));
    // 结束会话释放 activeId 后，其他实例恢复可操作。
    manager.endInstall(alpha.id);
    QVERIFY(manager.activeId().isEmpty());
    QVERIFY(manager.status().contains(QStringLiteral("已关闭安装会话")));
    QVERIFY2(manager.action(beta.id, QStringLiteral("lwjgl"), QStringLiteral("lwjgl"), QString()), qPrintable(manager.error()));
    QVERIFY(manager.beginInstall(beta.id));
    QCOMPARE(manager.activeId(), beta.id);
    manager.endInstall(beta.id);
    QVERIFY(manager.activeId().isEmpty());
    // endInstall 的未知/非活动 id 不改变当前会话。
    QVERIFY(manager.beginInstall(beta.id));
    manager.endInstall(alpha.id);
    QCOMPARE(manager.activeId(), beta.id);
    manager.endInstall(beta.id);
    QVERIFY(manager.activeId().isEmpty());
    // 选中其他实例后，甲的回滚/操作仍只作用于甲。
    QString selectError;
    QVERIFY(env.store->select(beta.id, &selectError));
    QVERIFY(manager.info(alpha.id).value(QStringLiteral("id")).toString() == alpha.id);
    // 空闲时 cancel 只提示，不改状态。
    manager.cancel();
    QVERIFY(manager.status().contains(QStringLiteral("没有正在进行的安装")));
    QVERIFY(!manager.busy());
    QVERIFY(manager.error().isEmpty());
}

void TestComponentManager::repairFailureDoesNotWriteHistory()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto instance = env.create(QStringLiteral("修复实例"), vanilla);
    QVERIFY(instance.isValid());
    FakeNet net;
    auto installer = makeInstaller(env, net);
    ComponentManager manager;
    manager.setStore(env.store.get());
    manager.setInstaller(installer.get());
    QSignalSpy changed(&manager, &ComponentManager::changed);
    QSignalSpy cancelled(&manager, &ComponentManager::cancelled);

    // 修复走完整安装（离线假下载必定失败或安装器未就绪）：失败不写实例、不写历史。
    const bool started = manager.action(instance.id, QStringLiteral("repair"), QString(), QString());
    Q_UNUSED(started);
    QTRY_VERIFY_WITH_TIMEOUT(!manager.busy(), 15000);
    QTRY_VERIFY_WITH_TIMEOUT(!installer->installing(), 20000);
    QVERIFY(!manager.error().isEmpty());
    QCOMPARE(cancelled.count(), 0);
    const auto after = env.store->instance(instance.id);
    QVERIFY(!after.hasPreviousComponents);
    QCOMPARE(after.components, components::current(after));
    QCOMPARE(after.components.loader, QStringLiteral("none"));
    QVERIFY(after.components.optiFine.isEmpty());
    QVERIFY(after.components.patches.isEmpty());
    QVERIFY(after.components.replacement.isEmpty());
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(vanilla));
    QVERIFY(!manager.info(instance.id).value(QStringLiteral("hasRollback")).toBool());
    if (changed.count() > 0) QCOMPARE(changed.last().at(0).toString(), instance.id);
    // 安装会话可能仍打开（repair 绑定实例），退出后释放。
    manager.endInstall(instance.id);
    QVERIFY(manager.activeId().isEmpty());

    // 没有安装器时 repair 直接说明原因，不改实例。
    ComponentManager offline;
    offline.setStore(env.store.get());
    QVERIFY(!offline.action(instance.id, QStringLiteral("repair"), QString(), QString()));
    QVERIFY(offline.error().contains(QStringLiteral("安装器")));
    QVERIFY(!env.store->instance(instance.id).hasPreviousComponents);
}

void TestComponentManager::missingCoreFileCannotBeEnabled()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const QString patchJar = env.temp.filePath(QStringLiteral("patch-missing.jar"));
    const QString replaceJar = env.temp.filePath(QStringLiteral("replace-missing.jar"));
    QVERIFY(writeJar(patchJar, {{"patch/a.txt", QByteArray("A")},
                                {"META-INF/MANIFEST.MF", QByteArray("Manifest-Version: 1.0\r\n\r\n")}}));
    QVERIFY(writeJar(replaceJar, {{"net/minecraft/client/main/Main.class", QByteArray("fake")}}));
    const QString patchHash = sha256Hex(readBytes(patchJar));
    const QString replaceHash = sha256Hex(readBytes(replaceJar));

    // 模拟 LQJ 导入的禁用核心组件：索引里只有哈希、纯文件名与禁用标记，实例缓存没有 blob。
    components::Plan imported = planFor(vanilla);
    imported.patches.append(components::Patch{patchHash, QStringLiteral("patch-missing.jar"), false});
    imported.replacement = replaceHash;
    imported.replacementName = QStringLiteral("replace-missing.jar");
    imported.replacementEnabled = false;
    const auto instance = env.create(QStringLiteral("缺核心文件实例"), vanilla, imported);
    QVERIFY(instance.isValid());
    const QString blobs = instance.directory + QStringLiteral("/.launcher/components/blobs");
    const QString patchBlob = blobs + QLatin1Char('/') + patchHash + QStringLiteral(".jar");
    const QString replaceBlob = blobs + QLatin1Char('/') + replaceHash + QStringLiteral(".jar");
    QVERIFY(!QFileInfo::exists(patchBlob));
    QVERIFY(!QFileInfo::exists(replaceBlob));

    ComponentManager manager;
    manager.setStore(env.store.get());
    QSignalSpy changed(&manager, &ComponentManager::changed);
    const auto before = env.store->instance(instance.id);
    QVERIFY(!before.hasPreviousComponents);

    // 启用缺失 blob 的补丁：拒绝，提示重新添加对应文件，不写状态/历史，也不发出 changed。
    QVERIFY(!manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("patch:0"), QString()));
    QVERIFY2(manager.error().contains(QStringLiteral("重新添加对应文件")), qPrintable(manager.error()));
    QVERIFY2(manager.error().contains(QStringLiteral("patch-missing.jar")), qPrintable(manager.error()));
    QCOMPARE(changed.count(), 0);
    auto after = env.store->instance(instance.id);
    QVERIFY(!after.hasPreviousComponents);
    QVERIFY(after.components == before.components);
    QVERIFY(!components::current(after).patches.at(0).enabled);
    QVERIFY(!QFileInfo::exists(patchBlob));

    // 启用缺失 blob 的替换 JAR：同样拒绝，不写状态/历史。
    QVERIFY(!manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("replacement"), QString()));
    QVERIFY2(manager.error().contains(QStringLiteral("重新添加对应文件")), qPrintable(manager.error()));
    QVERIFY2(manager.error().contains(QStringLiteral("replace-missing.jar")), qPrintable(manager.error()));
    QCOMPARE(changed.count(), 0);
    after = env.store->instance(instance.id);
    QVERIFY(!after.hasPreviousComponents);
    QVERIFY(after.components == before.components);

    // 受管 blob 被篡改：即使文件存在也拒绝启用，不写状态/历史。
    writeBytes(patchBlob, "tampered-patch");
    QVERIFY(!manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("patch:0"), QString()));
    QVERIFY2(manager.error().contains(QStringLiteral("重新添加对应文件")), qPrintable(manager.error()));
    QCOMPARE(changed.count(), 0);
    QVERIFY(!env.store->instance(instance.id).hasPreviousComponents);
    QVERIFY(env.store->instance(instance.id).components == before.components);

    // 受管 blob 被换成符号链接（即使指向内容正确的 JAR）：同样拒绝启用。
    QVERIFY(QFile::remove(patchBlob));
    QVERIFY(QFile::link(patchJar, patchBlob));
    QVERIFY(QFileInfo(patchBlob).isSymLink());
    QVERIFY(!manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("patch:0"), QString()));
    QVERIFY2(manager.error().contains(QStringLiteral("重新添加对应文件")), qPrintable(manager.error()));
    QCOMPARE(changed.count(), 0);
    QVERIFY(!env.store->instance(instance.id).hasPreviousComponents);
    QVERIFY(env.store->instance(instance.id).components == before.components);

    // 重新选择相同补丁：补回真实缓存（不是符号链接），不写历史；随后启用成功。
    QVERIFY2(manager.action(instance.id, QStringLiteral("patch"), QString(), fileUrl(patchJar)), qPrintable(manager.error()));
    QVERIFY(QFileInfo(patchBlob).isFile());
    QVERIFY(!QFileInfo(patchBlob).isSymLink());
    QCOMPARE(sha256Hex(readBytes(patchBlob)), patchHash);
    QVERIFY(!env.store->instance(instance.id).hasPreviousComponents);
    QVERIFY2(manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("patch:0"), QString()), qPrintable(manager.error()));
    auto enabled = env.store->instance(instance.id);
    QVERIFY(components::current(enabled).patches.at(0).enabled);
    QVERIFY(enabled.hasPreviousComponents);

    // 缓存正常时，重复添加同一补丁仍按原规则拒绝，且不改状态/历史。
    const auto stable = env.store->instance(instance.id);
    const int changesBefore = changed.count();
    QVERIFY(!manager.action(instance.id, QStringLiteral("patch"), QString(), fileUrl(patchJar)));
    QVERIFY2(manager.error().contains(QStringLiteral("已在列表")), qPrintable(manager.error()));
    QCOMPARE(changed.count(), changesBefore);
    QVERIFY(env.store->instance(instance.id).components == stable.components);
    QCOMPARE(env.store->instance(instance.id).hasPreviousComponents, stable.hasPreviousComponents);

    // 替换 JAR：被篡改的缓存拒绝启用；重新选择同一 JAR 补回缓存并按既有 replace 语义启用。
    writeBytes(replaceBlob, "tampered-replace");
    QVERIFY(!manager.action(instance.id, QStringLiteral("toggle"), QStringLiteral("replacement"), QString()));
    QVERIFY2(manager.error().contains(QStringLiteral("重新添加对应文件")), qPrintable(manager.error()));
    QCOMPARE(changed.count(), changesBefore);
    QVERIFY(env.store->instance(instance.id).components == stable.components);
    QCOMPARE(env.store->instance(instance.id).hasPreviousComponents, stable.hasPreviousComponents);
    QVERIFY2(manager.action(instance.id, QStringLiteral("replace"), QString(), fileUrl(replaceJar)), qPrintable(manager.error()));
    QVERIFY(QFileInfo(replaceBlob).isFile());
    QCOMPARE(sha256Hex(readBytes(replaceBlob)), replaceHash);
    const auto replaced = env.store->instance(instance.id);
    QVERIFY(components::current(replaced).replacementEnabled);
    QVERIFY(replaced.hasPreviousComponents);
}

void TestComponentManager::repairAutoStartWaitsForRealSignalsAndReleases()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto alpha = env.create(QStringLiteral("实例甲"), vanilla);
    const auto beta = env.create(QStringLiteral("实例乙"), vanilla);
    QVERIFY(alpha.isValid());
    QVERIFY(beta.isValid());
    FakeNet net;
    auto installer = makeInstaller(env, net, true);
    net.shared->jsonDelayMs = 120; // 真实 DownloadController 的预览/列表在后台异步刷新
    QVERIFY(!installer->catalogLoaded());
    ComponentManager manager;
    manager.setStore(env.store.get());
    manager.setInstaller(installer.get());
    QSignalSpy finished(installer.get(), &DownloadController::installFinished);
    QSignalSpy changed(&manager, &ComponentManager::changed);
    QSignalSpy cancelled(&manager, &ComponentManager::cancelled);
    QString selectError;
    QVERIFY(env.store->select(beta.id, &selectError));

    // 冷启动（尚无 catalog）首击“全部下载/修复”：必须先等真实预览与安装可用，再自动启动。
    QVERIFY2(manager.action(alpha.id, QStringLiteral("repair"), QString(), QString()), qPrintable(manager.error()));
    QVERIFY(manager.busy());
    QCOMPARE(manager.activeId(), alpha.id);
    QElapsedTimer early;
    early.start();
    while (early.elapsed() < 80) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QTest::qWait(5);
        QVERIFY2(manager.error().size() == 0, qPrintable(manager.error()));
        QVERIFY(manager.busy());
        QCOMPARE(manager.activeId(), alpha.id);
    }
    // 走真实 installFinished(true)，并完成组件核对/应用。
    QTRY_VERIFY_WITH_TIMEOUT(finished.count() > 0, 20000);
    QTRY_VERIFY_WITH_TIMEOUT(!manager.busy(), 20000);
    QTRY_VERIFY_WITH_TIMEOUT(!installer->installing(), 20000);
    QCOMPARE(finished.count(), 1);
    QVERIFY2(finished.last().at(0).toBool(),
             qPrintable(QStringLiteral("manager: %1 | installer: %2 | status: %3")
                            .arg(manager.error(), installer->installError(), installer->installStatusText())));
    QVERIFY(installer->lastInstallResult().ok);
    QVERIFY2(manager.error().size() == 0, qPrintable(manager.error()));
    QVERIFY2(manager.status().contains(QStringLiteral("修复完成")), qPrintable(manager.status()));
    QVERIFY(!manager.busy());
    // 无安装面板的 repair 终态释放 activeId，保留终态说明；实例未被擅自改版、无错误历史。
    QVERIFY(manager.activeId().size() == 0);
    QCOMPARE(cancelled.count(), 0);
    QVERIFY(changed.count() > 0);
    QCOMPARE(changed.last().at(0).toString(), alpha.id);
    const auto after = env.store->instance(alpha.id);
    QCOMPARE(after.components.minecraft, QStringLiteral("1.20.1"));
    QCOMPARE(after.components.loader, QStringLiteral("none"));
    QVERIFY(after.components.optiFine.size() == 0);
    QVERIFY(after.components.patches.size() == 0);
    QVERIFY(after.components.replacement.size() == 0);
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(vanilla));
    QVERIFY(!after.hasPreviousComponents);
    QVERIFY(!manager.info(alpha.id).value(QStringLiteral("hasRollback")).toBool());
    // 主选择不改：修复甲不改变主列表选中的乙。
    QCOMPARE(env.store->selected().id, beta.id);
    // activeId 释放后别的实例随即可开安装面板，后者关闭后也不影响甲。
    QVERIFY2(manager.beginInstall(beta.id), qPrintable(manager.error()));
    QCOMPARE(manager.activeId(), beta.id);
    QVERIFY2(waitPrefilled(*installer, QStringLiteral("1.20.1"), false), qPrintable(installer->loaderStatus()));
    manager.endInstall(beta.id);
    QVERIFY(manager.activeId().size() == 0);
    QCOMPARE(env.store->selected().id, beta.id);
    QVERIFY(!env.store->instance(alpha.id).hasPreviousComponents);
}

void TestComponentManager::repairFailureReleasesSessionWithoutHistory()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto alpha = env.create(QStringLiteral("实例甲"), vanilla);
    const auto beta = env.create(QStringLiteral("实例乙"), vanilla);
    QVERIFY(alpha.isValid());
    QVERIFY(beta.isValid());
    FakeNet net;
    auto installer = makeInstaller(env, net, true);
    net.shared->jsonDelayMs = 60;
    net.shared->failDownloads = true; // 预览可完成，但真实安装失败（installFinished(false)）
    ComponentManager manager;
    manager.setStore(env.store.get());
    manager.setInstaller(installer.get());
    QSignalSpy finished(installer.get(), &DownloadController::installFinished);
    QSignalSpy changed(&manager, &ComponentManager::changed);
    QSignalSpy cancelled(&manager, &ComponentManager::cancelled);
    QString selectError;
    QVERIFY(env.store->select(beta.id, &selectError));
    QVERIFY2(manager.action(alpha.id, QStringLiteral("repair"), QString(), QString()), qPrintable(manager.error()));
    QTRY_VERIFY_WITH_TIMEOUT(finished.count() > 0, 20000);
    QTRY_VERIFY_WITH_TIMEOUT(!manager.busy(), 20000);
    QTRY_VERIFY_WITH_TIMEOUT(!installer->installing(), 20000);
    QCOMPARE(finished.count(), 1);
    QCOMPARE(finished.last().at(0).toBool(), false);
    QVERIFY(!installer->lastInstallResult().ok);
    QVERIFY(!installer->lastInstallResult().cancelled);
    // 失败走真实 installFinished(false)：报告原因、释放会话；实例不改、不写历史、主选择不变。
    QVERIFY2(manager.error().size() > 0, "安装失败必须报告原因");
    QVERIFY2(manager.error().contains(QStringLiteral("安装未完成")), qPrintable(manager.error()));
    QVERIFY2(manager.status().contains(QStringLiteral("安装未完成")), qPrintable(manager.status()));
    QVERIFY2(manager.status().contains(QStringLiteral("实例组件未改动")), qPrintable(manager.status()));
    QVERIFY(!manager.busy());
    QVERIFY(manager.activeId().size() == 0);
    QCOMPARE(cancelled.count(), 0);
    if (changed.count() > 0) QCOMPARE(changed.last().at(0).toString(), alpha.id);
    const auto after = env.store->instance(alpha.id);
    QVERIFY(!after.hasPreviousComponents);
    QVERIFY(after.components == components::current(after));
    QCOMPARE(after.components.loader, QStringLiteral("none"));
    QVERIFY(after.components.optiFine.size() == 0);
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(vanilla));
    QVERIFY(!manager.info(alpha.id).value(QStringLiteral("hasRollback")).toBool());
    QCOMPARE(env.store->selected().id, beta.id);
    // 别的实例随即可开。
    QVERIFY2(manager.beginInstall(beta.id), qPrintable(manager.error()));
    QCOMPARE(manager.activeId(), beta.id);
    manager.endInstall(beta.id);
    QVERIFY(manager.activeId().size() == 0);
    QCOMPARE(env.store->selected().id, beta.id);
}

void TestComponentManager::repairCancelReleasesSession()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto alpha = env.create(QStringLiteral("实例甲"), vanilla);
    const auto beta = env.create(QStringLiteral("实例乙"), vanilla);
    QVERIFY(alpha.isValid());
    QVERIFY(beta.isValid());
    FakeNet net;
    auto installer = makeInstaller(env, net, true);
    net.shared->jsonDelayMs = 40;
    net.shared->slowDownloadMs = 2400; // 首文件慢速，留出取消窗口
    net.shared->slowDownloadTimes = 1;
    ComponentManager manager;
    manager.setStore(env.store.get());
    manager.setInstaller(installer.get());
    QSignalSpy finished(installer.get(), &DownloadController::installFinished);
    QSignalSpy changed(&manager, &ComponentManager::changed);
    QSignalSpy cancelled(&manager, &ComponentManager::cancelled);
    QString selectError;
    QVERIFY(env.store->select(beta.id, &selectError));
    QVERIFY2(manager.action(alpha.id, QStringLiteral("repair"), QString(), QString()), qPrintable(manager.error()));
    QTRY_VERIFY_WITH_TIMEOUT(installer->installing(), 20000);
    QVERIFY(manager.busy());
    QCOMPARE(manager.activeId(), alpha.id);
    manager.cancel();
    QTRY_VERIFY_WITH_TIMEOUT(cancelled.count() == 1, 20000);
    QTRY_VERIFY_WITH_TIMEOUT(!manager.busy(), 20000);
    QTRY_VERIFY_WITH_TIMEOUT(!installer->installing(), 20000);
    QCOMPARE(finished.count(), 1);
    QCOMPARE(finished.last().at(0).toBool(), false);
    QVERIFY(installer->lastInstallResult().cancelled);
    QVERIFY(manager.error().size() == 0);
    QVERIFY2(manager.status().contains(QStringLiteral("已取消")), qPrintable(manager.status()));
    QVERIFY2(manager.status().contains(QStringLiteral("实例组件未改动")), qPrintable(manager.status()));
    QVERIFY(!manager.busy());
    QVERIFY(manager.activeId().size() == 0);
    if (changed.count() > 0) QCOMPARE(changed.last().at(0).toString(), alpha.id);
    const auto after = env.store->instance(alpha.id);
    QVERIFY(!after.hasPreviousComponents);
    QVERIFY(after.components == components::current(after));
    QCOMPARE(cleanPath(after.versionDirectory), cleanPath(vanilla));
    QVERIFY(!manager.info(alpha.id).value(QStringLiteral("hasRollback")).toBool());
    QCOMPARE(env.store->selected().id, beta.id);
    QVERIFY2(manager.beginInstall(beta.id), qPrintable(manager.error()));
    QCOMPARE(manager.activeId(), beta.id);
    manager.endInstall(beta.id);
    QVERIFY(manager.activeId().size() == 0);
    QCOMPARE(env.store->selected().id, beta.id);
}

void TestComponentManager::repairCancelDuringPrepareReleasesSession()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto alpha = env.create(QStringLiteral("实例甲"), vanilla);
    const auto beta = env.create(QStringLiteral("实例乙"), vanilla);
    QVERIFY(alpha.isValid());
    QVERIFY(beta.isValid());
    FakeNet net;
    auto installer = makeInstaller(env, net, true);
    net.shared->jsonDelayMs = 500; // 版本清单/预览仍在后台读取时取消准备阶段
    ComponentManager manager;
    manager.setStore(env.store.get());
    manager.setInstaller(installer.get());
    QSignalSpy cancelled(&manager, &ComponentManager::cancelled);
    QString selectError;
    QVERIFY(env.store->select(beta.id, &selectError));
    QVERIFY2(manager.action(alpha.id, QStringLiteral("repair"), QString(), QString()), qPrintable(manager.error()));
    QVERIFY(manager.busy());
    QCOMPARE(manager.activeId(), alpha.id);
    QTest::qWait(30);
    QVERIFY(manager.error().size() == 0);
    manager.cancel();
    QVERIFY(!manager.busy());
    QVERIFY(manager.error().size() == 0);
    QVERIFY2(manager.status().contains(QStringLiteral("已取消修复准备")), qPrintable(manager.status()));
    QVERIFY(manager.activeId().size() == 0);
    QCOMPARE(cancelled.count(), 0);
    // 准备阶段取消后别的实例随即可开（即使后台取数仍在收尾）。
    QVERIFY2(manager.beginInstall(beta.id), qPrintable(manager.error()));
    QCOMPARE(manager.activeId(), beta.id);
    manager.endInstall(beta.id);
    QVERIFY(manager.activeId().size() == 0);
    const auto after = env.store->instance(alpha.id);
    QVERIFY(!after.hasPreviousComponents);
    QVERIFY(after.components == components::current(after));
    QCOMPARE(env.store->selected().id, beta.id);
}

void TestComponentManager::repairWithOpenPanelKeepsSessionUntilEndInstall()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto alpha = env.create(QStringLiteral("实例甲"), vanilla);
    const auto beta = env.create(QStringLiteral("实例乙"), vanilla);
    QVERIFY(alpha.isValid());
    QVERIFY(beta.isValid());
    FakeNet net;
    auto installer = makeInstaller(env, net, true);
    net.shared->jsonDelayMs = 60;
    ComponentManager manager;
    manager.setStore(env.store.get());
    manager.setInstaller(installer.get());
    QSignalSpy finished(installer.get(), &DownloadController::installFinished);
    QSignalSpy cancelled(&manager, &ComponentManager::cancelled);
    QString selectError;
    QVERIFY(env.store->select(beta.id, &selectError));
    // 面板已通过 beginInstall 打开：repair 复用会话，终态后不擅自释放 activeId，由面板 endInstall 释放。
    QVERIFY2(manager.beginInstall(alpha.id), qPrintable(manager.error()));
    QCOMPARE(manager.activeId(), alpha.id);
    QVERIFY2(waitPrefilled(*installer, QStringLiteral("1.20.1"), false), qPrintable(installer->loaderStatus()));
    QVERIFY2(manager.action(alpha.id, QStringLiteral("repair"), QString(), QString()), qPrintable(manager.error()));
    QTRY_VERIFY_WITH_TIMEOUT(finished.count() > 0, 20000);
    QTRY_VERIFY_WITH_TIMEOUT(!manager.busy(), 20000);
    QTRY_VERIFY_WITH_TIMEOUT(!installer->installing(), 20000);
    QCOMPARE(finished.count(), 1);
    QVERIFY2(finished.last().at(0).toBool(),
             qPrintable(QStringLiteral("manager: %1 | installer: %2 | status: %3")
                            .arg(manager.error(), installer->installError(), installer->installStatusText())));
    QVERIFY2(manager.error().size() == 0, qPrintable(manager.error()));
    QVERIFY2(manager.status().contains(QStringLiteral("修复完成")), qPrintable(manager.status()));
    QCOMPARE(manager.activeId(), alpha.id);
    QVERIFY(!manager.busy());
    QCOMPARE(cancelled.count(), 0);
    QCOMPARE(cleanPath(env.store->instance(alpha.id).versionDirectory), cleanPath(vanilla));
    QVERIFY(!env.store->instance(alpha.id).hasPreviousComponents);
    QCOMPARE(env.store->selected().id, beta.id);
    manager.endInstall(alpha.id);
    QVERIFY(manager.activeId().size() == 0);
    QVERIFY2(manager.beginInstall(beta.id), qPrintable(manager.error()));
    manager.endInstall(beta.id);
    QVERIFY(manager.activeId().size() == 0);
}

namespace componentmanager_detail {
bool resolveManagedOptiFineMod(const QString &instanceDirectory, const components::Plan &plan,
                               const InstallResult &result, const QString &minecraft,
                               const QString &optiFine, QString *fileName, QString *hash,
                               QString *error);
}

void TestComponentManager::installResultManagedOptiFineMod()
{
    Env env;
    env.writeVanilla(QStringLiteral("1.20.1"));
    const auto forge = env.forgeProfile(QStringLiteral("47.2.18"));
    env.optiFineProfile(QStringLiteral("HD_U_I6"));
    const auto instance = env.create(QStringLiteral("组合安装结果实例"), forge,
                                     planFor(forge, QStringLiteral("forge"), QStringLiteral("47.2.18")));
    QVERIFY(instance.isValid());
    const QString modName = QStringLiteral("OptiFine-1.20.1_HD_U_I6.jar");
    const QString cacheDir = env.gameRoot + QStringLiteral("/.launcher/cache/optifine");
    QDir().mkpath(cacheDir);
    const QString source = cacheDir + QLatin1Char('/') + modName;
    // 安装器缓存的受管 OptiFine 组合库：最小合法 JAR（不运行真实 OptiFine、不联网）。
    QVERIFY(writeJar(source, {{QStringLiteral("optifine/OptiFineForgeTweaker.class"), QByteArray("fake-tweaker")},
                              {QStringLiteral("META-INF/mods.toml"), QByteArray("modLoader=\"javafml\"")}}));
    const QByteArray modBytes = readBytes(source);
    QVERIFY(modBytes.size() > 0);
    const QString modSha1 = QString::fromLatin1(QCryptographicHash::hash(modBytes, QCryptographicHash::Sha1).toHex());
    const QString modHash = sha256Hex(modBytes);
    const QString blobs = instance.directory + QStringLiteral("/.launcher/components/blobs");
    const QString mods = instance.directory + QStringLiteral("/mods/");
    const QString blob = blobs + QLatin1Char('/') + modHash + QStringLiteral(".jar");
    const QString modPath = mods + modName;
    const components::Plan before = components::current(env.store->instance(instance.id));
    auto resultWith = [&](const QString &sourcePath) {
        InstallResult result;
        result.optiFineModSource = sourcePath;
        result.optiFineModFileName = modName;
        result.optiFinePackageSha1 = modSha1;
        result.optiFinePackageBytes = modBytes.size();
        return result;
    };
    auto snapshot = [&]() {
        return QDir(blobs).entryList(QDir::Files | QDir::Hidden)
               + QDir(mods).entryList(QDir::Files | QDir::Hidden);
    };
    const QStringList initialFiles = snapshot();
    auto expectRejected = [&](const InstallResult &result, const QString &needle) {
        QString fileName = QStringLiteral("unchanged");
        QString hash = QStringLiteral("unchanged");
        QString error;
        QVERIFY(!componentmanager_detail::resolveManagedOptiFineMod(
            instance.directory, before, result, QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"),
            &fileName, &hash, &error));
        QVERIFY2(error.contains(needle), qPrintable(error));
        QVERIFY(fileName.isEmpty());
        QVERIFY(hash.isEmpty());
        QVERIFY(!QFileInfo::exists(blob));
        QVERIFY(!QFileInfo::exists(modPath));
        QCOMPARE(snapshot(), initialFiles);
    };

    // 拒绝：没有来源且实例缓存没有可复用的受管模组（首次组合安装不能跳过导入）。
    expectRejected(InstallResult{}, QStringLiteral("没有提供可用的受管 OptiFine 组合模组"));
    // 拒绝：来源文件不存在 / 不是普通文件。
    expectRejected(resultWith(cacheDir + QStringLiteral("/missing/") + modName),
                   QStringLiteral("不存在或不是普通文件"));
    // 拒绝：结果给出的纯文件名与所选构建不一致（I5 文件名不能用于 I6）。
    {
        InstallResult result = resultWith(source);
        result.optiFineModFileName = QStringLiteral("OptiFine-1.20.1_HD_U_I5.jar");
        expectRejected(result, QStringLiteral("文件名不可用"));
    }
    // 拒绝：来源文件名与所选构建不一致（即使结果字段写的是期望名）。
    const QString wrongNameSource = cacheDir + QStringLiteral("/OptiFine-1.20.1_HD_U_I5.jar");
    QVERIFY(QFile::copy(source, wrongNameSource));
    expectRejected(resultWith(wrongNameSource), QStringLiteral("来源文件"));
    QVERIFY(QFile::remove(wrongNameSource));
    // 拒绝：已知 SHA1 / 大小与来源内容不一致，或缺少已核对信息。
    {
        InstallResult result = resultWith(source);
        result.optiFinePackageSha1 = QStringLiteral("0000000000000000000000000000000000000000");
        expectRejected(result, QStringLiteral("SHA1/大小不符"));
    }
    {
        InstallResult result = resultWith(source);
        result.optiFinePackageBytes = modBytes.size() + 1;
        expectRejected(result, QStringLiteral("SHA1/大小不符"));
    }
    {
        InstallResult result = resultWith(source);
        result.optiFinePackageSha1.clear();
        expectRejected(result, QStringLiteral("SHA1/大小不符"));
    }
    {
        InstallResult result = resultWith(source);
        result.optiFinePackageBytes = -1;
        expectRejected(result, QStringLiteral("SHA1/大小不符"));
    }
    // 拒绝：来源文件名合法且 SHA1/大小相符，但不是可用 JAR（导入前先校验，不写缓存）。
    const QString badCacheDir = env.temp.filePath(QStringLiteral("bad-optifine-cache"));
    QDir().mkpath(badCacheDir);
    const QString badSource = badCacheDir + QLatin1Char('/') + modName;
    const QByteArray badBytes("this is not a jar archive");
    writeBytes(badSource, badBytes);
    {
        InstallResult result;
        result.optiFineModSource = badSource;
        result.optiFineModFileName = modName;
        result.optiFinePackageSha1 = QString::fromLatin1(QCryptographicHash::hash(badBytes, QCryptographicHash::Sha1).toHex());
        result.optiFinePackageBytes = badBytes.size();
        expectRejected(result, QStringLiteral("无法缓存受管的 OptiFine 组合模组"));
        QVERIFY(!QFileInfo::exists(blobs + QLatin1Char('/') + sha256Hex(badBytes) + QStringLiteral(".jar")));
    }

    // 正例：首次组合安装（无既有实例缓存）时，安装结果提供的受管库必须被导入实例缓存。
    QString fileName;
    QString hash;
    QString error;
    QVERIFY2(componentmanager_detail::resolveManagedOptiFineMod(
                 instance.directory, before, resultWith(source), QStringLiteral("1.20.1"),
                 QStringLiteral("HD_U_I6"), &fileName, &hash, &error), qPrintable(error));
    QCOMPARE(fileName, modName);
    QCOMPARE(hash, modHash);
    QVERIFY(QFileInfo(blob).isFile());
    QCOMPARE(readBytes(blob), modBytes);
    QVERIFY(!QFileInfo::exists(modPath));

    // 已有不同内容的同名未受管模组时，真实 store 拒绝覆盖并保持原文件与实例。
    components::Plan combo = before;
    combo.optiFine = QStringLiteral("HD_U_I6");
    combo.optiFineMod = fileName;
    combo.optiFineHash = hash;
    writeBytes(modPath, "existing unmanaged optifine mod");
    QString storeError;
    QVERIFY(!env.store->applyComponents(instance.id, combo, &storeError));
    QVERIFY2(storeError.contains(QStringLiteral("不会覆盖")), qPrintable(storeError));
    QCOMPARE(readBytes(modPath), QByteArray("existing unmanaged optifine mod"));
    QVERIFY(!env.store->instance(instance.id).hasPreviousComponents);
    QVERIFY(components::current(env.store->instance(instance.id)).optiFine.isEmpty());

    // 清掉冲突文件后真实 store 放置受管模组：mods/ 内容与缓存一致；回滚撤销并保留内容寻址缓存。
    QVERIFY(QFile::remove(modPath));
    QVERIFY2(env.store->applyComponents(instance.id, combo, &storeError), qPrintable(storeError));
    QCOMPARE(readBytes(modPath), modBytes);
    auto applied = env.store->instance(instance.id);
    QVERIFY(applied.hasPreviousComponents);
    QCOMPARE(components::current(applied).optiFine, QStringLiteral("HD_U_I6"));
    QCOMPARE(components::current(applied).optiFineMod, modName);
    QCOMPARE(components::current(applied).optiFineHash, modHash);
    ComponentManager manager;
    manager.setStore(env.store.get());
    QVERIFY2(manager.action(instance.id, QStringLiteral("rollback"), QString(), QString()), qPrintable(manager.error()));
    auto restored = env.store->instance(instance.id);
    QVERIFY(!restored.hasPreviousComponents);
    QVERIFY(components::current(restored).optiFine.isEmpty());
    QVERIFY(components::current(restored).optiFineMod.isEmpty());
    QVERIFY(components::current(restored).optiFineHash.isEmpty());
    QVERIFY(!QFileInfo::exists(modPath));
    QVERIFY(QFileInfo(blob).isFile());

    // 结果没有给出新来源时，仅复用本实例缓存里同一构建的受管模组；缓存记录不符则拒绝。
    {
        InstallResult reuseResult;
        QString reuseName;
        QString reuseHash;
        QString reuseError;
        QVERIFY2(componentmanager_detail::resolveManagedOptiFineMod(
                     instance.directory, combo, reuseResult, QStringLiteral("1.20.1"),
                     QStringLiteral("HD_U_I6"), &reuseName, &reuseHash, &reuseError),
                 qPrintable(reuseError));
        QCOMPARE(reuseName, modName);
        QCOMPARE(reuseHash, modHash);
        components::Plan wrong = combo;
        wrong.optiFineHash = QStringLiteral("0000000000000000000000000000000000000000000000000000000000000000");
        QVERIFY(!componentmanager_detail::resolveManagedOptiFineMod(
            instance.directory, wrong, reuseResult, QStringLiteral("1.20.1"),
            QStringLiteral("HD_U_I6"), &reuseName, &reuseHash, &reuseError));
        QVERIFY2(reuseError.contains(QStringLiteral("没有提供可用的受管 OptiFine 组合模组")),
                 qPrintable(reuseError));
    }
}

void TestComponentManager::repairRequiresExactComponentMatch()
{
    // 加载器：实例是 Fabric 0.20.1，但下载列表/预览无法确认该构建时，修复不得降级成原版安装。
    {
        Env env;
        const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
        const auto fabric = env.fabricProfile(QStringLiteral("0.20.1"));
        const auto alpha = env.create(QStringLiteral("Fabric 实例"), fabric,
                                      planFor(fabric, QStringLiteral("fabric"), QStringLiteral("0.20.1")));
        const auto beta = env.create(QStringLiteral("实例乙"), vanilla);
        QVERIFY(alpha.isValid());
        QVERIFY(beta.isValid());
        FakeNet net;
        auto installer = makeInstaller(env, net, true);
        net.shared->jsonDelayMs = 60;
        net.bodies->remove(QStringLiteral("https://meta.fabricmc.net/v2/versions/loader/1.20.1/0.20.1/profile/json"));
        ComponentManager manager;
        manager.setStore(env.store.get());
        manager.setInstaller(installer.get());
        QSignalSpy finished(installer.get(), &DownloadController::installFinished);
        QSignalSpy cancelled(&manager, &ComponentManager::cancelled);
        QString selectError;
        QVERIFY(env.store->select(beta.id, &selectError));
        QVERIFY2(manager.action(alpha.id, QStringLiteral("repair"), QString(), QString()), qPrintable(manager.error()));
        QTRY_VERIFY_WITH_TIMEOUT(!manager.busy(), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(!installer->installing(), 20000);
        QCOMPARE(finished.count(), 0); // 不得启动安装
        QVERIFY2(manager.error().size() > 0, "无法确认精确组件时必须说明原因");
        QVERIFY(manager.error().contains(QStringLiteral("未开始修复"))
                || manager.error().contains(QStringLiteral("不能安装")));
        QVERIFY(manager.activeId().size() == 0);
        QCOMPARE(cancelled.count(), 0);
        const auto after = env.store->instance(alpha.id);
        QCOMPARE(after.components.loader, QStringLiteral("fabric"));
        QCOMPARE(after.components.loaderVersion, QStringLiteral("0.20.1"));
        QVERIFY(after.components.optiFine.size() == 0);
        QCOMPARE(cleanPath(after.versionDirectory), cleanPath(fabric));
        QVERIFY(!after.hasPreviousComponents);
        QCOMPARE(env.store->selected().id, beta.id);
        QVERIFY2(manager.beginInstall(beta.id), qPrintable(manager.error()));
        manager.endInstall(beta.id);
        QVERIFY(manager.activeId().size() == 0);
    }
    // OptiFine：实例是独立 OptiFine HD_U_I6，官方下载列表不可用时修复不得改用原版。
    {
        Env env;
        const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
        const auto optiFine = env.optiFineProfile(QStringLiteral("HD_U_I6"));
        const auto alpha = env.create(QStringLiteral("OptiFine 实例"), optiFine,
                                      planFor(optiFine, QString(), QString(), QStringLiteral("HD_U_I6")));
        const auto beta = env.create(QStringLiteral("实例乙"), vanilla);
        QVERIFY(alpha.isValid());
        QVERIFY(beta.isValid());
        FakeNet net;
        auto installer = makeInstaller(env, net, true);
        net.shared->jsonDelayMs = 60;
        net.bodies->remove(optiFineDownloadsUrl().toString());
        ComponentManager manager;
        manager.setStore(env.store.get());
        manager.setInstaller(installer.get());
        QSignalSpy finished(installer.get(), &DownloadController::installFinished);
        QSignalSpy cancelled(&manager, &ComponentManager::cancelled);
        QString selectError;
        QVERIFY(env.store->select(beta.id, &selectError));
        QVERIFY2(manager.action(alpha.id, QStringLiteral("repair"), QString(), QString()), qPrintable(manager.error()));
        QTRY_VERIFY_WITH_TIMEOUT(!manager.busy(), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(!installer->installing(), 20000);
        QCOMPARE(finished.count(), 0); // 不得改用原版安装
        QVERIFY2(manager.error().size() > 0, "无法确认精确 OptiFine 时必须说明原因");
        QVERIFY(manager.error().contains(QStringLiteral("未开始修复"))
                || manager.error().contains(QStringLiteral("不能安装")));
        QVERIFY(manager.activeId().size() == 0);
        QCOMPARE(cancelled.count(), 0);
        const auto after = env.store->instance(alpha.id);
        QCOMPARE(after.components.optiFine, QStringLiteral("HD_U_I6"));
        QCOMPARE(after.components.loader, QStringLiteral("none"));
        QCOMPARE(cleanPath(after.versionDirectory), cleanPath(optiFine));
        QVERIFY(!after.hasPreviousComponents);
        QCOMPARE(env.store->selected().id, beta.id);
        QVERIFY2(manager.beginInstall(beta.id), qPrintable(manager.error()));
        manager.endInstall(beta.id);
        QVERIFY(manager.activeId().size() == 0);
    }
}

// 未打开安装面板的行操作冲突按稳定实例 id 归属：B 不展示、不采用、不清除 A 的冲突与候选，
// B 的错误消息不挤进 A 的候选说明，且不阻塞 B 正常打开自己的安装面板。
void TestComponentManager::standaloneConflictBoundToOwner()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto fabric = env.fabricProfile(QStringLiteral("0.20.1"));
    env.forgeProfile(QStringLiteral("47.2.18"));
    env.neoForgeProfile(QStringLiteral("47.1.56"));
    env.optiFineProfile(QStringLiteral("HD_U_I6"));
    components::Plan aPlan = planFor(fabric, QStringLiteral("fabric"), QStringLiteral("0.20.1"));
    aPlan.disabledOptiFine = QStringLiteral("HD_U_I6");
    const auto alpha = env.create(QStringLiteral("实例甲"), fabric, aPlan);
    const auto beta = env.create(QStringLiteral("实例乙"), vanilla, planFor(vanilla));
    const auto gamma = env.create(QStringLiteral("实例丙"), fabric, aPlan);
    QVERIFY(alpha.isValid() && beta.isValid() && gamma.isValid());
    FakeNet net;
    auto installer = makeInstaller(env, net);
    ComponentManager manager;
    manager.setStore(env.store.get());
    manager.setInstaller(installer.get());
    QSignalSpy alternativesSpy(&manager, &ComponentManager::alternativesChanged);

    // 甲在未打开安装面板时触发行操作冲突：冲突与候选明确归属甲，activeId 仍为空。
    QVERIFY(!manager.action(alpha.id, QStringLiteral("toggle"), QStringLiteral("optifine"), QString()));
    QVERIFY(manager.activeId().isEmpty());
    const QString alphaReason = manager.error();
    QVERIFY(!alphaReason.isEmpty());
    const QVariantList alphaCandidates = manager.alternatives();
    QVERIFY2(alphaCandidates.size() >= 4, qPrintable(QString::number(alphaCandidates.size())));
    QCOMPARE(manager.alternativesOwnerId(), alpha.id);
    QCOMPARE(manager.conflictOwnerId(), alpha.id);
    QCOMPARE(manager.conflictReason(), alphaReason);

    // 乙开启自己的安装面板不被甲的冲突阻塞；甲的冲突与候选不被清除，乙按自己的组件预选。
    QVERIFY2(manager.beginInstall(beta.id), qPrintable(manager.error()));
    QCOMPARE(manager.activeId(), beta.id);
    QCOMPARE(manager.alternativesOwnerId(), alpha.id);
    QCOMPARE(manager.conflictOwnerId(), alpha.id);
    QCOMPARE(manager.conflictReason(), alphaReason);
    QCOMPARE(manager.alternatives(), alphaCandidates);
    QVERIFY2(waitPrefilled(*installer, QStringLiteral("1.20.1"), false), qPrintable(installer->loaderStatus()));
    QCOMPARE(installer->loaderSelection().kind, LoaderKind::None);
    QVERIFY(!installer->optiFineSelection().enabled);
    QVERIFY(installer->optiFineSelection().build.isEmpty());
    QVERIFY(installer->optiFineSelection().packagePath.isEmpty());
    // 乙不能用 chooseAlternative 套用甲的候选：索引合法也拒绝，安装器选择保持不变。
    QVERIFY(!manager.chooseAlternative(beta.id, 0));
    QVERIFY(manager.error().contains(QStringLiteral("属于该实例")) || manager.error().contains(QStringLiteral("没有属于")));
    QCOMPARE(installer->loaderSelection().kind, LoaderKind::None);
    QVERIFY(!installer->optiFineSelection().enabled);
    QCOMPARE(manager.alternatives(), alphaCandidates);
    QCOMPARE(manager.alternativesOwnerId(), alpha.id);
    manager.endInstall(beta.id);
    QVERIFY(manager.activeId().isEmpty());

    // 乙的失败消息、只读刷新与候选查询不得挤掉/清除甲的冲突说明与候选。
    QVERIFY(!manager.action(beta.id, QStringLiteral("toggle"), QStringLiteral("optifine"), QString()));
    QVERIFY2(manager.error().contains(QStringLiteral("OptiFine")), qPrintable(manager.error()));
    QCOMPARE(manager.errorOwnerId(), beta.id);
    QCOMPARE(manager.conflictOwnerId(), alpha.id);
    QCOMPARE(manager.conflictReason(), alphaReason);
    QCOMPARE(manager.alternatives(), alphaCandidates);
    QCOMPARE(manager.alternativesOwnerId(), alpha.id);
    QVERIFY(!manager.offerAlternatives(beta.id));
    QCOMPARE(manager.conflictOwnerId(), alpha.id);
    QCOMPARE(manager.conflictReason(), alphaReason);
    QCOMPARE(manager.alternatives(), alphaCandidates);
    QCOMPARE(manager.alternativesOwnerId(), alpha.id);
    QVERIFY(manager.action(beta.id, QStringLiteral("reload"), QString(), QString()));
    QCOMPARE(manager.alternatives(), alphaCandidates);
    QCOMPARE(manager.conflictOwnerId(), alpha.id);
    QVERIFY(!env.store->instance(alpha.id).hasPreviousComponents);

    // 另一个实例自己触发冲突时同样不得抢占/清除甲的冲突与候选；甲的说明不被丙的原因替换。
    QVERIFY(!manager.action(gamma.id, QStringLiteral("toggle"), QStringLiteral("optifine"), QString()));
    QCOMPARE(manager.errorOwnerId(), gamma.id);
    QCOMPARE(manager.conflictOwnerId(), alpha.id);
    QCOMPARE(manager.conflictReason(), alphaReason);
    QCOMPARE(manager.alternatives(), alphaCandidates);
    QCOMPARE(manager.alternativesOwnerId(), alpha.id);
    QVERIFY(!manager.offerAlternatives(gamma.id));
    QCOMPARE(manager.conflictOwnerId(), alpha.id);
    QCOMPARE(manager.conflictReason(), alphaReason);
    QCOMPARE(manager.alternatives(), alphaCandidates);
    QCOMPARE(manager.alternativesOwnerId(), alpha.id);

    // 乙再次调用 chooseAlternative 仍被拒绝且不改安装器；甲可以正常采用自己的候选。
    QVERIFY(!manager.chooseAlternative(beta.id, 0));
    QCOMPARE(installer->loaderSelection().kind, LoaderKind::None);
    QCOMPARE(manager.alternatives(), alphaCandidates);
    QCOMPARE(manager.alternativesOwnerId(), alpha.id);
    QVERIFY(manager.offerAlternatives(alpha.id));
    QCOMPARE(manager.alternativesOwnerId(), alpha.id);
    QCOMPARE(manager.conflictOwnerId(), alpha.id);
    QVERIFY2(manager.chooseAlternative(alpha.id, 0), qPrintable(manager.error()));
    QCOMPARE(manager.activeId(), alpha.id);
    QCOMPARE(manager.alternatives().size(), 0);
    QVERIFY(manager.alternativesOwnerId().isEmpty());
    QVERIFY(manager.conflictOwnerId().isEmpty());
    // 采用候选只调整安装选择，不写实例、不写回滚历史；关闭会话后可正常释放。
    QVERIFY(!env.store->instance(alpha.id).hasPreviousComponents);
    QCOMPARE(env.store->instance(alpha.id).components.loader, QStringLiteral("fabric"));
    manager.endInstall(alpha.id);
    QVERIFY(manager.activeId().isEmpty());
    QVERIFY(!manager.offerAlternatives(beta.id));
    QVERIFY(manager.beginInstall(beta.id));
    manager.endInstall(beta.id);
    QVERIFY(manager.activeId().isEmpty());
    QVERIFY(alternativesSpy.count() >= 1);
}

// 复用共享 versionInstaller 的同游戏版本场景：A 选过 OptiFine 与本地包但未应用，关闭 A 后 B/C
// 必须完全按自己的组件预选，清理遗留 OptiFine 构建与包路径；不误删 B 的有效选择、不改实例索引/回滚历史。
void TestComponentManager::cleanPreselectAfterForeignOptiFine()
{
    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto fabric = env.fabricProfile(QStringLiteral("0.20.1"));
    const auto optiFine = env.optiFineProfile(QStringLiteral("HD_U_I6"));
    const auto alpha = env.create(QStringLiteral("OptiFine 实例"), optiFine,
                                  planFor(optiFine, QString(), QString(), QStringLiteral("HD_U_I6")));
    const auto beta = env.create(QStringLiteral("Fabric 实例"), fabric,
                                 planFor(fabric, QStringLiteral("fabric"), QStringLiteral("0.20.1")));
    const auto gamma = env.create(QStringLiteral("原版实例"), vanilla, planFor(vanilla));
    QVERIFY(alpha.isValid() && beta.isValid() && gamma.isValid());
    FakeNet net;
    auto installer = makeInstaller(env, net);
    ComponentManager manager;
    manager.setStore(env.store.get());
    manager.setInstaller(installer.get());
    QSignalSpy changed(&manager, &ComponentManager::changed);

    // 甲（同游戏版本 1.20.1）在面板里选好 OptiFine 与本地安装包但未应用，然后关闭会话。
    QVERIFY2(manager.beginInstall(alpha.id), qPrintable(manager.error()));
    QVERIFY2(waitPrefilled(*installer, QStringLiteral("1.20.1"), true), qPrintable(installer->loaderStatus()));
    QVERIFY(installer->optiFineSelection().enabled);
    QCOMPARE(installer->optiFineSelection().build, QStringLiteral("HD_U_I6"));
    const QString packagePath = env.temp.filePath(QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar"));
    writeBytes(packagePath, QByteArray("not-a-real-package"));
    installer->selectOptiFinePackage(packagePath);
    QCOMPARE(installer->optiFineSelection().packagePath, packagePath);
    QVERIFY(!installer->optiFinePackageProblem().isEmpty());
    manager.endInstall(alpha.id);
    QVERIFY(manager.activeId().isEmpty());
    QCOMPARE(installer->optiFineSelection().packagePath, packagePath);
    const auto alphaBefore = env.store->instance(alpha.id);

    // 乙（只装 Fabric 加载器、不启用 OptiFine）：按乙自己的组件预选，清掉甲遗留的 OptiFine 构建与包路径。
    const auto betaBefore = env.store->instance(beta.id);
    QVERIFY2(manager.beginInstall(beta.id), qPrintable(manager.error()));
    QCOMPARE(manager.activeId(), beta.id);
    QVERIFY(installer->optiFineSelection().packagePath.isEmpty());
    QVERIFY(!installer->optiFineSelection().enabled);
    QVERIFY(installer->optiFineSelection().build.isEmpty());
    QVERIFY(installer->optiFinePackageProblem().isEmpty());
    QVERIFY2(waitPrefilled(*installer, QStringLiteral("1.20.1"), false), qPrintable(installer->loaderStatus()));
    QCOMPARE(installer->selectedVersionId(), QStringLiteral("1.20.1"));
    QCOMPARE(installer->loaderSelection().kind, LoaderKind::Fabric);
    QCOMPARE(installer->loaderSelection().build, QStringLiteral("0.20.1"));
    QVERIFY(!installer->optiFineSelection().enabled);
    QVERIFY(installer->optiFineSelection().build.isEmpty());
    QVERIFY(installer->optiFineSelection().packagePath.isEmpty());
    // 不得误删乙的有效选择、改实例索引或写回滚历史。
    const auto betaAfter = env.store->instance(beta.id);
    QCOMPARE(betaAfter.components.loader, QStringLiteral("fabric"));
    QCOMPARE(betaAfter.components.loaderVersion, QStringLiteral("0.20.1"));
    QVERIFY(betaAfter.components.optiFine.isEmpty());
    QCOMPARE(cleanPath(betaAfter.versionDirectory), cleanPath(betaBefore.versionDirectory));
    QCOMPARE(cleanPath(betaAfter.versionDirectory), cleanPath(fabric));
    QCOMPARE(betaAfter.components.versionDirectory, betaBefore.components.versionDirectory);
    QVERIFY(!betaAfter.hasPreviousComponents);
    QCOMPARE(changed.count(), 0);
    manager.endInstall(beta.id);
    QVERIFY(manager.activeId().isEmpty());

    // 丙（原版、不启用 OptiFine）：同样不继承甲残留的 OptiFine 构建与包路径。
    QVERIFY2(manager.beginInstall(gamma.id), qPrintable(manager.error()));
    QVERIFY(installer->optiFineSelection().packagePath.isEmpty());
    QVERIFY(!installer->optiFineSelection().enabled);
    QVERIFY2(waitPrefilled(*installer, QStringLiteral("1.20.1"), false), qPrintable(installer->loaderStatus()));
    QCOMPARE(installer->loaderSelection().kind, LoaderKind::None);
    QVERIFY(!installer->optiFineSelection().enabled);
    QVERIFY(installer->optiFineSelection().build.isEmpty());
    QVERIFY(installer->optiFineSelection().packagePath.isEmpty());
    QVERIFY(!env.store->instance(gamma.id).hasPreviousComponents);
    manager.endInstall(gamma.id);
    QVERIFY(manager.activeId().isEmpty());

    // 甲自己的组件、实例索引与回滚历史未被其他实例的预选改动。
    const auto alphaAfter = env.store->instance(alpha.id);
    QCOMPARE(alphaAfter.components.optiFine, QStringLiteral("HD_U_I6"));
    QCOMPARE(alphaAfter.components.loader, QStringLiteral("none"));
    QVERIFY(!alphaAfter.hasPreviousComponents);
    QCOMPARE(cleanPath(alphaAfter.versionDirectory), cleanPath(alphaBefore.versionDirectory));
}

// 语言热切换：只重译既有状态/冲突/候选并经只读信号通知界面；不重跑安装、不改选择/归属/实例数据。
void TestComponentManager::languageSwitchRetranslatesStateWithoutBusinessChanges()
{
    RestoreChineseLanguage restore;
    QString error;
    QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));

    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    components::Plan alphaPlan = planFor(vanilla);
    alphaPlan.disabledOptiFine = QStringLiteral("HD_U_I6");
    const auto alpha = env.create(QStringLiteral("实例甲"), vanilla, alphaPlan);
    const auto beta = env.create(QStringLiteral("实例乙"), vanilla, planFor(vanilla));
    QVERIFY(alpha.isValid() && beta.isValid());

    FakeNet net;
    auto installer = makeInstaller(env, net);
    ComponentManager manager;
    manager.setStore(env.store.get());
    manager.setInstaller(installer.get());

    // 甲：未安装独立 OptiFine 目录时尝试启用已禁用项 → 稳定键冲突原因，归属甲。
    QVERIFY(!manager.action(alpha.id, QStringLiteral("toggle"), QStringLiteral("optifine"), QString()));
    QCOMPARE(manager.errorOwnerId(), alpha.id);
    QCOMPARE(manager.statusOwnerId(), alpha.id);
    QCOMPARE(manager.conflictOwnerId(), alpha.id);
    QCOMPARE(manager.alternativesOwnerId(), alpha.id);
    const QString alphaReasonZh = manager.conflictReason();
    QVERIFY2(alphaReasonZh.contains(QStringLiteral("独立 OptiFine")), qPrintable(alphaReasonZh));
    const QVariantList alternativesZh = manager.alternatives();
    QVERIFY2(!alternativesZh.isEmpty(), "conflict should offer compatible candidates");
    QVERIFY2(alternativesZh.first().toMap().value(QStringLiteral("title")).toString().contains(QStringLiteral("OptiFine")),
             qPrintable(alternativesZh.first().toMap().value(QStringLiteral("title")).toString()));
    const QVariantMap conflictMessage = manager.conflictReasonMessage();
    const qint64 conflictToken = conflictMessage.value(QStringLiteral("token")).toLongLong();
    QVERIFY(conflictToken > 0);
    QCOMPARE(manager.messageText(conflictToken), alphaReasonZh);

    // 乙：另一个实例自己的失败只归属乙，不抢占甲的冲突与候选。
    QVERIFY(!manager.action(beta.id, QStringLiteral("toggle"), QStringLiteral("minecraft"), QString()));
    QCOMPARE(manager.errorOwnerId(), beta.id);
    QCOMPARE(manager.statusOwnerId(), beta.id);
    QCOMPARE(manager.conflictOwnerId(), alpha.id);
    QCOMPARE(manager.alternativesOwnerId(), alpha.id);
    QCOMPARE(manager.conflictReason(), alphaReasonZh);
    QCOMPARE(manager.alternatives(), alternativesZh);
    const QString betaErrorZh = manager.error();
    QVERIFY2(betaErrorZh.contains(QStringLiteral("基础 Minecraft")), qPrintable(betaErrorZh));
    const QVariantMap errorMessage = manager.errorMessage();
    const qint64 errorToken = errorMessage.value(QStringLiteral("token")).toLongLong();
    QVERIFY(errorToken > 0);
    QCOMPARE(manager.messageText(errorToken), betaErrorZh);
    const qint64 statusToken = manager.statusMessage().value(QStringLiteral("token")).toLongLong();
    QVERIFY(statusToken > 0);
    const QString infoLoaderNameZh = rowOf(manager.info(alpha.id), QStringLiteral("loader")).value(QStringLiteral("name")).toString();
    QVERIFY2(infoLoaderNameZh.contains(QStringLiteral("加载器")), qPrintable(infoLoaderNameZh));

    // 记录切换前的业务状态：安装器选择、实例索引字节、活动会话/忙碌状态。
    const QString selectedVersionBefore = installer->selectedVersionId();
    const LoaderSelection loaderBefore = installer->loaderSelection();
    const OptiFineSelection optiFineBefore = installer->optiFineSelection();
    const QByteArray indexBefore = readBytes(env.indexFile);
    const auto alphaBefore = env.store->instance(alpha.id);
    const auto betaBefore = env.store->instance(beta.id);

    QSignalSpy errorSpy(&manager, &ComponentManager::errorChanged);
    QSignalSpy statusSpy(&manager, &ComponentManager::statusChanged);
    QSignalSpy conflictSpy(&manager, &ComponentManager::conflictReasonChanged);
    QSignalSpy alternativesSpy(&manager, &ComponentManager::alternativesChanged);
    QSignalSpy retranslatedSpy(&manager, &ComponentManager::retranslated);
    QSignalSpy changedSpy(&manager, &ComponentManager::changed);
    QSignalSpy busySpy(&manager, &ComponentManager::busyChanged);
    QSignalSpy activeSpy(&manager, &ComponentManager::activeIdChanged);
    QSignalSpy errorOwnerSpy(&manager, &ComponentManager::errorOwnerIdChanged);
    QSignalSpy statusOwnerSpy(&manager, &ComponentManager::statusOwnerIdChanged);
    QSignalSpy conflictOwnerSpy(&manager, &ComponentManager::conflictOwnerIdChanged);
    QSignalSpy alternativesOwnerSpy(&manager, &ComponentManager::alternativesOwnerIdChanged);

    QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));

    // 只读通知：已保存状态/冲突/候选都发出刷新信号，但没有业务终态/忙碌/会话题/归属变化。
    QVERIFY(errorSpy.count() >= 1);
    QVERIFY(statusSpy.count() >= 1);
    QVERIFY(conflictSpy.count() >= 1);
    QVERIFY(alternativesSpy.count() >= 1);
    QVERIFY(retranslatedSpy.count() >= 1);
    QCOMPARE(changedSpy.count(), 0);
    QCOMPARE(busySpy.count(), 0);
    QCOMPARE(activeSpy.count(), 0);
    QCOMPARE(errorOwnerSpy.count(), 0);
    QCOMPARE(statusOwnerSpy.count(), 0);
    QCOMPARE(conflictOwnerSpy.count(), 0);
    QCOMPARE(alternativesOwnerSpy.count(), 0);

    // 归属保持不变；状态/错误/冲突原因/候选/行标题都按当前语言重渲染。
    QCOMPARE(manager.errorOwnerId(), beta.id);
    QCOMPARE(manager.statusOwnerId(), beta.id);
    QCOMPARE(manager.conflictOwnerId(), alpha.id);
    QCOMPARE(manager.alternativesOwnerId(), alpha.id);
    const QString betaErrorEn = i18n::translate(QStringLiteral("components.error.minecraft_required"));
    QCOMPARE(manager.error(), betaErrorEn);
    QCOMPARE(manager.status(), betaErrorEn);
    QCOMPARE(manager.messageText(errorToken), betaErrorEn);
    QCOMPARE(manager.messageText(statusToken), betaErrorEn);
    QCOMPARE(manager.errorMessage().value(QStringLiteral("text")).toString(), betaErrorEn);

    const QString alphaReasonEn = i18n::translate(QStringLiteral("components.error.standalone_optifine_not_installed"))
        .arg(QStringLiteral("HD_U_I6"));
    QCOMPARE(manager.conflictReason(), alphaReasonEn);
    QCOMPARE(manager.messageText(conflictToken), alphaReasonEn);
    QVERIFY(manager.conflictReason() != alphaReasonZh);
    const QVariantList alternativesEn = manager.alternatives();
    QCOMPARE(alternativesEn.size(), alternativesZh.size());
    QVERIFY(alternativesEn != alternativesZh);
    bool foundStandalone = false;
    for (const auto &value : alternativesEn) {
        if (value.toMap().value(QStringLiteral("title")).toString().contains(QStringLiteral("standalone")))
            foundStandalone = true;
    }
    QVERIFY2(foundStandalone, "standalone candidate should be re-rendered in English");

    const QString loaderNameEn = i18n::translate(QStringLiteral("components.row.loader.name"));
    QCOMPARE(rowOf(manager.info(alpha.id), QStringLiteral("loader")).value(QStringLiteral("name")).toString(), loaderNameEn);
    QVERIFY(loaderNameEn != infoLoaderNameZh);

    // 不重跑安装、不重置选择、不重选实例、不写实例索引。
    QVERIFY(!manager.busy());
    QVERIFY(manager.activeId().isEmpty());
    QCOMPARE(installer->selectedVersionId(), selectedVersionBefore);
    QCOMPARE(installer->loaderSelection().kind, loaderBefore.kind);
    QCOMPARE(installer->loaderSelection().build, loaderBefore.build);
    QCOMPARE(installer->optiFineSelection().enabled, optiFineBefore.enabled);
    QCOMPARE(installer->optiFineSelection().build, optiFineBefore.build);
    QCOMPARE(installer->optiFineSelection().packagePath, optiFineBefore.packagePath);
    QVERIFY(!installer->installing());
    QCOMPARE(readBytes(env.indexFile), indexBefore);
    const auto alphaAfter = env.store->instance(alpha.id);
    const auto betaAfter = env.store->instance(beta.id);
    QCOMPARE(alphaAfter.components.loader, alphaBefore.components.loader);
    QCOMPARE(alphaAfter.components.optiFine, alphaBefore.components.optiFine);
    QCOMPARE(betaAfter.components.loader, betaBefore.components.loader);
    QVERIFY(!alphaAfter.hasPreviousComponents);
    QVERIFY(!betaAfter.hasPreviousComponents);

    // 切回中文：归属仍不变，已有保留 token 同样按当前语言重渲染。
    QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
    QCOMPARE(manager.errorOwnerId(), beta.id);
    QCOMPARE(manager.statusOwnerId(), beta.id);
    QCOMPARE(manager.conflictOwnerId(), alpha.id);
    QCOMPARE(manager.alternativesOwnerId(), alpha.id);
    QCOMPARE(manager.error(), betaErrorZh);
    QCOMPARE(manager.messageText(errorToken), betaErrorZh);
    QCOMPARE(manager.conflictReason(), alphaReasonZh);
    QCOMPARE(manager.messageText(conflictToken), alphaReasonZh);
    QCOMPARE(manager.alternatives(), alternativesZh);
    QCOMPARE(changedSpy.count(), 0);
    QCOMPARE(busySpy.count(), 0);
}

// 语言切换也重译已计算的兼容候选（标题/描述）并保留冲突/候选归属；不重置选择、不重跑安装。
void TestComponentManager::languageSwitchRetranslatesAlternativesWithoutResetting()
{
    RestoreChineseLanguage restore;
    QString error;
    QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));

    Env env;
    const auto vanilla = env.writeVanilla(QStringLiteral("1.20.1"));
    const auto fabric = env.fabricProfile(QStringLiteral("0.20.1"));
    env.optiFineProfile(QStringLiteral("HD_U_I6"));
    components::Plan fabricPlan = planFor(fabric, QStringLiteral("fabric"), QStringLiteral("0.20.1"));
    fabricPlan.disabledOptiFine = QStringLiteral("HD_U_I6");
    const auto alpha = env.create(QStringLiteral("实例甲"), fabric, fabricPlan);
    QVERIFY(alpha.isValid());
    ComponentManager manager;
    manager.setStore(env.store.get());

    QVERIFY(!manager.action(alpha.id, QStringLiteral("toggle"), QStringLiteral("optifine"), QString()));
    QCOMPARE(manager.conflictOwnerId(), alpha.id);
    QCOMPARE(manager.alternativesOwnerId(), alpha.id);
    const QVariantList alternativesZh = manager.alternatives();
    QVERIFY2(alternativesZh.size() >= 4, qPrintable(QString::number(alternativesZh.size())));
    QVERIFY2(alternativesZh.first().toMap().value(QStringLiteral("title")).toString().contains(QStringLiteral("OptiFine")),
             qPrintable(alternativesZh.first().toMap().value(QStringLiteral("title")).toString()));
    const QByteArray indexBefore = readBytes(env.indexFile);

    QSignalSpy conflictSpy(&manager, &ComponentManager::conflictReasonChanged);
    QSignalSpy alternativesSpy(&manager, &ComponentManager::alternativesChanged);
    QSignalSpy changedSpy(&manager, &ComponentManager::changed);
    QSignalSpy ownerSpy(&manager, &ComponentManager::conflictOwnerIdChanged);
    QSignalSpy alternativesOwnerSpy(&manager, &ComponentManager::alternativesOwnerIdChanged);

    QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
    QVERIFY(conflictSpy.count() >= 1);
    QVERIFY(alternativesSpy.count() >= 1);
    QCOMPARE(changedSpy.count(), 0);
    QCOMPARE(ownerSpy.count(), 0);
    QCOMPARE(alternativesOwnerSpy.count(), 0);
    QCOMPARE(manager.conflictOwnerId(), alpha.id);
    QCOMPARE(manager.alternativesOwnerId(), alpha.id);
    const QVariantList alternativesEn = manager.alternatives();
    QCOMPARE(alternativesEn.size(), alternativesZh.size());
    QVERIFY(alternativesEn != alternativesZh);
    bool foundKeepLoader = false;
    for (const auto &value : alternativesEn) {
        if (value.toMap().value(QStringLiteral("title")).toString().contains(QStringLiteral("Reserve")))
            foundKeepLoader = true;
    }
    QVERIFY2(foundKeepLoader, "keep-loader candidate should be re-rendered in English");
    QCOMPARE(readBytes(env.indexFile), indexBefore);

    // 切回中文：候选与归属恢复中文渲染，仍无业务变更。
    QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
    QCOMPARE(manager.alternativesOwnerId(), alpha.id);
    QCOMPARE(manager.conflictOwnerId(), alpha.id);
    QCOMPARE(manager.alternatives(), alternativesZh);
    QCOMPARE(changedSpy.count(), 0);
}

int main(int argc, char **argv)
{
    // 隔离：临时 HOME/XDG 与固定语言；语言切换测试不读写真实用户目录。
    qputenv("LC_ALL", "zh_CN.UTF-8");
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir home;
    if (!home.isValid()) {
        fprintf(stderr, "tst_componentmanager: 无法创建临时 HOME\n");
        return 2;
    }
    const QString homePath = home.path();
    if (!QDir().mkpath(homePath + QStringLiteral("/share"))
        || !QDir().mkpath(homePath + QStringLiteral("/config"))
        || !QDir().mkpath(homePath + QStringLiteral("/cache"))
        || !QDir().mkpath(homePath + QStringLiteral("/state"))) {
        fprintf(stderr, "tst_componentmanager: 无法初始化临时 XDG 目录\n");
        return 2;
    }
    qputenv("HOME", homePath.toUtf8());
    qputenv("XDG_DATA_HOME", (homePath + QStringLiteral("/share")).toUtf8());
    qputenv("XDG_CONFIG_HOME", (homePath + QStringLiteral("/config")).toUtf8());
    qputenv("XDG_CACHE_HOME", (homePath + QStringLiteral("/cache")).toUtf8());
    qputenv("XDG_STATE_HOME", (homePath + QStringLiteral("/state")).toUtf8());

    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName(
        QStringLiteral("tst_componentmanager_%1").arg(QCoreApplication::applicationPid()));

    TestComponentManager tests;
    const int rc = QTest::qExec(&tests, argc, argv);

    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!appData.isEmpty()) QDir(appData).removeRecursively();
    return rc;
}

#include "tst_componentmanager.moc"
