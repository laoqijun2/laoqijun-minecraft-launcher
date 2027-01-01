// QML 外壳与下载页的 offscreen 测试（工单 04）：
//  - 外壳：单窗口/导航/按需加载/占位/关闭确认/引导显示与重开；
//  - 下载页：版本分区折叠与搜索、空态、选中版本详情、加载器与 OptiFine 选择、安装清单五组、
//    确认对话框、进度/取消续传/失败恢复/完成后启动入口、其他下载占位；
//  - 安装流程走真实 DownloadController::installVersion（真实下载引擎），仅网络取数用假 CatalogFetch/DownloadFetch。
#include "appcontroller.h"
#include "gamedirectorycontroller.h"
#include "instances.h"
#include "downloadcontroller.h"
#include "i18n.h"
#include "installgroups.h"
#include "onboarding.h"
#include "optifinemeta.h"
#include "versionlistmodel.h"
#include "versionmeta.h"
#include "versiontypes.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QGuiApplication>
#include <QUrl>
#include <QVariantList>
#include <QWindow>

#include <functional>
#include <memory>

namespace {

QByteArray digest(const QByteArray &data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex();
}

void writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return;
    file.write(bytes);
    file.close();
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

bool waitFor(const std::function<bool()> &condition, int timeoutMs = 15000)
{
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > timeoutMs) return false;
        QTest::qWait(20);
    }
    return true;
}

QString fixturesRoot()
{
    static const QString anchor = QFINDTESTDATA("fixtures/fabric/loader-list-1.20.1.json");
    return QFileInfo(QFileInfo(anchor).absolutePath()).absolutePath();
}

QByteArray fixtureFile(const QString &group, const QString &name)
{
    return readFile(fixturesRoot() + QLatin1Char('/') + group + QLatin1Char('/') + name);
}

QString fixturePath(const QString &relative)
{
    return fixturesRoot() + QLatin1Char('/') + relative;
}

QJsonObject downloadEntry(const QUrl &url, const QByteArray &content, const QString &path = {})
{
    QJsonObject entry{{QString("url"), url.toString()},
                      {QString("sha1"), QString::fromLatin1(digest(content))},
                      {QString("size"), content.size()}};
    if (!path.isEmpty()) entry.insert(QString("path"), path);
    return entry;
}

// 假网络：版本清单/版本描述/加载器元数据走 catalogFetch，游戏文件走 downloadFetch。
// 支持慢速下载（用于在途进度与取消续传）、校验损坏（用于失败恢复）与 Range 续传。
// 后台取数（QtConcurrent）可能晚于 Sample 结束才收尾：取数回调捕获由 shared_ptr 持有的共享状态，
// 不在回调里保存 FakeNet 的裸 this；Sample/FakeNet 析构后仍在途的取数只访问这份状态，不会悬空。
struct FakeNetState {
    mutable QMutex mutex;
    QHash<QString, QByteArray> bodies;
    mutable QHash<QString, int> slowTimes;
    mutable QHash<QString, int> slowTotalMs;
    mutable QHash<QString, int> corruptTimes;
    mutable QHash<QString, QVector<qint64>> resumeOffsets;
};

class FakeNet {
public:
    std::shared_ptr<FakeNetState> state = std::make_shared<FakeNetState>();
    QMutex &mutex = state->mutex;
    QHash<QString, QByteArray> &bodies = state->bodies;
    QHash<QString, int> &slowTimes = state->slowTimes;
    QHash<QString, int> &slowTotalMs = state->slowTotalMs;
    QHash<QString, int> &corruptTimes = state->corruptTimes;
    QHash<QString, QVector<qint64>> &resumeOffsets = state->resumeOffsets;

    CatalogFetch catalogFetch() const
    {
        const auto shared = state;
        return [shared](const QUrl &url, QByteArray *body, QString *error) {
            const auto key = url.toString();
            QMutexLocker lock(&shared->mutex);
            if (!shared->bodies.contains(key)) {
                *error = QString("HTTP 404：") + key;
                return false;
            }
            *body = shared->bodies.value(key);
            return true;
        };
    }

    DownloadFetch downloadFetch() const
    {
        const auto shared = state;
        return [shared](const QUrl &url, const DownloadResume &resume, DownloadResponse *response,
                        QString *error) {
            const auto key = url.toString();
            int slowLeft = 0;
            QByteArray content;
            {
                QMutexLocker lock(&shared->mutex);
                shared->resumeOffsets[key].append(resume.offset);
                slowLeft = shared->slowTimes.value(key);
                if (slowLeft > 0) shared->slowTimes[key] = slowLeft - 1;
                content = shared->bodies.value(key);
            }
            const QByteArray etag = QByteArray("etag-") + key.toUtf8();
            if (slowLeft > 0 && !content.isEmpty()) {
                // 慢速下载：分步上报在途字节；取消时返回已收前缀，供引擎保留 .part 断点。
                const int totalMs = shared->slowTotalMs.value(key, 1200);
                const int steps = 6;
                for (int step = 1; step <= steps; ++step) {
                    QThread::msleep(static_cast<unsigned long>(totalMs / steps));
                    const qint64 received = qint64(content.size() - resume.offset) * step / steps;
                    bool abort = false;
                    if (resume.cancel && resume.cancel->isCancelled()) abort = true;
                    if (!abort && resume.onProgress && resume.onProgress(received)) abort = true;
                    if (abort) {
                        response->body = content.mid(resume.offset, received);
                        response->partial = resume.offset > 0;
                        response->validator = etag;
                        response->totalSize = content.size();
                        response->cancelled = true;
                        *error = QString("已取消");
                        return false;
                    }
                }
                response->body = content.mid(resume.offset);
                response->partial = resume.offset > 0;
                response->validator = etag;
                response->totalSize = content.size();
                return true;
            }
            if (!shared->bodies.contains(key)) {
                *error = QString("HTTP 404：") + key;
                return false;
            }
            {
                QMutexLocker lock(&shared->mutex);
                const int corrupt = shared->corruptTimes.value(key);
                if (corrupt > 0) {
                    shared->corruptTimes[key] = corrupt - 1;
                    content = QByteArray(content.size(), 'z');
                }
            }
            const qint64 offset = resume.offset;
            if (offset > 0) {
                if (!resume.validator.isEmpty() && resume.validator != etag) {
                    response->body = content;
                    response->partial = false;
                } else if (offset >= content.size()) {
                    *error = QString("HTTP 416");
                    return false;
                } else {
                    response->body = content.mid(offset);
                    response->partial = true;
                }
            } else {
                response->body = content;
                response->partial = false;
            }
            response->validator = etag;
            response->totalSize = content.size();
            return true;
        };
    }
};

DownloadOptions quickOptions(int retries = 1)
{
    DownloadOptions options;
    options.retries = retries;
    options.retryDelayMs = 0;
    options.sourceSwitchDelayMs = 0;
    options.slowSourceSwitch = false;
    return options;
}

// 与 tests/tst_downloadcontroller.cpp 相同的最小 1.20.1 安装样本：清单覆盖正式版/快照/预发布/候选/
// 远古 Alpha/Beta/愚人节版本；下载文件为可控小内容。
struct Sample {
    QTemporaryDir temp;
    QString installRoot = temp.filePath("managed");
    QString reuseRoot = temp.filePath("existing");
    QString javaRoot = temp.filePath("java");
    QString catalogDir = temp.filePath("catalog");
    QString manifestUrl = QString("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json");
    QString releaseUrl = QString("https://piston-meta.mojang.com/v1/packages/aaaa/1.20.1.json");
    QString snapshotUrl = QString("https://piston-meta.mojang.com/v1/packages/bbbb/24w14a.json");
    QString clientUrl = QString("https://piston-data.mojang.com/v1/objects/cccc/client.jar");
    QString libraryUrl = QString("https://libraries.minecraft.net/com/example/example/1.0/example-1.0.jar");
    QString loggingUrl = QString("https://piston-data.mojang.com/v1/objects/dddd/client-1.12.xml");
    QString indexUrl = QString("https://piston-meta.mojang.com/v1/packages/eeee/5.json");
    QByteArray client = QByteArray("client jar bytes");
    QByteArray library = QByteArray("library jar bytes");
    QByteArray logging = QByteArray("<configuration/>");
    QByteArray assetA = QByteArray("alpha asset");
    QByteArray assetB = QByteArray("beta asset");
    QByteArray indexBody;
    QByteArray releaseBody;
    QByteArray snapshotBody;
    FakeNet network;
    QString systemJava;

    Sample()
    {
        const auto hashA = QString::fromLatin1(digest(assetA));
        const auto hashB = QString::fromLatin1(digest(assetB));
        const auto assetUrl = [](const QString &hash) {
            return QString("https://resources.download.minecraft.net/") + hash.left(2) + QLatin1Char('/') + hash;
        };
        indexBody = QJsonDocument(QJsonObject{{"objects", QJsonObject{
            {"music/a.ogg", QJsonObject{{"hash", hashA}, {"size", assetA.size()}}},
            {"sound/a.ogg", QJsonObject{{"hash", hashA}, {"size", assetA.size()}}},
            {"text/b.txt", QJsonObject{{"hash", hashB}, {"size", assetB.size()}}}}}}).toJson();
        QJsonArray libraries;
        {
            QJsonObject lib;
            lib.insert("name", QString("com.example:example:1.0"));
            lib.insert("downloads", QJsonObject{{"artifact", downloadEntry(QUrl(libraryUrl), library, QString("com/example/example/1.0/example-1.0.jar"))}});
            libraries.append(lib);
        }
        const QJsonObject versionJson{
            {"id", "1.20.1"},
            {"type", "release"},
            {"mainClass", "net.minecraft.client.main.Main"},
            {"arguments", QJsonObject{{"game", QJsonArray{}}, {"jvm", QJsonArray{}}}},
            {"javaVersion", QJsonObject{{"majorVersion", 17}, {"component", "java-runtime-gamma"}}},
            {"downloads", QJsonObject{{"client", downloadEntry(QUrl(clientUrl), client)}}},
            {"libraries", libraries},
            {"assetIndex", QJsonObject{{"id", "5"},
                                        {"sha1", QString::fromLatin1(digest(indexBody))},
                                        {"size", indexBody.size()},
                                        {"url", indexUrl}}},
            {"logging", QJsonObject{{"client", QJsonObject{{"file", QJsonObject{
                {"id", "client-1.12.xml"},
                {"sha1", QString::fromLatin1(digest(logging))},
                {"size", logging.size()},
                {"url", loggingUrl}}}}}}},
        };
        releaseBody = QJsonDocument(versionJson).toJson();
        auto snapshotJson = versionJson;
        snapshotJson.insert("id", "24w14a");
        snapshotJson.insert("type", "snapshot");
        snapshotBody = QJsonDocument(snapshotJson).toJson();
        const auto versionEntry = [](const QString &id, const QString &type, const QString &url,
                                     const QString &time, const QByteArray &body) {
            return QJsonObject{{"id", id}, {"type", type}, {"url", url}, {"releaseTime", time},
                               {"sha1", QString::fromLatin1(digest(body))}};
        };
        const QJsonArray versions{
            versionEntry(QString("26w14a"), QString("snapshot"), QString("https://piston-meta.mojang.com/v1/packages/ffff/26w14a.json"), QString("2026-04-01T12:13:30+00:00"), QByteArray()),
            versionEntry(QString("24w14a"), QString("snapshot"), snapshotUrl, QString("2024-04-03T11:49:39+00:00"), snapshotBody),
            versionEntry(QString("1.21-rc1"), QString("snapshot"), QString("https://piston-meta.mojang.com/v1/packages/ffff/1.21-rc1.json"), QString("2024-06-07T12:00:00+00:00"), QByteArray()),
            versionEntry(QString("1.20.1"), QString("release"), releaseUrl, QString("2023-06-12T13:25:51+00:00"), releaseBody),
            versionEntry(QString("1.20-pre1"), QString("snapshot"), QString("https://piston-meta.mojang.com/v1/packages/ffff/1.20-pre1.json"), QString("2023-05-10T12:19:34+00:00"), QByteArray()),
            versionEntry(QString("15w14a"), QString("snapshot"), QString("https://piston-meta.mojang.com/v1/packages/ffff/15w14a.json"), QString("2015-04-01T07:08:00+00:00"), QByteArray()),
            versionEntry(QString("b1.7.3"), QString("old_beta"), QString("https://piston-meta.mojang.com/v1/packages/ffff/b1.7.3.json"), QString("2011-07-08T12:00:00+00:00"), QByteArray()),
            versionEntry(QString("a1.2.6"), QString("old_alpha"), QString("https://piston-meta.mojang.com/v1/packages/ffff/a1.2.6.json"), QString("2010-12-03T12:00:00+00:00"), QByteArray()),
        };
        const auto manifest = QJsonDocument(QJsonObject{
            {"latest", QJsonObject{{"release", "1.20.1"}, {"snapshot", "24w14a"}}},
            {"versions", versions}}).toJson();
        auto &b = network.bodies;
        b.insert(manifestUrl, manifest);
        b.insert(releaseUrl, releaseBody);
        b.insert(snapshotUrl, snapshotBody);
        b.insert(indexUrl, indexBody);
        b.insert(clientUrl, client);
        b.insert(libraryUrl, library);
        b.insert(loggingUrl, logging);
        b.insert(assetUrl(hashA), assetA);
        b.insert(assetUrl(hashB), assetB);
        makeSystemJava(QString("17.0.2"));
    }

