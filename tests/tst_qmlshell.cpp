// QML 外壳与下载页的 offscreen 测试（工单 04）：
//  - 外壳：单窗口/导航/按需加载/占位/关闭确认/引导显示与重开；
//  - 下载页：版本分区折叠与搜索、空态、选中版本详情、加载器与 OptiFine 选择、安装清单五组、
//    确认对话框、进度/取消续传/失败恢复/完成后启动入口、其他下载占位；
//  - 安装流程走真实 DownloadController::installVersion（真实下载引擎），仅网络取数用假 CatalogFetch/DownloadFetch。
#include "appcontroller.h"
#include "downloadcontroller.h"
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
#include <QWindow>

#include <functional>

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
class FakeNet {
public:
    mutable QMutex mutex;
    QHash<QString, QByteArray> bodies;
    mutable QHash<QString, int> slowTimes;
    mutable QHash<QString, int> slowTotalMs;
    mutable QHash<QString, int> corruptTimes;
    mutable QHash<QString, QVector<qint64>> resumeOffsets;

    CatalogFetch catalogFetch() const
    {
        return [this](const QUrl &url, QByteArray *body, QString *error) {
            const auto key = url.toString();
            QMutexLocker lock(&mutex);
            if (!bodies.contains(key)) {
                *error = QString("HTTP 404：") + key;
                return false;
            }
            *body = bodies.value(key);
            return true;
        };
    }

    DownloadFetch downloadFetch() const
    {
        return [this](const QUrl &url, const DownloadResume &resume, DownloadResponse *response,
                      QString *error) {
            const auto key = url.toString();
            int slowLeft = 0;
            QByteArray content;
            {
                QMutexLocker lock(&mutex);
                resumeOffsets[key].append(resume.offset);
                slowLeft = slowTimes.value(key);
                if (slowLeft > 0) slowTimes[key] = slowLeft - 1;
                content = bodies.value(key);
            }
            const QByteArray etag = QByteArray("etag-") + key.toUtf8();
            if (slowLeft > 0 && !content.isEmpty()) {
                // 慢速下载：分步上报在途字节；取消时返回已收前缀，供引擎保留 .part 断点。
                const int totalMs = slowTotalMs.value(key, 1200);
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
            if (!bodies.contains(key)) {
                *error = QString("HTTP 404：") + key;
                return false;
            }
            {
                QMutexLocker lock(&mutex);
                const int corrupt = corruptTimes.value(key);
                if (corrupt > 0) {
                    corruptTimes[key] = corrupt - 1;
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
    void shellNavigationAndLazyLoading()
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
        QObject *dialog = find(root, "quitConfirmDialog");
        QVERIFY(dialog);
        QCOMPARE(dialog->property("title").toString(), QString("退出启动器"));
        QCOMPARE(objVisible(dialog), false);

        // 点窗口关闭：onClosing 拦截并调 requestClose，不直接退出；弹窗显示说明。
        window->close();
        QTRY_COMPARE(app.quitDialogVisible(), true);
        QCOMPARE(app.quitting(), false);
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
        QTRY_VERIFY(!objVisible(dialog));
        QCOMPARE(app.quitting(), false);
        QVERIFY(window->isVisible());

        // 直接调用 requestClose → 弹窗 → cancelClose：同样只关弹窗。
        app.requestClose();
        QTRY_COMPARE(app.quitDialogVisible(), true);
        QTRY_VERIFY(objVisible(dialog));
        app.cancelClose();
        QTRY_COMPARE(app.quitDialogVisible(), false);
        QTRY_VERIFY(!objVisible(dialog));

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
        QTRY_VERIFY(objVisible(dialog));
        QTRY_VERIFY(objText(find(root, "quitDescriptionLabel")).contains("下载或安装（1.20.1）"));
        QVERIFY(objText(find(root, "quitDescriptionLabel")).contains("已下载的部分会保留"));
        QVERIFY(invokeNoArg(confirmButton, "clicked"));
        QTRY_COMPARE(app.quitting(), true);
        QCOMPARE(cancelled, 1);
        QCOMPARE(detached, 1);
        QCOMPARE(quitSpy.count(), 1);
        QCOMPARE(app.activeTaskCount(), 0);
        QTRY_COMPARE(app.quitDialogVisible(), false);
        QTRY_VERIFY(!objVisible(dialog));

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

        // 其他下载：四张占位卡片；模组卡片可跳到模组页，其余显示「即将提供」。
        QVERIFY(find(root, "otherDownload_mods"));
        QVERIFY(find(root, "otherDownload_modpacks"));
        QVERIFY(find(root, "otherDownload_resourcepacks"));
        QVERIFY(find(root, "otherDownload_shaders"));
        QCOMPARE(objText(find(root, "otherDownloadName_mods")), QString("模组"));
        QCOMPARE(objText(find(root, "otherDownloadName_modpacks")), QString("整合包"));
        QCOMPARE(objText(find(root, "otherDownloadName_resourcepacks")), QString("资源包"));
        QCOMPARE(objText(find(root, "otherDownloadName_shaders")), QString("光影包"));
        QCOMPARE(objText(find(root, "otherDownloadHint_modpacks")), QString("即将提供"));
        QCOMPARE(objText(find(root, "otherDownloadHint_resourcepacks")), QString("即将提供"));
        QCOMPARE(objText(find(root, "otherDownloadHint_shaders")), QString("即将提供"));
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
        app.navigate("download");
        QTRY_VERIFY(find(root, "page-download") != nullptr);
        QVERIFY(waitFor([&] { return downloads.previewReady(); }, 15000));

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
        QTRY_VERIFY(!objVisible(confirmDialog));
        QCOMPARE(downloads.installing(), false);
        QCOMPARE(downloads.installState(), QString("idle"));
        QVERIFY(invokeNoArg(autoInstallButton, "clicked"));
        QTRY_VERIFY(objVisible(confirmDialog));
        QVERIFY(invokeNoArg(find(root, "confirmInstallButton"), "clicked"));
        QTRY_VERIFY(downloads.installing());
        QTRY_VERIFY(!objVisible(confirmDialog));
        QObject *progressDialog = find(root, "installProgressDialog");
        QVERIFY(progressDialog);
        QTRY_VERIFY(objVisible(progressDialog));
        QCOMPARE(progressDialog->property("title").toString(), QString("正在安装 1.20.1"));
        QCOMPARE(objText(find(root, "installProgressTitle")), QString("正在安装 1.20.1"));
        QVERIFY(find(root, "installProgressBar"));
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
        QTRY_VERIFY(!objVisible(progressDialog));
        QObject *showProgress = find(root, "showProgressButton");
        QVERIFY(showProgress);
        QTRY_VERIFY(objVisible(showProgress));
        QCOMPARE(objText(showProgress), QString("查看安装结果"));
        QVERIFY(invokeNoArg(showProgress, "clicked"));
        QTRY_VERIFY(objVisible(progressDialog));
        QVERIFY(objVisible(find(root, "launchGameButton")));
        QVERIFY(invokeNoArg(find(root, "closeProgressButton"), "clicked"));
        QTRY_VERIFY(!objVisible(progressDialog));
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