    // 现有游戏目录里已有通过校验的客户端、资源索引与一个资源对象：预览应出现「已可复用」组。
    void prepareReuse()
    {
        writeFile(reuseRoot + QString("/versions/1.20.1/1.20.1.jar"), client);
        const auto hashA = QString::fromLatin1(digest(assetA));
        writeFile(reuseRoot + QString("/assets/objects/") + hashA.left(2) + QLatin1Char('/') + hashA, assetA);
        writeFile(reuseRoot + QString("/assets/indexes/5.json"), indexBody);
    }

    void makeSystemJava(const QString &version)
    {
        const auto jdk = temp.filePath("system-jdk");
        writeFile(jdk + "/bin/java", "#!/bin/sh\n");
        QFile::setPermissions(jdk + "/bin/java", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        writeFile(jdk + "/release",
                  QString("JAVA_VERSION=\"%1\"\nOS_ARCH=\"%2\"\n")
                      .arg(version, mcmeta::nativeArchitecture()).toUtf8());
        systemJava = jdk;
    }

    void addLoaderFixtures()
    {
        const QString fabricList = QString("https://meta.fabricmc.net/v2/versions/loader/1.20.1");
        const QString fabricSingle = fabricList + QString("/0.20.1");
        auto &b = network.bodies;
        b.insert(fabricList, fixtureFile("fabric", "loader-list-1.20.1.json"));
        b.insert(fabricSingle, fixtureFile("fabric", "loader-1.20.1-0.20.1.json"));
        b.insert(fabricSingle + "/profile/json", fixtureFile("fabric", "profile-1.20.1-0.20.1.json"));
        b.insert(QString("https://maven.fabricmc.net/net/fabricmc/intermediary/1.20.1/intermediary-1.20.1.jar.sha1"),
                 fixtureFile("fabric", "intermediary-1.20.1.jar.sha1"));
        b.insert(QString("https://maven.fabricmc.net/net/fabricmc/fabric-loader/0.20.1/fabric-loader-0.20.1.jar.sha1"),
                 fixtureFile("fabric", "fabric-loader-0.20.1.jar.sha1"));
        b.insert(QString("https://meta.quiltmc.org/v3/versions/loader/1.20.1"),
                 fixtureFile("quilt", "loader-list-1.20.1.json"));
        b.insert(QString("https://maven.minecraftforge.net/net/minecraftforge/forge/maven-metadata.xml"),
                 fixtureFile("forge", "maven-metadata.xml"));
        b.insert(QString("https://files.minecraftforge.net/net/minecraftforge/forge/promotions_slim.json"),
                 fixtureFile("forge", "promotions_slim.json"));
        b.insert(optiFineDownloadsUrl().toString(), fixtureFile("optifine", "downloads.html"));
    }

    CatalogSetup catalogSetup(const DownloadSourcePolicy &policy = DownloadSourcePolicy::automatic(DownloadSource::Official)) const
    {
        CatalogSetup setup;
        setup.fetch = network.catalogFetch();
        setup.cache = CatalogCache{catalogDir};
        setup.reuseRoot = reuseRoot;
        setup.source = policy;
        return setup;
    }

    InstallSetup installSetup(const DownloadSourcePolicy &policy = DownloadSourcePolicy::automatic(DownloadSource::Official)) const
    {
        InstallSetup setup;
        setup.fetch = network.catalogFetch();
        setup.download = network.downloadFetch();
        setup.source = policy;
        setup.gameRoot = installRoot;
        setup.javaRoot = javaRoot;
        setup.systemJava = systemJava;
        return setup;
    }

    QString managedFile(const QString &relative) const { return installRoot + QLatin1Char('/') + relative; }
};

// ---- QML 测试辅助 ----

// 在 QML 对象树里查找 objectName。Repeater 与 ListView 的委托项不在 QObject 子树上
//（由 DelegateModel 创建、只挂在可视父项下），所以额外递归扫描 Repeater::itemAt 与
// ListView::itemAtIndex 创建的委托；其余对象照常 findChild。
QObject *findInDelegates(QObject *container, const QString &name);

QObject *find(QObject *root, const QString &name)
{
    if (!root) return nullptr;
    if (QObject *direct = root->findChild<QObject *>(name)) return direct;
    return findInDelegates(root, name);
}

QObject *findInDelegates(QObject *container, const QString &name)
{
    for (QObject *child : container->findChildren<QObject *>()) {
        if (!child->property("count").isValid()) continue;
        const QMetaObject *meta = child->metaObject();
        if (meta->indexOfMethod("itemAt(int)") >= 0) {
            const int count = child->property("count").toInt();
            for (int i = 0; i < count; ++i) {
                QQuickItem *item = nullptr;
                if (!QMetaObject::invokeMethod(child, "itemAt", Q_RETURN_ARG(QQuickItem *, item), Q_ARG(int, i)) || !item)
                    continue;
                if (item->objectName() == name) return item;
                if (QObject *hit = find(item, name)) return hit;
            }
        } else if (meta->indexOfMethod("itemAtIndex(int)") >= 0) {
            const int count = child->property("count").toInt();
            for (int i = 0; i < count; ++i) {
                QQuickItem *item = nullptr;
                if (!QMetaObject::invokeMethod(child, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, item), Q_ARG(int, i)) || !item)
                    continue;
                if (item->objectName() == name) return item;
                if (QObject *hit = find(item, name)) return hit;
            }
        }
    }
    return nullptr;
}

QString objText(QObject *object)
{
    return object ? object->property("text").toString() : QString();
}

bool objVisible(QObject *object)
{
    return object && object->property("visible").toBool();
}

QString objLabel(QObject *object)
{
    return object ? object->property("label").toString() : QString();
}

bool invokeNoArg(QObject *object, const char *method)
{
    return object && QMetaObject::invokeMethod(object, method);
}

bool invokeVariant(QObject *object, const char *method, const QVariant &argument)
{
    return object && QMetaObject::invokeMethod(object, method, Q_ARG(QVariant, argument));
}

// 真实鼠标点击某个 QML 项的中心（用于导航项/版本行/占位卡片的 TapHandler 路径）。
bool clickItem(QObject *root, const QString &name)
{
    auto *window = qobject_cast<QWindow *>(root);
    auto *item = qobject_cast<QQuickItem *>(find(root, name));
    if (!window || !item || !item->isVisible()) return false;
    const QPointF scene = item->mapToScene(QPointF(item->width() / 2.0, item->height() / 2.0));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, scene.toPoint());
    QTest::qWait(30);
    return true;
}

QObject *loadShell(QQmlApplicationEngine &engine, AppController *app, DownloadController *downloads,
                   OnboardingController *launcher, bool needsOnboarding, QObject *settings = nullptr)
{
    if (app) engine.rootContext()->setContextProperty("app", app);
    if (downloads) engine.rootContext()->setContextProperty("downloads", downloads);
    if (launcher) engine.rootContext()->setContextProperty("launcher", launcher);
    if (settings) engine.rootContext()->setContextProperty("settings", settings);
    engine.rootContext()->setContextProperty("needsOnboarding", needsOnboarding);
    engine.rootContext()->setContextProperty("kdeColorScheme", "Breeze");
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty()) return nullptr;
    QObject *root = engine.rootObjects().first();
    // 与 main.cpp 一致：把 QML 主窗口交给 AppController，关闭确认与窗口策略才作用于它。
    if (app) app->setMainWindow(qobject_cast<QWindow *>(root));
    return root;
}

// 每个测试使用独立的临时应用数据/配置目录，避免读写真实 HOME。
struct IsolatedHome {
    QTemporaryDir dir;
    QByteArray oldData;
    QByteArray oldConfig;
    QByteArray oldCache;
    bool hadData = false;
    bool hadConfig = false;
    bool hadCache = false;
    IsolatedHome()
    {
        hadData = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        hadConfig = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
        hadCache = qEnvironmentVariableIsSet("XDG_CACHE_HOME");
        oldData = qgetenv("XDG_DATA_HOME");
        oldConfig = qgetenv("XDG_CONFIG_HOME");
        oldCache = qgetenv("XDG_CACHE_HOME");
        qputenv("XDG_DATA_HOME", (dir.path() + "/data").toUtf8());
        qputenv("XDG_CONFIG_HOME", (dir.path() + "/config").toUtf8());
        qputenv("XDG_CACHE_HOME", (dir.path() + "/cache").toUtf8());
        QDir().mkpath(dir.path() + "/data");
        QDir().mkpath(dir.path() + "/config");
        QDir().mkpath(dir.path() + "/cache");
    }
    ~IsolatedHome()
    {
        if (hadData) qputenv("XDG_DATA_HOME", oldData); else qunsetenv("XDG_DATA_HOME");
        if (hadConfig) qputenv("XDG_CONFIG_HOME", oldConfig); else qunsetenv("XDG_CONFIG_HOME");
        if (hadCache) qputenv("XDG_CACHE_HOME", oldCache); else qunsetenv("XDG_CACHE_HOME");
    }
};

// 语言切换用例结束时恢复简中，避免影响后续用例；在隔离数据目录仍有效时执行。
struct LanguageResetGuard {
    ~LanguageResetGuard() { i18n::selectLanguage(QStringLiteral("zh_CN")); }
};

// 假设置控制器：只用于验证 Main.qml 的 settings.onboardingRequested 守卫与重开引导。
class FakeSettings : public QObject {
    Q_OBJECT
public:
signals:
    void onboardingRequested();
};

} // namespace

class QmlShellTests : public QObject {
    Q_OBJECT

private slots:
    // ---------------------------------------------------------------- 外壳：导航与按需加载
    void gameDirectoryPromptMovesSavesAndFeedsDownload()
    {
        IsolatedHome home;
        Sample sample;
        const auto index = sample.temp.filePath("instances.json");
        const auto legacy = sample.temp.filePath("instances");
        const auto oldGame = sample.temp.filePath("game");
        const auto version = oldGame + "/versions/old";
        const auto target = sample.temp.filePath("新游戏 目录");
        writeFile(version + "/old.jar", "old client");
        InstanceStore store(index, legacy);
        const auto original = store.create({version, "旧实例", sample.systemJava + "/bin/java"});
        QVERIFY(original.isValid());
        writeFile(original.savesDirectory() + "/world/level.dat", "world");
        GameDirectoryController directory(index);
        QVERIFY(directory.needsMigration());
        sample.installRoot = oldGame;
        DownloadController downloads(sample.catalogSetup(), sample.installSetup());
        downloads.setDownloadOptions(quickOptions(0));
        downloads.setDirectoryCheck([&directory] { return directory.installationError(); });
        connect(&directory, &GameDirectoryController::directoryChanged, &downloads, [&] {
            auto setup = downloads.installSetup();
            setup.gameRoot = directory.path();
            downloads.setInstallSetup(setup);
        });
        AppController app(sample.temp.filePath("quit.json"));
        OnboardingController onboarding;
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("gameDirectory", &directory);
        auto *root = loadShell(engine, &app, &downloads, &onboarding, false);
        QVERIFY(root);
        auto *window = qobject_cast<QWindow *>(root);
        QVERIFY(window);
        window->resize(760, 560);
        QTRY_VERIFY(find(root, "gameDirectoryDialog"));
        auto *dialog = find(root, "gameDirectoryDialog");
        QTRY_VERIFY(objVisible(dialog));
        QVERIFY(invokeNoArg(find(dialog, "cancelGameDirectory"), "click"));
        QTRY_VERIFY(!find(root, "gameDirectoryDialog"));
        QVERIFY(!QFileInfo::exists(target));
        QVERIFY(directory.needsMigration());
        QTRY_VERIFY(find(root, "page-home"));
        QCOMPARE(objText(find(root, "managedGamePath")), oldGame);
        QVERIFY(invokeNoArg(find(root, "changeGameDirectory"), "click"));
        QTRY_VERIFY(objVisible(find(root, "gameDirectoryDialog")));
        dialog = find(root, "gameDirectoryDialog");
        auto *field = find(dialog, "gameDirectoryTarget");
        QVERIFY(field && field->setProperty("text", target));
        QVERIFY(invokeNoArg(find(dialog, "confirmGameDirectory"), "click"));
        QTRY_VERIFY(!directory.busy());
        QVERIFY2(directory.error().isEmpty(), qPrintable(directory.error()));
        QTRY_VERIFY(!find(root, "gameDirectoryDialog"));
        QCOMPARE(objText(find(root, "managedGamePath")), target);
        InstanceStore restored(index);
        QCOMPARE(restored.selected().versionDirectory, target + "/versions/old");
        QCOMPARE(restored.selected().directory, target + "/instances/" + original.id);
        QCOMPARE(readFile(restored.selected().savesDirectory() + "/world/level.dat"), QByteArray("world"));
        QCOMPARE(readFile(original.savesDirectory() + "/world/level.dat"), QByteArray("world"));
        app.navigate("download");
        QTRY_VERIFY(find(root, "page-download"));
        QTRY_VERIFY(downloads.previewReady() && downloads.installReady());
        QCOMPARE(objText(find(root, "managedGamePath")), target);
        QCOMPARE(downloads.confirmation().value("gameRoot").toString(), target);
        QVERIFY(downloads.install());
        QTRY_COMPARE_WITH_TIMEOUT(downloads.installState(), QString("succeeded"), 15000);
        QVERIFY(QFileInfo::exists(target + "/versions/1.20.1/1.20.1.jar"));
        QVERIFY(!QFileInfo::exists(oldGame + "/versions/1.20.1/1.20.1.jar"));
        QVERIFY(QDir().rename(target, target + "-offline"));
        QVERIFY(!downloads.install());
        QVERIFY(downloads.installError().contains("游戏目录不可用"));
        QVERIFY(!QFileInfo::exists(target));
    }

    void folderSelectionDoesNotMoveGamesUntilConfirmed()
    {
        IsolatedHome home;
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto index = temp.filePath("instances.json");
        GameDirectoryController directory(index);
        const auto current = directory.path();
        const auto selected = current + QStringLiteral("/中文 #1 (100%)");
        QVERIFY(QDir().mkpath(selected));
        AppController app(temp.filePath("quit.json"));
        OnboardingController onboarding;
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("gameDirectory", &directory);
        QObject *root = loadShell(engine, &app, nullptr, &onboarding, false);
        auto *window = qobject_cast<QWindow *>(root);
        QVERIFY(window);
        window->resize(760, 560);
        directory.requestChange();
        QTRY_VERIFY(objVisible(find(root, "gameDirectoryDialog")));
        QVERIFY(!find(root, "folderPicker"));
        for (int i = 0; i < 2; ++i) {
            QVERIFY(invokeNoArg(find(root, "gameDirectoryBrowseButton"), "click"));
            QTRY_VERIFY(objVisible(find(root, "folderPicker")));
            QTRY_VERIFY(find(root, "folderPickerName0"));
            QTRY_COMPARE(objText(find(root, "folderPickerName0")), QFileInfo(selected).fileName());
            auto *list = qobject_cast<QQuickItem *>(find(root, "folderPickerList"));
            QVERIFY(list);
            list->forceActiveFocus();
            QTest::keyClick(window, Qt::Key_Down);
            QTRY_VERIFY(objVisible(find(root, "folderPickerSelectedBadge0")));
            if (i == 0) QTest::keyClick(window, Qt::Key_Escape);
            else QVERIFY(invokeNoArg(find(root, "folderPickerConfirmButton"), "click"));
            QTRY_VERIFY(!find(root, "folderPicker"));
            QVERIFY(objVisible(find(root, "gameDirectoryDialog")));
            QCOMPARE(objText(find(root, "gameDirectoryTarget")), i == 0 ? current : selected);
            QCOMPARE(directory.path(), current);
            QVERIFY(!QFileInfo::exists(index));
        }
        // 回填的是空目录，再次浏览必须停在此处，不能误回退到上级，也不能自动开始归并。
        QVERIFY(invokeNoArg(find(root, "gameDirectoryBrowseButton"), "click"));
        QTRY_VERIFY(objVisible(find(root, "folderPicker")));
        QTRY_COMPARE(find(root, "folderPicker")->property("currentFolder").toString(), selected);
        QTRY_VERIFY(objVisible(find(root, "folderPickerEmpty")));
        QVERIFY(invokeNoArg(find(root, "folderPickerCancelButton"), "click"));
        QTRY_VERIFY(!find(root, "folderPicker"));
        QCOMPARE(objText(find(root, "gameDirectoryTarget")), selected);
        QVERIFY(invokeNoArg(find(root, "cancelGameDirectory"), "click"));
        QTRY_VERIFY(!find(root, "gameDirectoryDialog"));
        QVERIFY(!QFileInfo::exists(index));
    }

    void shellNavigationAndLazyLoading()
    {
        IsolatedHome home;
        QTemporaryDir dir;
        AppController app(dir.path() + "/quit.json");
        app.setPersistConfirmOnClose(false);
        OnboardingController onboarding;
        GameDirectoryController directory(dir.filePath("instances.json"));
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("gameDirectory", &directory);
        QObject *root = loadShell(engine, &app, nullptr, &onboarding, false);
        QVERIFY2(root, "Main.qml failed to load");
        QVERIFY(!find(root, "gameDirectoryDialog"));
        QSignalSpy requested(&directory, &GameDirectoryController::changeRequested);
        directory.requestChange();
        QCOMPARE(requested.count(), 1);
        QTRY_VERIFY(objVisible(find(root, "gameDirectoryDialog")));
        QCOMPARE(objText(find(root, "gameDirectoryTarget")), directory.path());
        QVERIFY(invokeNoArg(find(root, "cancelGameDirectory"), "click"));
        QTRY_VERIFY(!find(root, "gameDirectoryDialog"));
        auto *window = qobject_cast<QWindow *>(root);
        QVERIFY(window);
        QCOMPARE(root->property("objectName").toString(), QString("appWindow"));
        QCOMPARE(window->width(), 1040);
        QCOMPARE(window->height(), 720);
        QCOMPARE(window->minimumWidth(), 760);
        QCOMPARE(window->minimumHeight(), 560);
        QCOMPARE(root->property("currentNav").toString(), QString("home"));

        // 导航项：6 项且使用 Breeze 图标名；首页默认选中。
        QVERIFY(find(root, "sidebar"));
        const QStringList navKeys{"home", "download", "instances", "mods", "accounts", "settings"};
        for (const auto &key : navKeys) {
            QObject *item = find(root, "nav-" + key);
            QVERIFY2(item, qPrintable("missing nav-" + key));
            QVERIFY(item->property("activeFocusOnTab").toBool());
        }
        QCOMPARE(find(root, "nav-home")->property("selected").toBool(), true);
        QCOMPARE(find(root, "nav-download")->property("selected").toBool(), false);

        // 未访问的下载页尚未创建（按需加载）。
        QVERIFY(find(root, "page-download") == nullptr);
        QVERIFY(find(root, "versionList") == nullptr);
        const bool homePageLoaded = find(root, "page-home") != nullptr;
        QVERIFY2(homePageLoaded || objVisible(find(root, "pagePlaceholder")),
                 "启动后应显示首页或「页面尚未就绪」占位");

        // 点击导航项切到下载页：下载页被创建，首页被卸载。
        QVERIFY2(clickItem(root, "nav-download"), "无法点击 nav-download");
        QTRY_COMPARE(root->property("currentNav").toString(), QString("download"));
        QTRY_VERIFY(find(root, "page-download") != nullptr);
        QCOMPARE(find(root, "nav-download")->property("selected").toBool(), true);
        QCOMPARE(find(root, "nav-home")->property("selected").toBool(), false);
        QVERIFY(find(root, "page-home") == nullptr);
        QVERIFY(find(root, "searchField"));
        QVERIFY(find(root, "sourceStatusLabel"));
        QVERIFY(find(root, "autoInstallButton"));

        // 隐藏后恢复策略只释放视图，导航目标仍由外壳持有。
        app.hideAll();
        QTRY_VERIFY(!window->isVisible());
        QTRY_VERIFY(!find(root, "page-download"));
        QCOMPARE(root->property("currentNav").toString(), QString("download"));
        app.restoreActive();
        QTRY_VERIFY(window->isVisible());
        QTRY_VERIFY(find(root, "page-download"));
        QVERIFY(find(root, "versionList"));

        // 再点设置：下载页被卸载（切走即释放），设置页或占位出现。
        QVERIFY2(clickItem(root, "nav-settings"), "无法点击 nav-settings");
        QTRY_COMPARE(root->property("currentNav").toString(), QString("settings"));
        QTRY_VERIFY(find(root, "page-download") == nullptr);
        QVERIFY2(find(root, "page-settings") != nullptr
                         || (objVisible(find(root, "pagePlaceholder"))
                             && find(root, "pagePlaceholder")->property("pageKey").toString() == "settings"),
                 "设置页或占位应出现");

        // 页面内跳转走 app.navigate（AppController 只发请求，Main 切换导航）；未知页面被忽略。
        QSignalSpy navSpy(&app, &AppController::navigationRequested);
        app.navigate("mods");
        QCOMPARE(navSpy.count(), 1);
        QCOMPARE(navSpy.at(0).at(0).toString(), QString("mods"));
        QTRY_COMPARE(root->property("currentNav").toString(), QString("mods"));
        QCOMPARE(find(root, "nav-mods")->property("selected").toBool(), true);
        app.navigate("not-a-page");
        QCOMPARE(navSpy.count(), 2);
        QTest::qWait(30);
        QCOMPARE(root->property("currentNav").toString(), QString("mods"));

        // 回到下载页：页面重新创建（状态由控制器保存）。
        app.navigate("download");
        QTRY_VERIFY(find(root, "page-download") != nullptr);
        QCOMPARE(root->property("currentNav").toString(), QString("download"));
    }

    // ---------------------------------------------------------------- 外壳：页面加载失败占位、重试与引导入口
    void placeholderForMissingPageOffersRetryAndOnboarding()
    {
        IsolatedHome home;
        QTemporaryDir dir;
        AppController app(dir.path() + "/quit.json");
        app.setPersistConfirmOnClose(false);
        OnboardingController onboarding;
        QQmlApplicationEngine engine;
        QObject *root = loadShell(engine, &app, nullptr, &onboarding, false);
        QVERIFY2(root, "Main.qml failed to load");
        auto *window = qobject_cast<QWindow *>(root);
        QVERIFY(window);
        QVERIFY(window->isVisible());

        // 强制页面加载失败：出现说明与重试/引导入口，不空白、不崩溃。
        root->setProperty("pageSourceOverride", "pages/__missing_page__.qml");
        QTRY_VERIFY(objVisible(find(root, "pagePlaceholder")));
        QCOMPARE(objText(find(root, "placeholderTitle")), QString("页面加载失败或尚未就绪"));
        QCOMPARE(find(root, "pagePlaceholder")->property("pageKey").toString(), QString("home"));
        QVERIFY(objVisible(find(root, "retryButton")));
        QCOMPARE(objText(find(root, "retryButton")), QString("重试"));
        QVERIFY(objVisible(find(root, "reopenOnboardingButton")));
        QVERIFY(!objVisible(find(root, "placeholderBackButton")));
        // 经典界面入口已随 Widgets 界面层删除。
        QVERIFY(find(root, "openClassicButton") == nullptr);
        QVERIFY(objText(find(root, "placeholderText")).contains("重试"));
        QVERIFY(objText(find(root, "placeholderText")).contains("引导"));

        // 「重试」重新加载当前页面：短暂清空页面源后再次加载；缺失页仍失败并回到占位。
        QVERIFY(invokeNoArg(find(root, "retryButton"), "clicked"));
        QCOMPARE(root->property("pageLoadPending").toBool(), true);
        QTRY_COMPARE(root->property("pageLoadPending").toBool(), false);
        QTRY_VERIFY(objVisible(find(root, "pagePlaceholder")));
        QCOMPARE(find(root, "pagePlaceholder")->property("pageKey").toString(), QString("home"));

        // 占位首页的「重新运行首次运行引导」：launcher.reload + onboardingNeeded=true → 向导出现。
        QVERIFY(invokeNoArg(find(root, "reopenOnboardingButton"), "clicked"));
        QTRY_COMPARE(root->property("onboardingNeeded").toBool(), true);
        QTRY_VERIFY(find(root, "onboardingPage") != nullptr);
        QTRY_VERIFY(!objVisible(find(root, "sidebar")));

        // 完成后回首页（占位仍在，因为 pageSourceOverride 仍是缺失路径）；再切到下载页占位。
        onboarding.finish();
        QTRY_COMPARE(root->property("onboardingNeeded").toBool(), false);
        QTRY_COMPARE(root->property("currentNav").toString(), QString("home"));
        QTRY_VERIFY(find(root, "onboardingPage") == nullptr);
        QTRY_VERIFY(find(root, "sidebar")->property("visible").toBool());
        QMetaObject::invokeMethod(root, "navigate", Q_ARG(QVariant, QString("download")));
        QTRY_COMPARE(root->property("currentNav").toString(), QString("download"));
        QTRY_VERIFY(objVisible(find(root, "pagePlaceholder")));
        QCOMPARE(find(root, "pagePlaceholder")->property("pageKey").toString(), QString("download"));
        QVERIFY(objVisible(find(root, "placeholderBackButton")));
        QVERIFY(objVisible(find(root, "retryButton")));
        QVERIFY(!objVisible(find(root, "reopenOnboardingButton")));
        QVERIFY(find(root, "openClassicButton") == nullptr);
        QCOMPARE(objText(find(root, "placeholderTitle")), QString("页面加载失败或尚未就绪"));
        QVERIFY(objText(find(root, "placeholderText")).contains("返回首页"));
        // 占位页的「返回首页」：回到首页占位。
        QVERIFY(invokeNoArg(find(root, "placeholderBackButton"), "clicked"));
        QTRY_COMPARE(root->property("currentNav").toString(), QString("home"));
        QTRY_VERIFY(objVisible(find(root, "pagePlaceholder")));
        QCOMPARE(find(root, "pagePlaceholder")->property("pageKey").toString(), QString("home"));

        // 恢复正常页面源后重试：重新加载真实首页，占位消失。
        root->setProperty("pageSourceOverride", "");
        QTRY_VERIFY(find(root, "page-home") != nullptr || find(root, "pagePlaceholder") == nullptr
                    || !objVisible(find(root, "pagePlaceholder")));
    }

    // ---------------------------------------------------------------- 外壳：关闭确认对话框
    void quitDialogFlow()
    {
        IsolatedHome home;
        QTemporaryDir dir;
        AppController app(dir.path() + "/quit.json");
        app.setPersistConfirmOnClose(false);
        OnboardingController onboarding;
        QQmlApplicationEngine engine;
        QObject *root = loadShell(engine, &app, nullptr, &onboarding, false);
        QVERIFY2(root, "Main.qml failed to load");
        auto *window = qobject_cast<QWindow *>(root);
        QVERIFY(window);
        QVERIFY(!find(root, "quitConfirmDialog"));

        // 点窗口关闭：onClosing 拦截并调 requestClose，不直接退出；弹窗显示说明。
        window->close();
        QTRY_COMPARE(app.quitDialogVisible(), true);
        QCOMPARE(app.quitting(), false);
        QObject *dialog = find(root, "quitConfirmDialog");
        QVERIFY(dialog);
        QCOMPARE(dialog->property("title").toString(), QString("退出启动器"));
        QTRY_VERIFY(objVisible(dialog));
        QVERIFY(objText(find(root, "quitDescriptionLabel")).contains("确定要退出启动器吗？"));
        QObject *cancelButton = find(root, "quitCancelButton");
        QObject *confirmButton = find(root, "quitConfirmButton");
        QVERIFY(cancelButton && confirmButton);
        QCOMPARE(objText(cancelButton), QString("取消"));
        QCOMPARE(objText(confirmButton), QString("退出启动器"));

        // 「取消」：弹窗关闭、任务继续、窗口保留。
        QVERIFY(invokeNoArg(cancelButton, "clicked"));
        QTRY_COMPARE(app.quitDialogVisible(), false);
        QTRY_VERIFY(!find(root, "quitConfirmDialog"));
        QCOMPARE(app.quitting(), false);
        QVERIFY(window->isVisible());

        // 直接调用 requestClose → 弹窗 → cancelClose：同样只关弹窗。
        app.requestClose();
        QTRY_COMPARE(app.quitDialogVisible(), true);
        QTRY_VERIFY(objVisible(find(root, "quitConfirmDialog")));
        app.cancelClose();
        QTRY_COMPARE(app.quitDialogVisible(), false);
        QTRY_VERIFY(!find(root, "quitConfirmDialog"));

        // 有在途任务时说明文案列出任务；确认后取消任务、detach 游戏并退出。
        int cancelled = 0;
        QString taskId;
        taskId = app.registerCancelable("download", "1.20.1", [&] {
            ++cancelled;
            app.removeCancelable(taskId);
        });
        int detached = 0;
        app.setDetachHandler([&] { ++detached; });
        QSignalSpy quitSpy(&app, &AppController::quitRequested);
        window->close();
        QTRY_COMPARE(app.quitDialogVisible(), true);
        QTRY_VERIFY(objVisible(find(root, "quitConfirmDialog")));
        QTRY_VERIFY(objText(find(root, "quitDescriptionLabel")).contains("下载或安装（1.20.1）"));
        QVERIFY(objText(find(root, "quitDescriptionLabel")).contains("已下载的部分会保留"));
        QVERIFY(invokeNoArg(find(root, "quitConfirmButton"), "clicked"));
        QTRY_COMPARE(app.quitting(), true);
        QCOMPARE(cancelled, 1);
        QCOMPARE(detached, 1);
        QCOMPARE(quitSpy.count(), 1);
        QCOMPARE(app.activeTaskCount(), 0);
        QTRY_COMPARE(app.quitDialogVisible(), false);
        QTRY_VERIFY(!find(root, "quitConfirmDialog"));

        // 退出流程开始后关闭窗口被接受：不再弹确认、不再拦截。
        window->close();
        QCoreApplication::processEvents();
        QCOMPARE(app.quitDialogVisible(), false);
        QCOMPARE(quitSpy.count(), 1);
    }

    // ---------------------------------------------------------------- 外壳：引导显示/完成/重开
    void onboardingShownAndReopened()
    {
        IsolatedHome home;
        QTemporaryDir dir;
        AppController app(dir.path() + "/quit.json");
        app.setPersistConfirmOnClose(false);
        OnboardingController onboarding;
        FakeSettings settings;
        QQmlApplicationEngine engine;
        QObject *root = loadShell(engine, &app, nullptr, &onboarding, true, &settings);
        QVERIFY2(root, "Main.qml failed to load");
        QCOMPARE(root->property("onboardingNeeded").toBool(), true);
        QTRY_VERIFY(find(root, "onboardingPage") != nullptr);
        QVERIFY(!objVisible(find(root, "sidebar")));
        QVERIFY(find(root, "page-home") == nullptr);
        QVERIFY(find(root, "wizardStatusLabel"));
        // 向导步骤页从 qml/onboarding/ 加载（JavaPage 等；默认需要 Java 页）。
        QTRY_VERIFY(find(root, "onboardingPage") != nullptr);

        // 完成引导：写 setup.json，Main 收到 finished → 退出向导、显示主界面首页。
        onboarding.finish();
        QTRY_COMPARE(root->property("onboardingNeeded").toBool(), false);
        QTRY_COMPARE(root->property("currentNav").toString(), QString("home"));
        QTRY_VERIFY(find(root, "onboardingPage") == nullptr);
        QTRY_VERIFY(find(root, "sidebar")->property("visible").toBool());

        // 设置页「重新运行首次运行引导」：settings.onboardingRequested（typeof 守卫）→ 重载并显示向导。
        emit settings.onboardingRequested();
        QTRY_COMPARE(root->property("onboardingNeeded").toBool(), true);
        QTRY_VERIFY(find(root, "onboardingPage") != nullptr);
        QTRY_VERIFY(!objVisible(find(root, "sidebar")));
        // 重开后向导从第 1 步开始。
        QCOMPARE(find(root, "onboardingPage")->property("stepIndex").toInt(), 0);

        // 再次完成：回首页。
        onboarding.finish();
        QTRY_COMPARE(root->property("onboardingNeeded").toBool(), false);
        QTRY_COMPARE(root->property("currentNav").toString(), QString("home"));
        QTRY_VERIFY(find(root, "onboardingPage") == nullptr);
    }

    // 引导文案热切换：已保存的选择、设备码与登录中状态在切换语言后保留；本地 Java 检查、
    // 登录/取消/成功提示与注册任务标签按当前语言重译；路径、账号名、验证码与外部原因直通。
    void onboardingStatusRetranslatesAndKeepsState()
    {
        IsolatedHome home;
        LanguageResetGuard languageGuard;
        QTemporaryDir dir;
        QVERIFY(i18n::selectLanguage(QStringLiteral("zh_CN")));
        QCOMPARE(i18n::language(), QStringLiteral("zh_CN"));

        AppController app(dir.path() + "/quit.json");
        app.setPersistConfirmOnClose(false);
        OnboardingController onboarding;
        QSignalSpy changedSpy(&onboarding, &OnboardingController::changed);

        QSignalSpy statusSpy(&onboarding, &OnboardingController::statusTextChanged);

        // 语言切换只通知状态文案，避免重新求取向导条件页。
        QCOMPARE(onboarding.statusText(), QStringLiteral("正在检查本机 Java 运行时……"));
        QVERIFY(i18n::selectLanguage(QStringLiteral("en_US")));
        QCOMPARE(onboarding.statusText(), QStringLiteral("Checking native Java runtime..."));
        QCOMPARE(statusSpy.count(), 1);
        QCOMPARE(changedSpy.count(), 0);

        // 引导选择与在途登录状态：切换语言不得重置。
        QVERIFY(i18n::selectLanguage(QStringLiteral("zh_CN")));
        onboarding.setJavaPath(QStringLiteral("/opt/example/jdk"));
        onboarding.setAutoDetectJava(false);
        onboarding.setAutoDownloadJava(false);
        onboarding.setMinMemoryMb(768);
        onboarding.setMaxMemoryMb(4096);
        onboarding.setAppearance(QStringLiteral("dark"));
        onboarding.setDownloadSourceMode(2);
        onboarding.setProxyMode(3);
        onboarding.setDeviceCode(QStringLiteral("ABCD-1234"),
                                 QStringLiteral("https://www.microsoft.com/link"), 900);
        onboarding.setSignInPending(true);
        QVERIFY(i18n::selectLanguage(QStringLiteral("en_US")));
        QCOMPARE(onboarding.javaPath(), QStringLiteral("/opt/example/jdk"));
        QCOMPARE(onboarding.autoDetectJava(), false);
        QCOMPARE(onboarding.autoDownloadJava(), false);
        QCOMPARE(onboarding.minMemoryMb(), 768);
        QCOMPARE(onboarding.maxMemoryMb(), 4096);
        QCOMPARE(onboarding.appearance(), QStringLiteral("dark"));
        QCOMPARE(onboarding.downloadSourceMode(), 2);
        QCOMPARE(onboarding.proxyMode(), 3);
        QCOMPARE(onboarding.deviceCode(), QStringLiteral("ABCD-1234"));
        QCOMPARE(onboarding.deviceVerificationUri(), QStringLiteral("https://www.microsoft.com/link"));
        QCOMPARE(onboarding.deviceCodeExpiresIn(), 900);
        QCOMPARE(onboarding.deviceCodeMode(), true);
        QCOMPARE(onboarding.signInPending(), true);
        onboarding.setSignInPending(false);
        onboarding.clearDeviceCode();

        // 本地 Java 检查：运行时说明（describeJavaRuntime）与 inspectJava 原因由 java 模块按
        // 当前语言生成，切换后整句（含 %1）一起重译；路径原样保留。
        const QString javaRoot = dir.path() + QStringLiteral("/fake-jdk");
        writeFile(javaRoot + QStringLiteral("/bin/java"), "#!/bin/sh\n");
        QFile::setPermissions(javaRoot + QStringLiteral("/bin/java"),
                              QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        writeFile(javaRoot + QStringLiteral("/release"),
                  QStringLiteral("JAVA_VERSION=\"17.0.2\"\nOS_ARCH=\"%1\"\n")
                      .arg(mcmeta::nativeArchitecture())
                      .toUtf8());
        const QString arch = mcmeta::nativeArchitecture();
        const QString missing = dir.path() + QStringLiteral("/missing-jdk");

        QVERIFY(i18n::selectLanguage(QStringLiteral("zh_CN")));
        onboarding.setJavaPath(javaRoot);
        onboarding.detectJava();
        QCOMPARE(onboarding.statusText(),
                 QStringLiteral("已找到 Java 运行时：Java 17.0.2（%1，本机 Java）").arg(arch));
        QVERIFY(i18n::selectLanguage(QStringLiteral("en_US")));
        QCOMPARE(onboarding.statusText(),
                 QStringLiteral("Found Java runtime: Java 17.0.2 (%1, native Java)").arg(arch));

        onboarding.setJavaPath(missing);
        onboarding.detectJava();
        QCOMPARE(onboarding.statusText(),
                 QStringLiteral("The filled in Java is not recognized: Java executable not found: %1").arg(missing));
        // 检查后路径出现，历史诊断在重译后仍保留检查当时的原因。
        writeFile(missing + QStringLiteral("/bin/java"), "#!/bin/sh\n");
        QVERIFY(QFile::setPermissions(missing + QStringLiteral("/bin/java"),
                                      QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        QVERIFY(i18n::selectLanguage(QStringLiteral("zh_CN")));
        QCOMPARE(onboarding.statusText(),
                 QStringLiteral("已填写的 Java 无法识别：找不到 Java 可执行文件：%1").arg(missing));

        QVERIFY(QFile::remove(missing + QStringLiteral("/bin/java")));
        onboarding.chooseJavaPath(javaRoot);
        QCOMPARE(onboarding.statusText(),
                 QStringLiteral("已选择 Java 运行时：Java 17.0.2（%1，本机 Java）").arg(arch));
        QVERIFY(i18n::selectLanguage(QStringLiteral("en_US")));
        QCOMPARE(onboarding.statusText(),
                 QStringLiteral("Java runtime selected: Java 17.0.2 (%1, native Java)").arg(arch));

        onboarding.chooseJavaPath(missing);
        QCOMPARE(onboarding.statusText(),
                 QStringLiteral("The Java runtime is not recognized: Java executable not found: %1").arg(missing));
        QVERIFY(i18n::selectLanguage(QStringLiteral("zh_CN")));
        QCOMPARE(onboarding.statusText(),
                 QStringLiteral("无法识别该 Java 运行时：找不到 Java 可执行文件：%1").arg(missing));

        onboarding.chooseJavaPath(QString());
        QCOMPARE(onboarding.statusText(), QStringLiteral("尚未指定 Java 运行时。"));
        QVERIFY(i18n::selectLanguage(QStringLiteral("en_US")));
        QCOMPARE(onboarding.statusText(), QStringLiteral("No Java runtime has been specified."));

        // 设备码提示：模板按语言重译，URL/验证码/秒数原始值直通。
        QVERIFY(i18n::selectLanguage(QStringLiteral("zh_CN")));
        onboarding.setSignInPending(true);
        onboarding.setDeviceCode(QStringLiteral("WXYZ-9876"),
                                 QStringLiteral("https://www.microsoft.com/link"), 900);
        onboarding.setStatusMessage(i18n::message(
            "launch.main.onboarding.device_code_instruction",
            QVariantList{QStringLiteral("https://www.microsoft.com/link"), QStringLiteral("WXYZ-9876"), 900}));
        QCOMPARE(onboarding.statusText(),
                 QStringLiteral("请在系统浏览器打开 https://www.microsoft.com/link 并输入代码 WXYZ-9876（900 秒内有效）。"));
        QVERIFY(i18n::selectLanguage(QStringLiteral("en_US")));
        QCOMPARE(onboarding.statusText(),
                 QStringLiteral("Please open https://www.microsoft.com/link in your system browser and enter code WXYZ-9876 (valid for 900 seconds)."));
        QCOMPARE(onboarding.deviceCode(), QStringLiteral("WXYZ-9876"));

        // QML 字符串 API：调用方交来的取消原因原样直通，不查表；切换语言不改写它。
        onboarding.cancelSignIn(QStringLiteral("验证码已过期"));
        QCOMPARE(onboarding.statusText(), QStringLiteral("验证码已过期"));
        QVERIFY(i18n::selectLanguage(QStringLiteral("zh_CN")));
        QCOMPARE(onboarding.statusText(), QStringLiteral("验证码已过期"));
        onboarding.finishSignIn(i18n::message("launch.main.onboarding.cancelled"), false, true);
        QCOMPARE(onboarding.statusText(), QStringLiteral("验证码已过期"));
        QCOMPARE(onboarding.signInPending(), false);

        onboarding.setSignInPending(true);
        onboarding.expireDeviceCode();
        const QString expiredZh = i18n::text("home.onboarding.login.deviceCode.expired");
        QCOMPARE(onboarding.statusText(), expiredZh);
        QVERIFY(i18n::selectLanguage(QStringLiteral("en_US")));
        const QString expiredEn = i18n::text("home.onboarding.login.deviceCode.expired");
        QVERIFY(expiredEn != expiredZh);
        QCOMPARE(onboarding.statusText(), expiredEn);
        onboarding.finishSignIn(i18n::message("launch.main.onboarding.cancelled"), false, true);
        QCOMPARE(onboarding.statusText(), expiredEn);

        // 默认取消与取消完成提示：稳定键，随语言重译。
        QVERIFY(i18n::selectLanguage(QStringLiteral("en_US")));
        onboarding.setSignInPending(true);
        onboarding.cancelSignIn();
        QCOMPARE(onboarding.statusText(), QStringLiteral("Canceling Microsoft login..."));
        QVERIFY(i18n::selectLanguage(QStringLiteral("zh_CN")));
        QCOMPARE(onboarding.statusText(), QStringLiteral("正在取消微软登录…"));
        onboarding.finishSignIn(i18n::message("launch.main.onboarding.cancelled"), false, true);
        QCOMPARE(onboarding.statusText(), QStringLiteral("已取消微软登录；本次没有切换身份。"));
        QVERIFY(i18n::selectLanguage(QStringLiteral("en_US")));
        QCOMPARE(onboarding.statusText(),
                 QStringLiteral("Microsoft login has been canceled; there is no identity switch this time."));

        // auth 核心的失败原因/阶段提示是外部诊断文本：原文直通，切换语言不变。
        onboarding.setStatusMessage(i18n::Message::raw(QStringLiteral("AUTH-RAW-DIAG-XYZ")));
        QVERIFY(i18n::selectLanguage(QStringLiteral("zh_CN")));
        QCOMPARE(onboarding.statusText(), QStringLiteral("AUTH-RAW-DIAG-XYZ"));

        // 登录成功提示：账号名与凭据保护级别原样直通，模板随语言重译；loggedIn 立即持久化。
        onboarding.finishSignIn(i18n::message("launch.main.onboarding.signed_in_with_protection",
                                              QVariantList{QStringLiteral("Alex"), QStringLiteral("local-encrypted")}),
                                true, false);
        QCOMPARE(onboarding.loggedIn(), true);
        QVERIFY(loadOnboardingSettings().loggedIn);
        QCOMPARE(onboarding.statusText(), QStringLiteral("已登录 Alex（凭据保护：local-encrypted）"));
        QVERIFY(i18n::selectLanguage(QStringLiteral("en_US")));
        QCOMPARE(onboarding.statusText(), QStringLiteral("Logged in Alex (credential protection: local-encrypted)"));
        QCOMPARE(onboarding.loggedIn(), true);
        QCOMPARE(loadOnboardingSettings().loggedIn, true);

        // 注册任务标签用稳定键消息：任务在途期间切换语言，关闭确认的任务说明重译且任务不被注销。
        const QString taskId = app.registerCancelableMessage(
            QStringLiteral("auth"), i18n::message("launch.main.task.onboarding_sign_in"), [] {});
        QVERIFY(i18n::selectLanguage(QStringLiteral("zh_CN")));
        QVERIFY2(app.busySummary().contains(QStringLiteral("首次运行引导")), qPrintable(app.busySummary()));
        QVERIFY(app.hasActiveTasks());
        QVERIFY(i18n::selectLanguage(QStringLiteral("en_US")));
        QVERIFY2(app.busySummary().contains(QStringLiteral("First run boot")), qPrintable(app.busySummary()));
        QVERIFY(app.hasActiveTasks());
        app.removeCancelable(taskId);
        QVERIFY(!app.hasActiveTasks());
    }

    // QML 向导状态标签：切换语言只重译文案，不卸载/重置向导步骤与选择。
    void onboardingWizardStatusRetranslatesInQml()
    {
        IsolatedHome home;
        LanguageResetGuard languageGuard;
        QTemporaryDir dir;
        QVERIFY(i18n::selectLanguage(QStringLiteral("zh_CN")));
        AppController app(dir.path() + "/quit.json");
        app.setPersistConfirmOnClose(false);
        OnboardingController onboarding;
        onboarding.setAppearance(QStringLiteral("dark"));
        onboarding.setDownloadSourceMode(2);
        onboarding.setProxyMode(1);
        QQmlApplicationEngine engine;
        QObject::connect(I18n::instance(), &I18n::languageChanged, &engine, &QQmlEngine::retranslate);
        QObject *root = loadShell(engine, &app, nullptr, &onboarding, true);
        QVERIFY2(root, "Main.qml failed to load");
        QTRY_VERIFY(find(root, "onboardingPage") != nullptr);
        QTRY_VERIFY(find(root, "wizardStatusLabel") != nullptr);
        // 等初始 Java 检查结束，再验证状态标签随专用通知重译。
        QTest::qWait(50);
        onboarding.setStatusMessage(i18n::message("launch.onboarding.java.checking"));
        QTRY_COMPARE(objText(find(root, "wizardStatusLabel")),
                     QStringLiteral("正在检查本机 Java 运行时……"));
        QObject *wizard = find(root, "onboardingPage");
        QVERIFY(wizard);
        QVERIFY(i18n::selectLanguage(QStringLiteral("en_US")));
        QTRY_COMPARE(objText(find(root, "wizardStatusLabel")),
                     QStringLiteral("Checking native Java runtime..."));
        QVERIFY(find(root, "onboardingPage") == wizard);
        QCOMPARE(wizard->property("stepIndex").toInt(), 0);
        QVERIFY(wizard->setProperty("stepIndex", wizard->property("stepCount").toInt() - 1));
        QTRY_VERIFY(find(root, "summaryLabel") != nullptr);
        onboarding.setAppearance(QStringLiteral("light"));
        QTRY_VERIFY(objText(find(root, "summaryLabel")).contains(
            i18n::text("home.onboarding.finish.appearance.light")));
        QVERIFY(i18n::selectLanguage(QStringLiteral("zh_CN")));
        QTRY_VERIFY(objText(find(root, "summaryLabel")).contains(
            i18n::text("home.onboarding.finish.appearance.light")));
        QCOMPARE(onboarding.appearance(), QStringLiteral("light"));
        QCOMPARE(onboarding.downloadSourceMode(), 2);
        QCOMPARE(onboarding.proxyMode(), 1);
        QCOMPARE(root->property("onboardingNeeded").toBool(), true);
        QVERIFY(!objVisible(find(root, "sidebar")));
    }

    // ---------------------------------------------------------------- 下载页：分区/折叠/搜索/详情/清单
    void downloadPageVersionListSearchAndManifest()
    {
        IsolatedHome home;
        QTemporaryDir dir;
        Sample sample;
        sample.prepareReuse();
        sample.addLoaderFixtures();
        DownloadController downloads(sample.catalogSetup(), sample.installSetup());
        downloads.setDownloadOptions(quickOptions(1));
        AppController app(dir.path() + "/quit.json");
        app.setPersistConfirmOnClose(false);
        app.setSourceStatusText(QString("自动 · 当前首选 官方源"));
        OnboardingController onboarding;
        QQmlApplicationEngine engine;
        QObject *root = loadShell(engine, &app, &downloads, &onboarding, false);
        QVERIFY2(root, "Main.qml failed to load");
        auto *window = qobject_cast<QWindow *>(root);
        QVERIFY(window);
        window->resize(1920, 1080);

        // 点导航进入下载页：此时才加载版本清单（首帧不读网络）。
        QCOMPARE(downloads.catalogLoaded(), false);
        QVERIFY2(clickItem(root, "nav-download"), "无法点击 nav-download");
        QTRY_COMPARE(root->property("currentNav").toString(), QString("download"));
        QObject *page = find(root, "page-download");
        QVERIFY(page);
        QVERIFY(find(root, "page-home") == nullptr);
        QCOMPARE(objText(find(root, "sourceStatusLabel")), QString("自动 · 当前首选 官方源"));
        QVERIFY(waitFor([&] { return downloads.previewReady(); }, 15000));
        QCOMPARE(downloads.selectedVersionId(), QString("1.20.1"));
        QCOMPARE(downloads.autoVersion(), QString("latestRelease"));

        // 分区头与数量：正式版(1) / 快照版(3) / 远古版本(2) / 愚人节版本(2)；默认仅正式版展开。
        QTRY_VERIFY(find(root, "versionHeader_release"));
        QCOMPARE(objText(find(root, "versionHeaderLabel_release")), QString("正式版（1）"));
        QCOMPARE(objText(find(root, "versionHeaderLabel_snapshot")), QString("快照版（3）"));
        QCOMPARE(objText(find(root, "versionHeaderLabel_old")), QString("远古版本（2）"));
        QCOMPARE(objText(find(root, "versionHeaderLabel_aprilfools")), QString("愚人节版本（2）"));
        QCOMPARE(find(root, "versionHeader_release")->property("expanded").toBool(), true);
        QCOMPARE(find(root, "versionHeader_snapshot")->property("expanded").toBool(), false);
        QCOMPARE(find(root, "versionHeader_old")->property("expanded").toBool(), false);
        QCOMPARE(find(root, "versionHeader_aprilfools")->property("expanded").toBool(), false);
        QTRY_VERIFY(find(root, "versionRow_1.20.1"));
        QVERIFY(find(root, "versionRow_24w14a") == nullptr);
        QCOMPARE(objText(find(root, "versionRowLabel_1.20.1")), QString("1.20.1"));
        auto *bar = qobject_cast<QQuickItem *>(find(root, "versionScrollBar"));
        auto *tag = qobject_cast<QQuickItem *>(find(root, "versionTagLabel_1.20.1"));
        QVERIFY(tag && bar);
        QTRY_VERIFY(bar->width() > 0 && tag->width() > 0);
        QVERIFY(tag->mapToItem(bar, QPointF(tag->width(), 0)).x() < 0);
        QCOMPARE(objText(find(root, "versionTagLabel_1.20.1")), QString("正式版"));
        QCOMPARE(objText(find(root, "versionDateLabel_1.20.1")), QString("2023-06-12"));
        QCOMPARE(objText(find(root, "versionLatestLabel_1.20.1")), QString("最新正式版"));
        QVERIFY(objVisible(find(root, "versionLatestLabel_1.20.1")));

        // 点击分区头展开快照版：快照行出现，行内标签区分快照/预发布/候选。
        QVERIFY2(clickItem(root, "versionHeader_snapshot"), "无法点击快照分区头");
        QTRY_VERIFY(find(root, "versionRow_24w14a"));
        QCOMPARE(find(root, "versionHeader_snapshot")->property("expanded").toBool(), true);
        QCOMPARE(objText(find(root, "versionTagLabel_24w14a")), QString("快照"));
        QCOMPARE(objText(find(root, "versionTagLabel_1.20-pre1")), QString("预发布"));
        QCOMPARE(objText(find(root, "versionTagLabel_1.21-rc1")), QString("候选"));
        QCOMPARE(objText(find(root, "versionLatestLabel_24w14a")), QString("最新快照"));

        // 远古与愚人节分区展开后行内标签（Alpha/Beta/愚人节版本）。
        QVERIFY(clickItem(root, "versionHeader_old"));
        QVERIFY(clickItem(root, "versionHeader_aprilfools"));
        QTRY_VERIFY(find(root, "versionRow_b1.7.3"));
        QCOMPARE(objText(find(root, "versionTagLabel_b1.7.3")), QString("Beta"));
        QCOMPARE(objText(find(root, "versionTagLabel_a1.2.6")), QString("Alpha"));
        QVERIFY(find(root, "versionRow_15w14a"));
        QCOMPARE(objText(find(root, "versionTagLabel_15w14a")), QString("愚人节版本"));

        // 折叠快照分区：行消失、头仍在。
        QVERIFY(clickItem(root, "versionHeader_snapshot"));
        QTRY_VERIFY(find(root, "versionRow_24w14a") == nullptr);
        QVERIFY(find(root, "versionHeader_snapshot"));

        // 搜索：跨全部分区、命中分区自动展开、空分区隐藏；无结果给空态与清空按钮。
        QObject *search = find(root, "searchField");
        QVERIFY(search);
        search->setProperty("text", QString("24w14a"));
        QTRY_COMPARE(downloads.versionModel()->search(), QString("24w14a"));
        QTRY_VERIFY(find(root, "versionRow_24w14a"));
        QVERIFY(find(root, "versionRow_1.20.1") == nullptr);
        QVERIFY(find(root, "versionHeader_release") == nullptr);
        QVERIFY(find(root, "versionHeader_old") == nullptr);
        QCOMPARE(objText(find(root, "versionHeaderLabel_snapshot")), QString("快照版（1）"));
        // 清空按钮出现；搜索无结果时的空态。
        QVERIFY(objVisible(find(root, "clearSearchButton")));
        search->setProperty("text", QString("zzz-no-such-version"));
        QTRY_VERIFY(downloads.versionModel()->isEmpty());
        QTRY_VERIFY(objVisible(find(root, "versionEmptyState")));
        QCOMPARE(objText(find(root, "emptyStateLabel")), QString("没有匹配的版本"));
        QVERIFY(objVisible(find(root, "emptyClearSearchButton")));
        QVERIFY(invokeNoArg(find(root, "emptyClearSearchButton"), "clicked"));
        QTRY_VERIFY(downloads.versionModel()->search().isEmpty());
        QTRY_VERIFY(find(root, "versionHeader_release"));
        QCOMPARE(search->property("text").toString(), QString());

        // 搜索清空后恢复用户折叠状态：快照仍折叠，重新展开后点击版本行选中。
        QVERIFY(find(root, "versionRow_24w14a") == nullptr);
        QVERIFY(clickItem(root, "versionHeader_snapshot"));
        QTRY_VERIFY(find(root, "versionRow_24w14a"));
        // 1.21-rc1 没有假版本描述 → 选中后进入预览错误态（原因 + 重试），安装按钮不可用。
        QVERIFY(clickItem(root, "versionRow_1.21-rc1"));
        QTRY_COMPARE(downloads.selectedVersionId(), QString("1.21-rc1"));
        QCOMPARE(downloads.autoVersion(), QString());
        QObject *versionCombo = find(root, "autoVersionCombo");
        QVERIFY(versionCombo);
        QCOMPARE(versionCombo->property("currentIndex").toInt(), -1);
        QVERIFY(versionCombo->property("displayText").toString().contains("1.21-rc1"));
        QCOMPARE(find(root, "versionRow_1.21-rc1")->property("selected").toBool(), true);
        QTRY_VERIFY(objVisible(find(root, "previewErrorCard")));
        QVERIFY(objText(find(root, "previewErrorLabel")).contains("无法读取版本详情"));
        QVERIFY(downloads.previewBlocked());
        QVERIFY(downloads.previewReady() == false);
        QCOMPARE(find(root, "autoInstallButton")->property("enabled").toBool(), false);
        QTRY_VERIFY(objText(find(root, "autoSummaryLabel")).contains("无法读取版本详情"));
        QVERIFY(find(root, "detailTagBadge"));
        QCOMPARE(objText(find(root, "detailVersionTitle")), QString("1.21-rc1"));

        // 回到最新的 1.20.1：预览就绪，详情显示版本信息与 Java 要求。
        QVERIFY(clickItem(root, "versionRow_1.20.1"));
        QTRY_COMPARE(downloads.selectedVersionId(), QString("1.20.1"));
        QTRY_VERIFY(downloads.previewReady());
        QTRY_VERIFY(objVisible(find(root, "manifestSection")));
        QCOMPARE(objText(find(root, "detailVersionTitle")), QString("1.20.1"));
        QCOMPARE(objLabel(find(root, "detailTagBadge")), QString("正式版"));
        QCOMPARE(objLabel(find(root, "detailLatestReleaseBadge")), QString("最新正式版"));
        QVERIFY(objText(find(root, "detailMetaLabel")).contains(QString("2023-06-12")));
        QVERIFY(objText(find(root, "detailMetaLabel")).contains(QString("分区：正式版")));
        QVERIFY(objText(find(root, "detailJavaLabel")).contains(QString("Java 17")));

        // 选择 Fabric Loader：附加组件（可选）出现；安装清单呈现五组（游戏本体/游戏资源/运行环境/附加组件/已可复用）。
        QVERIFY(downloads.selectLoaderFamily(QString("fabric")));
        QTRY_COMPARE(downloads.loaderFamily(), QString("fabric"));
        QVERIFY(waitFor([&] { return downloads.previewReady() && !downloads.loadersLoading(); }, 15000));
        QTRY_VERIFY(find(root, "manifestGroup_addons"));

        // 安装清单五组：游戏本体 / 游戏资源 / 运行环境 / 附加组件 / 已可复用；汇总与条目。
        QTRY_VERIFY(find(root, "manifestGroup_game"));
        QVERIFY(find(root, "manifestGroup_assets"));
        QVERIFY(find(root, "manifestGroup_runtime"));
        QVERIFY(find(root, "manifestGroup_addons"));
        QTRY_VERIFY(find(root, "manifestGroup_reusable"));
        QCOMPARE(objText(find(root, "manifestGroupTitle_game")), QString("必需项·游戏本体"));
        QCOMPARE(objText(find(root, "manifestGroupTitle_assets")), QString("必需项·游戏资源"));
        QCOMPARE(objText(find(root, "manifestGroupTitle_runtime")), QString("必需项·运行环境"));
        QCOMPARE(objText(find(root, "manifestGroupTitle_addons")), QString("附加组件（可选）"));
        QCOMPARE(objText(find(root, "manifestGroupTitle_reusable")), QString("已可复用"));
        QVERIFY(find(root, "manifestItemName_client"));
        QVERIFY(find(root, "manifestItemName_libraries"));
        QVERIFY(find(root, "manifestItemName_asset-index"));
        QVERIFY(find(root, "manifestItemName_assets"));
        QVERIFY(find(root, "manifestItemName_java"));
        QVERIFY(objText(find(root, "manifestSummaryLabel")).contains(QString("预计下载")));
        QVERIFY(objText(find(root, "manifestSummaryLabel")).contains(QString("已可复用")));
        QVERIFY(downloads.installSummary().value(QString("reusableBytes")).toLongLong() > 0);
        // 未知大小项提示：只在有未知项时出现。
        if (downloads.installSummary().value(QString("unknownItems")).toInt() > 0) {
            QVERIFY(objVisible(find(root, "unknownItemsLabel")));
            QVERIFY(objText(find(root, "unknownItemsLabel")).contains(QString("未知")));
        } else {
            QVERIFY(!objVisible(find(root, "unknownItemsLabel")));
        }
        QTRY_VERIFY(find(root, "installButton")->property("enabled").toBool());

        // 其他下载：四张入口卡片；模组跳到模组页，整合包打开「导入整合包」，资源包与光影包仍为「即将提供」占位。
        QVERIFY(find(root, "otherDownload_mods"));
        QVERIFY(find(root, "otherDownload_modpacks"));
        QVERIFY(find(root, "otherDownload_resourcepacks"));
        QVERIFY(find(root, "otherDownload_shaders"));
        QCOMPARE(objText(find(root, "otherDownloadName_mods")), QString("模组"));
        QCOMPARE(objText(find(root, "otherDownloadName_modpacks")), QString("整合包"));
        QCOMPARE(objText(find(root, "otherDownloadName_resourcepacks")), QString("资源包"));
        QCOMPARE(objText(find(root, "otherDownloadName_shaders")), QString("光影包"));
        QCOMPARE(objText(find(root, "otherDownloadHint_modpacks")), QString("导入整合包"));
        QCOMPARE(objText(find(root, "otherDownloadHint_resourcepacks")), QString("即将提供"));
        QCOMPARE(objText(find(root, "otherDownloadHint_shaders")), QString("即将提供"));
        // 整合包占位已接入导入：点击打开添加实例窗口的「导入整合包」页签（窗口由主窗口动态管理，关闭即清理）。
        QVERIFY(clickItem(root, "otherDownload_modpacks"));
        QWindow *packWizard = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((packWizard = [&]() -> QWindow * {
            for (auto *w : QGuiApplication::topLevelWindows()) {
                if (w->isVisible() && w->objectName() == QString("newInstanceWindow"))
                    return w;
            }
            return nullptr;
        }()) != nullptr, 5000);
        QCOMPARE(packWizard->property("currentTab").toString(), QString("pack"));
        QPointer<QWindow> packWizardGuard(packWizard);
        packWizard->close();
        QTRY_VERIFY(packWizardGuard.isNull());
        // 主下载页未被弹窗替换，仍可继续操作。
        QTRY_VERIFY(find(root, "page-download") != nullptr);
        QSignalSpy navSpy(&app, &AppController::navigationRequested);
        QVERIFY(clickItem(root, "otherDownload_mods"));
        QTRY_COMPARE(navSpy.count(), 1);
        QCOMPARE(navSpy.at(0).at(0).toString(), QString("mods"));
        QTRY_COMPARE(root->property("currentNav").toString(), QString("mods"));
        QTRY_VERIFY(find(root, "page-download") == nullptr);
        // 返回下载页：页面重建，控制器状态保留（清单不重读，选中仍为 1.20.1）。
        const int catalogLoadedBefore = downloads.catalogLoaded() ? 1 : 0;
        app.navigate("download");
        QTRY_VERIFY(find(root, "page-download") != nullptr);
        QTRY_VERIFY(find(root, "versionRow_1.20.1"));
        QCOMPARE(downloads.selectedVersionId(), QString("1.20.1"));
        QCOMPARE(downloads.catalogLoaded() ? 1 : 0, catalogLoadedBefore);
    }

    // ---------------------------------------------------------------- 下载页：加载器 / OptiFine / 自动版本选择
    void downloadPageLoaderAndOptiFineSelection()
    {
        IsolatedHome home;
        QTemporaryDir dir;
        Sample sample;
        sample.addLoaderFixtures();
        DownloadController downloads(sample.catalogSetup(), sample.installSetup());
        downloads.setDownloadOptions(quickOptions(1));
        AppController app(dir.path() + "/quit.json");
        app.setPersistConfirmOnClose(false);
        OnboardingController onboarding;
        QQmlApplicationEngine engine;
        QObject *root = loadShell(engine, &app, &downloads, &onboarding, false);
        QVERIFY2(root, "Main.qml failed to load");
        app.navigate("download");
        QTRY_VERIFY(find(root, "page-download") != nullptr);
        QVERIFY(waitFor([&] { return downloads.previewReady() && !downloads.loadersLoading()
                                && !downloads.optiFineLoading(); }, 15000));

        // 自动安装：默认最新正式版 1.20.1、加载器原版。
        QObject *autoVersion = find(root, "autoVersionCombo");
        QObject *autoLoader = find(root, "autoLoaderCombo");
        QObject *familyCombo = find(root, "loaderFamilyCombo");
        QObject *buildCombo = find(root, "loaderBuildCombo");
        QVERIFY(autoVersion && autoLoader && familyCombo && buildCombo);
        QCOMPARE(autoVersion->property("currentIndex").toInt(), 0);
        QVERIFY(objText(find(root, "autoVersionInfoLabel")).contains(QString("最新正式版：1.20.1")));
        QCOMPARE(autoLoader->property("currentIndex").toInt(), 0);
        QCOMPARE(familyCombo->property("currentIndex").toInt(), 0);
        QVERIFY(objText(find(root, "autoLoaderStatusLabel")).contains(QString("原版")));
        QVERIFY(find(root, "autoInstallButton")->property("enabled").toBool());
        QVERIFY(find(root, "installButton")->property("enabled").toBool());

        // 加载器族：选择 Fabric Loader → 列表/预览/清单刷新，两个族下拉框与构建下拉框同步。
        const auto families = downloads.loaderFamilies();
        int fabricIndex = -1;
        for (int i = 0; i < families.size(); ++i) {
            if (families.at(i).toMap().value(QString("key")).toString() == QString("fabric"))
                fabricIndex = i;
        }
        QVERIFY2(fabricIndex >= 0, "loaderFamilies 应包含 Fabric");
        QVERIFY(downloads.selectLoaderFamily(QString("fabric")));
        QTRY_COMPARE(downloads.loaderFamily(), QString("fabric"));
        QTRY_VERIFY(downloads.previewReady() && !downloads.loadersLoading());
        QTRY_COMPARE(familyCombo->property("currentIndex").toInt(), fabricIndex);
        QTRY_COMPARE(autoLoader->property("currentIndex").toInt(), fabricIndex);
        QVERIFY(!downloads.loaderBuild().isEmpty());
        QVERIFY(buildCombo->property("currentIndex").toInt() >= 0);
        QVERIFY(objText(find(root, "loaderStatusLabel")).contains(QString("Fabric")));
        QVERIFY(objText(find(root, "autoLoaderStatusLabel")).contains(QString("Fabric")));
        QVERIFY(downloads.currentPreview().loaderFamily.contains(QString("Fabric")));
        QVERIFY(downloads.installGroupsData().group(QString("addons")) != nullptr);
        QVERIFY(downloads.installGroupsData().group(QString("addons"))->items.size() > 0);
        QVERIFY(find(root, "manifestGroup_addons"));
        QVERIFY(find(root, "manifestItemName_loader"));

        // 切换构建（若该族有多个构建）：预览刷新、清单更新，构建下拉框跟随。
        const auto fabricEntries = families.at(fabricIndex).toMap().value(QString("entries")).toList();
        if (fabricEntries.size() > 1) {
            const QString lastBuild = fabricEntries.last().toMap().value(QString("build")).toString();
            QVERIFY(downloads.selectLoaderBuild(lastBuild));
            QTRY_COMPARE(downloads.loaderBuild(), lastBuild);
            QTRY_VERIFY(downloads.previewReady() && !downloads.loadersLoading());
            QCOMPARE(buildCombo->property("currentIndex").toInt(), fabricEntries.size() - 1);
        }

        // 换回原版：预览与清单恢复，加载器状态回到原版。
        QVERIFY(downloads.selectLoaderFamily(QString("none")));
        QTRY_COMPARE(downloads.loaderFamily(), QString("none"));
        QTRY_VERIFY(downloads.previewReady() && !downloads.loadersLoading());
        QTRY_COMPARE(familyCombo->property("currentIndex").toInt(), 0);
        QCOMPARE(autoLoader->property("currentIndex").toInt(), 0);
        QVERIFY(objText(find(root, "loaderStatusLabel")).contains(QString("原版")));
        QTRY_VERIFY(find(root, "installButton")->property("enabled").toBool());

        // OptiFine：列出官方发行版；选择 HD_U_I6 后启用并阻止安装（尚缺本地安装包），
        // 给出官方下载页指导；选择「不安装 OptiFine」恢复可安装。
        QVERIFY(waitFor([&] { return !downloads.optiFineBuilds().isEmpty(); }, 10000));
        QObject *optiFineCombo = find(root, "optiFineCombo");
        QVERIFY(optiFineCombo);
        QVERIFY(optiFineCombo->property("model").isValid());
        QVERIFY(downloads.selectOptiFine(QString("HD_U_I6")));
        QTRY_VERIFY(downloads.optiFineEnabled());
        QTRY_VERIFY(optiFineCombo->property("currentIndex").toInt() >= 1);
        QCOMPARE(find(root, "optiFineSummaryLabel")->property("text").toString(), QString("已启用"));
        QVERIFY(objVisible(find(root, "chooseOptiFinePackageButton")));
        QVERIFY(objVisible(find(root, "optiFineGuidanceLabel")));
        QVERIFY(objVisible(find(root, "optiFinePageUrlLabel")));
        QVERIFY(objText(find(root, "optiFinePageUrlLabel")).contains(QString("optifine.net")));
        auto *guidance = qobject_cast<QQuickItem *>(find(root, "optiFineGuidanceLabel"));
        auto *url = qobject_cast<QQuickItem *>(find(root, "optiFinePageUrlLabel"));
        QVERIFY(guidance && url);
        QTRY_VERIFY(guidance->height() > 0 && url->height() > 0);
        QVERIFY(guidance->property("contentWidth").toReal() <= guidance->width() + 1);
        QTRY_VERIFY(guidance->mapToItem(url, QPointF(0, guidance->height())).y() < 0);
        QVERIFY(waitFor([&] { return !downloads.installReady(); }, 5000));
        QTRY_VERIFY(!find(root, "installButton")->property("enabled").toBool());
        QVERIFY(objVisible(find(root, "installBlockedLabel")));
        QVERIFY(objText(find(root, "installBlockedLabel")).contains(QString("OptiFine")));
        // 选择合法本地安装包：核对通过，启用安装；清除后再次缺包。
        const QString packagePath = fixturePath(QString("optifine/OptiFine_1.20.1_HD_U_I6.synthetic.jar"));
        QVERIFY(QFileInfo::exists(packagePath));
        QVERIFY(downloads.selectOptiFinePackage(packagePath));
        QVERIFY(waitFor([&] { return downloads.installReady(); }, 5000));
        QTRY_VERIFY(find(root, "installButton")->property("enabled").toBool());
        QVERIFY(objVisible(find(root, "optiFinePackageLabel")));
        QVERIFY(objText(find(root, "optiFinePackageLabel")).contains(QString("已核对本地安装包")));
        QVERIFY(objVisible(find(root, "clearOptiFinePackageButton")));
        QVERIFY(downloads.selectOptiFine(QString()));
        QTRY_VERIFY(!downloads.optiFineEnabled());
        QTRY_COMPARE(optiFineCombo->property("currentIndex").toInt(), 0);
        QCOMPARE(find(root, "optiFineSummaryLabel")->property("text").toString(), QString("不安装"));
        QTRY_VERIFY(find(root, "installButton")->property("enabled").toBool());
        QVERIFY(downloads.selectLoaderFamily(QString("none")));
        QTRY_COMPARE(downloads.loaderFamily(), QString("none"));
        QTRY_VERIFY(downloads.previewReady());

        // 自动版本切换：最新快照 → 选中 24w14a（样本带快照描述 → 预览就绪）；切回最新正式版恢复。
        downloads.setAutoVersion(QString("latestSnapshot"));
        QTRY_COMPARE(downloads.selectedVersionId(), QString("24w14a"));
        QTRY_COMPARE(autoVersion->property("currentIndex").toInt(), 1);
        QVERIFY(objText(find(root, "autoVersionInfoLabel")).contains(QString("最新快照：24w14a")));
        QTRY_VERIFY(downloads.previewReady());
        QTRY_VERIFY(find(root, "autoInstallButton")->property("enabled").toBool());
        QCOMPARE(objText(find(root, "detailVersionTitle")), QString("24w14a"));
        downloads.setAutoVersion(QString("latestRelease"));
        QTRY_COMPARE(downloads.selectedVersionId(), QString("1.20.1"));
        QTRY_COMPARE(autoVersion->property("currentIndex").toInt(), 0);
        QTRY_VERIFY(downloads.previewReady());
        QTRY_VERIFY(find(root, "autoInstallButton")->property("enabled").toBool());
    }

    // ---------------------------------------------------------------- 下载页：确认 → 进度 → 取消保留断点 → 续传完成
    void installConfirmProgressCancelAndResume()
    {
        IsolatedHome home;
        QTemporaryDir dir;
        Sample sample;
        sample.installRoot += "/" + QString(180, QLatin1Char('x'));
        sample.network.slowTimes.insert(sample.clientUrl, 1);
        sample.network.slowTotalMs.insert(sample.clientUrl, 1200);
        DownloadController downloads(sample.catalogSetup(), sample.installSetup());
        downloads.setDownloadOptions(quickOptions(0));
        AppController app(dir.path() + "/quit.json");
        app.setPersistConfirmOnClose(false);
        OnboardingController onboarding;
        QQmlApplicationEngine engine;
        QObject *root = loadShell(engine, &app, &downloads, &onboarding, false);
        QVERIFY2(root, "Main.qml failed to load");
        auto *window = qobject_cast<QWindow *>(root);
        QVERIFY(window);
        window->resize(760, 560);
        app.navigate("download");
        QTRY_VERIFY(find(root, "page-download") != nullptr);
        QVERIFY(waitFor([&] { return downloads.previewReady(); }, 15000));
        auto *list = qobject_cast<QQuickItem *>(find(root, "versionList"));
        auto *details = qobject_cast<QQuickItem *>(find(root, "detailScroll"));
        QVERIFY(list && details);
        QTRY_VERIFY(list->height() > 0 && details->height() > 0);
        QVERIFY(list->mapToItem(details, QPointF(0, list->height())).y() < 0);
        QVERIFY(find(root, "page-download")->property("contentHeight").toReal() > window->height());

        // 未打开前不创建确认和进度弹窗。
        QVERIFY(!find(root, "installConfirmDialog"));
        QVERIFY(!find(root, "installProgressDialog"));
        // 点击自动安装卡片「安装」→ 打开确认对话框（尚未开始安装）。
        QObject *autoInstallButton = find(root, "autoInstallButton");
        QVERIFY(autoInstallButton);
        QTRY_VERIFY(autoInstallButton->property("enabled").toBool());
        QVERIFY(invokeNoArg(autoInstallButton, "clicked"));
        QObject *confirmDialog = find(root, "installConfirmDialog");
        QVERIFY(confirmDialog);
        QTRY_VERIFY(objVisible(confirmDialog));
        QCOMPARE(confirmDialog->property("title").toString(), QString("确认安装"));
        QCOMPARE(objText(find(root, "installConfirmTitle")), QString("确认安装"));
        auto *location = qobject_cast<QQuickItem *>(find(root, "confirmGameRootLabel"));
        QVERIFY(location);
        QVERIFY(objText(location).contains(QString("游戏目录（安装位置）")));
        QVERIFY(objText(location).contains(sample.installRoot));
        QTRY_VERIFY(location->property("lineCount").toInt() > 1);
        QVERIFY(location->property("contentWidth").toReal() <= location->width() + 1);
        auto *scroll = qobject_cast<QQuickItem *>(find(root, "confirmScroll"));
        auto *start = qobject_cast<QQuickItem *>(find(root, "confirmInstallButton"));
        QVERIFY(scroll && start);
        QVERIFY(scroll->height() <= scroll->property("contentHeight").toReal() + 1);
        // 模拟更受限的可用高度，按钮留在滚动区之外。
        // 组件按需创建，Qt 在打开动画完成后才确定可用尺寸。
        QTRY_VERIFY(confirmDialog->property("opened").toBool());
        const auto originalHeight = window->height();
        const auto originalMinimum = window->minimumHeight();
        window->setMinimumHeight(300);
        window->resize(window->width(), 345);
        QTRY_VERIFY(scroll->height() > 0 && scroll->property("contentHeight").toReal() > scroll->height());
        QVERIFY(scroll->mapToItem(start, QPointF(0, scroll->height())).y() <= 0);
        QVERIFY(start->mapToScene(QPointF(0, start->height())).y() <= window->height());
        window->setMinimumHeight(originalMinimum);
        window->resize(window->width(), originalHeight);
        QCOMPARE(downloads.installing(), false);
        QCOMPARE(objText(find(root, "confirmVersionLabel")), QString("1.20.1（正式版）"));
        QVERIFY(objText(find(root, "confirmSummaryLabel")).contains(QString("预计下载")));
        QVERIFY(objText(find(root, "confirmSummaryLabel")).contains(QString("已可复用")));
        // 原版安装：清单为游戏本体 / 游戏资源 / 运行环境三组（附加组件与已可复用为空时不显示）。
        QVERIFY(find(root, "confirmGroup_game"));
        QVERIFY(find(root, "confirmGroup_assets"));
        QVERIFY(find(root, "confirmGroup_runtime"));
        QVERIFY(find(root, "confirmGroup_addons") == nullptr);
        QVERIFY(find(root, "confirmGroup_reusable") == nullptr);
        QVERIFY(objText(find(root, "confirmSourcePolicyLabel")).contains(QString("自动换源")));
        QVERIFY(objText(find(root, "confirmOptiFineLabel")).contains(QString("不安装")));
        QVERIFY(objText(find(root, "confirmVersionLabel")).contains(QString("1.20.1")));

        // 「取消」先验证：弹窗关闭、未开始安装；再次打开后点「开始安装」。
        QVERIFY(invokeNoArg(find(root, "cancelInstallConfirmButton"), "clicked"));
        QTRY_VERIFY(!find(root, "installConfirmDialog"));
        QCOMPARE(downloads.installing(), false);
        QCOMPARE(downloads.installState(), QString("idle"));
        QVERIFY(invokeNoArg(autoInstallButton, "clicked"));
        confirmDialog = find(root, "installConfirmDialog");
        QVERIFY(confirmDialog);
        QTRY_VERIFY(objVisible(confirmDialog));
        QVERIFY(invokeNoArg(find(root, "confirmInstallButton"), "clicked"));
        QTRY_VERIFY(downloads.installing());
        QTRY_VERIFY(!find(root, "installConfirmDialog"));
        QObject *progressDialog = find(root, "installProgressDialog");
        QVERIFY(progressDialog);
        QTRY_VERIFY(objVisible(progressDialog));
        QCOMPARE(progressDialog->property("title").toString(), QString("正在安装 1.20.1"));
        QCOMPARE(objText(find(root, "installProgressTitle")), QString("正在安装 1.20.1"));
        QVERIFY(find(root, "installProgressBar"));
        auto *progress = qobject_cast<QQuickItem *>(find(root, "progressScroll"));
        QVERIFY(progress);
        QTRY_VERIFY(progress->height() > 0);
        QVERIFY(progress->mapToScene(QPointF(0, progress->height())).y() < window->height());
        QVERIFY(find(root, "progressPhaseLabel"));
        QVERIFY(find(root, "cancelInstallButton"));

        // 在途进度（含在途字节）：进度条推进、文本显示在途/当前文件，仅由控制器进度信号驱动。
        QVERIFY2(waitFor([&] { return downloads.installing() && downloads.progressBytesInFlight() > 0; }, 6000),
                 "应观察到在途字节");
        QTRY_VERIFY(downloads.progressValue() > 0.0);
        QTRY_VERIFY(find(root, "installProgressBar")->property("value").toDouble() > 0.0);
        QTRY_VERIFY(objText(find(root, "progressTextLabel")).contains(QString("在途")));
        QTRY_VERIFY(!objText(find(root, "progressCurrentFileLabel")).isEmpty());
        QVERIFY(objText(find(root, "progressTextLabel")).contains(QString("个文件")));

        // 取消：保留 .part 断点，不视为失败；弹窗显示「已取消，已下载内容已保留，下次可续传」与继续/关闭。
        QVERIFY(invokeNoArg(find(root, "cancelInstallButton"), "clicked"));
        QTRY_VERIFY(waitFor([&] { return downloads.installState() == QString("cancelled") && !downloads.installing(); }, 10000));
        QCOMPARE(downloads.installResult().value(QString("cancelled")).toBool(), true);
        const QString target = sample.managedFile(QString("versions/1.20.1/1.20.1.jar"));
        const QString part = target + QString(".part");
        QVERIFY2(QFileInfo::exists(part), qPrintable(part));
        QVERIFY(QFileInfo::exists(part + QString(".meta")));
        QVERIFY(!QFileInfo::exists(target));
        QTRY_VERIFY(objVisible(progressDialog));
        QTRY_VERIFY(objVisible(find(root, "progressCancelledMessage")));
        QCOMPARE(objText(find(root, "progressCancelledMessage")),
                 QString("已取消，已下载内容已保留，下次可续传"));
        QVERIFY(objVisible(find(root, "closeProgressButton")));
        QObject *retryButton = find(root, "retryInstallButton");
        QVERIFY(retryButton);
        QTRY_VERIFY(objVisible(retryButton));
        QCOMPARE(objText(retryButton), QString("继续安装"));
        QVERIFY(!objVisible(find(root, "cancelInstallButton")));

        // 继续安装：从断点续传（fetch 收到 offset > 0），成功后显示完成摘要与启动入口。
        QVERIFY(invokeNoArg(retryButton, "clicked"));
        QTRY_VERIFY(downloads.installing());
        QTRY_VERIFY(waitFor([&] { return downloads.installState() == QString("succeeded") && !downloads.installing(); }, 15000));
        QVERIFY(!sample.network.resumeOffsets.value(sample.clientUrl).isEmpty());
        bool resumedFromOffset = false;
        for (const qint64 offset : sample.network.resumeOffsets.value(sample.clientUrl)) {
            if (offset > 0) resumedFromOffset = true;
        }
        QVERIFY2(resumedFromOffset, "继续安装应从 .part 断点续传（offset > 0）");
        QCOMPARE(readFile(target), sample.client);
        QVERIFY(!QFileInfo::exists(part));
        QVERIFY(!QFileInfo::exists(part + QString(".meta")));
        QTRY_VERIFY(objVisible(find(root, "installSuccessLabel")));
        QCOMPARE(objText(find(root, "installSuccessLabel")), QString("安装完成"));
        QTRY_VERIFY(objText(find(root, "installSummaryTextLabel")).contains(QString("已安装 1.20.1")));
        QVERIFY(objVisible(find(root, "launchGameButton")));
        QVERIFY(objVisible(find(root, "closeProgressButton")));
        QVERIFY(!objVisible(find(root, "cancelInstallButton")));

        // 关闭进度对话框：结果保留，下载页「查看安装结果」可重新打开，不轮询。
        QVERIFY(invokeNoArg(find(root, "closeProgressButton"), "clicked"));
        QTRY_VERIFY(!find(root, "installProgressDialog"));
        QObject *showProgress = find(root, "showProgressButton");
        QVERIFY(showProgress);
        QTRY_VERIFY(objVisible(showProgress));
        QCOMPARE(objText(showProgress), QString("查看安装结果"));
        QVERIFY(invokeNoArg(showProgress, "clicked"));
        progressDialog = find(root, "installProgressDialog");
        QVERIFY(progressDialog);
        QTRY_VERIFY(objVisible(progressDialog));
        QVERIFY(objVisible(find(root, "launchGameButton")));
        QVERIFY(invokeNoArg(find(root, "closeProgressButton"), "clicked"));
        QTRY_VERIFY(!find(root, "installProgressDialog"));
    }

    // ---------------------------------------------------------------- 下载页：失败恢复 → 重试成功 → 启动游戏回首页
    void installFailureRecoveryAndLaunchHome()
    {
        IsolatedHome home;
        QTemporaryDir dir;
        Sample sample;
        // 依赖库前两次返回损坏内容（首次安装：每源重试 1 次仍失败）；之后重试可得正确内容。
        sample.network.corruptTimes.insert(sample.libraryUrl, 2);
        DownloadController downloads(sample.catalogSetup(), sample.installSetup());
        downloads.setDownloadOptions(quickOptions(1));
        AppController app(dir.path() + "/quit.json");
        app.setPersistConfirmOnClose(false);
        OnboardingController onboarding;
        QQmlApplicationEngine engine;
        QObject *root = loadShell(engine, &app, &downloads, &onboarding, false);
        QVERIFY2(root, "Main.qml failed to load");
        app.navigate("download");
        QTRY_VERIFY(find(root, "page-download") != nullptr);
        QVERIFY(waitFor([&] { return downloads.previewReady(); }, 15000));

        QVERIFY(invokeNoArg(find(root, "autoInstallButton"), "clicked"));
        QObject *confirmDialog = find(root, "installConfirmDialog");
        QVERIFY(confirmDialog);
        QTRY_VERIFY(objVisible(confirmDialog));
        QVERIFY(invokeNoArg(find(root, "confirmInstallButton"), "clicked"));
        QTRY_VERIFY(downloads.installing());
        QObject *progressDialog = find(root, "installProgressDialog");
        QVERIFY(progressDialog);
        QTRY_VERIFY(objVisible(progressDialog));
        QTRY_VERIFY(waitFor([&] { return downloads.installState() == QString("failed") && !downloads.installing(); }, 15000));

        // 失败：原因 + 恢复操作 + 重试按钮；不显示完成/启动入口。
        QTRY_VERIFY(objVisible(find(root, "installErrorLabel")));
        QVERIFY(!objText(find(root, "installErrorLabel")).isEmpty());
        QVERIFY(objText(find(root, "installErrorLabel")).contains(QString("未完成"))
                || objText(find(root, "installErrorLabel")).contains(QString("校验"))
                || objText(find(root, "installErrorLabel")).contains(QString("失败")));
        QVERIFY(objVisible(find(root, "installRecoveryActionsLabel")));
        QVERIFY(!objVisible(find(root, "launchGameButton")));
        QObject *retryButton = find(root, "retryInstallButton");
        QTRY_VERIFY(objVisible(retryButton));
        QCOMPARE(objText(retryButton), QString("重试安装"));
        QVERIFY(!objVisible(find(root, "cancelInstallButton")));

        // 重试：已校验文件复用，补齐依赖库 → 成功。
        QVERIFY(invokeNoArg(retryButton, "clicked"));
        QTRY_VERIFY(waitFor([&] { return downloads.installState() == QString("succeeded") && !downloads.installing(); }, 15000));
        QVERIFY(downloads.installResult().value(QString("reused")).toInt() >= 4);
        QCOMPARE(readFile(sample.managedFile(QString("libraries/com/example/example/1.0/example-1.0.jar"))), sample.library);
        QTRY_VERIFY(objVisible(find(root, "launchGameButton")));
        QVERIFY(objText(find(root, "installSummaryTextLabel")).contains(QString("已安装 1.20.1")));

        // 「启动游戏」：关闭进度对话框并跳回首页（app.navigate("home") → Main 切换导航）。
        QSignalSpy navSpy(&app, &AppController::navigationRequested);
        QVERIFY(invokeNoArg(find(root, "launchGameButton"), "clicked"));
        QTRY_COMPARE(navSpy.count(), 1);
        QCOMPARE(navSpy.at(0).at(0).toString(), QString("home"));
        QTRY_COMPARE(root->property("currentNav").toString(), QString("home"));
        QTRY_VERIFY(find(root, "page-download") == nullptr);
        QVERIFY(find(root, "page-home") != nullptr || objVisible(find(root, "pagePlaceholder")));
    }

    // 主窗口动态管理新建实例窗口与实例管理窗口：单个新建窗口、按 id 唯一管理窗口、closing 清理、
    // 窗口打开不阻塞主界面切换、主窗口真正关闭时一并关闭受管子窗口。
    void instanceWindowsManagedByMain()
    {
        IsolatedHome home;
        QTemporaryDir dir;
        AppController app(dir.path() + "/quit.json");
        app.setPersistConfirmOnClose(false);
        OnboardingController onboarding;
        GameDirectoryController directory(dir.filePath("instances.json"));
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("gameDirectory", &directory);
        QObject *root = loadShell(engine, &app, nullptr, &onboarding, false);
        QVERIFY2(root, "Main.qml failed to load");
        auto *main = qobject_cast<QWindow *>(root);
        QVERIFY(main);
        main->show();
        QTRY_VERIFY(main->isVisible());
        const auto findWindow = [](const QString &objectName) -> QWindow * {
            for (auto *w : QGuiApplication::topLevelWindows()) {
                if (w->isVisible() && w->objectName() == objectName)
                    return w;
            }
            return nullptr;
        };
        const auto findInstanceWindow = [](const QString &id) -> QWindow * {
            for (auto *w : QGuiApplication::topLevelWindows()) {
                if (w->isVisible() && w->objectName() == QString("instanceWindow")
                        && w->property("instanceId").toString() == id)
                    return w;
            }
            return nullptr;
        };

        // 1) 添加实例窗口：按需创建；初始页签按调用参数传入；已打开时不重复创建，切页签并置前。
        QVERIFY(QMetaObject::invokeMethod(root, "openNewInstanceWindow", Q_ARG(QVariant, "pack")));
        QWindow *wizard = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((wizard = findWindow("newInstanceWindow")) != nullptr, 5000);
        QCOMPARE(wizard->property("initialTab").toString(), QString("pack"));
        QCOMPARE(wizard->property("currentTab").toString(), QString("pack"));
        QVERIFY(QMetaObject::invokeMethod(root, "openNewInstanceWindow", Q_ARG(QVariant, "custom")));
        QTest::qWait(80);
        int wizardCount = 0;
        for (auto *w : QGuiApplication::topLevelWindows()) {
            if (w->objectName() == "newInstanceWindow" && w->isVisible())
                ++wizardCount;
        }
        QCOMPARE(wizardCount, 1);
        QCOMPARE(wizard->property("currentTab").toString(), QString("custom"));
        // 窗口打开时主窗口仍可切换页面（不阻塞、不模态）。
        QVERIFY(QMetaObject::invokeMethod(root, "navigate", Q_ARG(QVariant, "download")));
        QTRY_VERIFY(find(root, "page-download") != nullptr);
        // 窗口自行 close()；主窗口经 closing 清理引用与组件，窗口对象被销毁。
        QPointer<QWindow> wizardGuard(wizard);
        wizard->close();
        QTRY_VERIFY(wizardGuard.isNull());
        QVERIFY(root->property("newInstanceWindow").isNull());

        // 页面到主窗口的软连接：实例页顶部「添加实例」直接打开新建窗口（默认自定义页签）。
        QVERIFY(QMetaObject::invokeMethod(root, "navigate", Q_ARG(QVariant, "instances")));
        QTRY_VERIFY(find(root, "page-instances") != nullptr);
        QVERIFY(invokeNoArg(find(root, "addInstanceButton"), "clicked"));
        QWindow *wizard2 = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((wizard2 = findWindow("newInstanceWindow")) != nullptr, 5000);
        QCOMPARE(wizard2->property("currentTab").toString(), QString("custom"));
        QPointer<QWindow> wizard2Guard(wizard2);
        wizard2->close();
        QTRY_VERIFY(wizard2Guard.isNull());

        // 2) 实例管理窗口：每个 id 只开一个；不同 id 可并存；重复打开同一 id 复用；不依赖主窗口选中项。
        QVERIFY(QMetaObject::invokeMethod(root, "openInstanceWindow", Q_ARG(QVariant, "id-a")));
        QWindow *first = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((first = findInstanceWindow("id-a")) != nullptr, 5000);
        QCOMPARE(first->property("instanceId").toString(), QString("id-a"));
        QVERIFY(QMetaObject::invokeMethod(root, "openInstanceWindow", Q_ARG(QVariant, "id-b")));
        QWindow *second = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((second = findInstanceWindow("id-b")) != nullptr, 5000);
        QVERIFY(second != first);
        QVERIFY(QMetaObject::invokeMethod(root, "openInstanceWindow", Q_ARG(QVariant, "id-a")));
        QTest::qWait(80);
        int aCount = 0;
        for (auto *w : QGuiApplication::topLevelWindows()) {
            if (w->objectName() == "instanceWindow" && w->property("instanceId").toString() == "id-a"
                    && w->isVisible())
                ++aCount;
        }
        QCOMPARE(aCount, 1);
        QCOMPARE(findInstanceWindow("id-a"), first);
        // 关闭一个：其对象销毁、另一个不受影响；同一 id 再开得到新窗口。
        QPointer<QWindow> firstGuard(first);
        first->close();
        QTRY_VERIFY(firstGuard.isNull());
        QTRY_VERIFY(findInstanceWindow("id-b") == second);
        QVERIFY(QMetaObject::invokeMethod(root, "openInstanceWindow", Q_ARG(QVariant, "id-a")));
        QWindow *again = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((again = findInstanceWindow("id-a")) != nullptr, 5000);
        QVERIFY(again != second);

        // 3) 主窗口真正关闭时一并关闭受管子窗口；退出确认仍走 AppController 流程。
        QPointer<QWindow> secondGuard(second);
        QPointer<QWindow> againGuard(again);
        main->close();
        QTRY_COMPARE(app.quitDialogVisible(), true);
        QTRY_VERIFY(second->isVisible());
        QVERIFY(invokeNoArg(find(root, "quitConfirmButton"), "clicked"));
        QTRY_COMPARE(app.quitting(), true);
        // 退出确认通过后主窗口真正关闭：onClosing 接受关闭并一并关闭受管子窗口（退出逻辑仍走 AppController）。
        main->close();
        QTRY_VERIFY(secondGuard.isNull());
        QTRY_VERIFY(againGuard.isNull());
        QCOMPARE(app.quitting(), true);
    }
};

int main(int argc, char **argv)
{
    // 测试统一走 offscreen，避免弹出窗口/依赖桌面会话；并隔离 HOME/XDG，防止读写真实用户配置。
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    static QTemporaryDir userHome;
    qputenv("HOME", userHome.path().toUtf8());
    qputenv("XDG_CONFIG_HOME", (userHome.path() + "/.config").toUtf8());
    qputenv("XDG_DATA_HOME", (userHome.path() + "/.local/share").toUtf8());
    qputenv("XDG_CACHE_HOME", (userHome.path() + "/.cache").toUtf8());
    QDir().mkpath(userHome.path() + "/.config");
    QDir().mkpath(userHome.path() + "/.local/share");
    QDir().mkpath(userHome.path() + "/.cache");
    QGuiApplication app(argc, argv);
    QmlShellTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_qmlshell.moc"
