// 实例文件服务（InstanceFiles）与实例管理窗口（InstanceWindow 及分区 QML）的自动化测试。
// 覆盖：实例隔离与目录穿越/符号链接防护、文件启停/添加/导入/删除、日志读取/搜索/导出、
// 真实 servers.dat（写回 raw NBT、兼容读取旧 gzip）与损坏保护、世界与截图、窗口固定实例与 11 个分区、
// 启动/结束进程确认、运行中保护、启动失败与实例被删除、设置开关/Java 指派/备注、导出 LQJ 窗口清理。
// 窗口测试用 FakeInstances 注入与运行时一致的实例接口；InstanceFiles 与 InstanceStore 均为真实实现。
#include "i18n.h"
#include "instancefiles.h"
#include "instances.h"

#include <QBuffer>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QMetaObject>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QScopedPointer>
#include <QSet>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <QWindow>

#include <zlib.h>

namespace {

void putFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("test file could not be written: %s", qPrintable(path));
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

QByteArray gzipBytes(const QByteArray &raw)
{
    z_stream zs{};
    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        return {};
    QByteArray input = raw;
    zs.next_in = reinterpret_cast<Bytef *>(input.data());
    zs.avail_in = static_cast<uInt>(input.size());
    QByteArray out;
    char buffer[4096];
    int ret = Z_OK;
    do {
        zs.next_out = reinterpret_cast<Bytef *>(buffer);
        zs.avail_out = sizeof(buffer);
        ret = deflate(&zs, Z_FINISH);
        out.append(buffer, static_cast<int>(sizeof(buffer) - zs.avail_out));
    } while (ret == Z_OK);
    deflateEnd(&zs);
    return ret == Z_STREAM_END ? out : QByteArray();
}

QByteArray pngBytes(int width = 2, int height = 3)
{
    QImage image(width, height, QImage::Format_ARGB32);
    image.fill(QColor(40, 120, 200));
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "PNG")) qFatal("test PNG could not be encoded");
    return bytes;
}

QVariantMap entryNamed(const QVariantList &list, const QString &name)
{
    for (const QVariant &value : list) {
        const QVariantMap map = value.toMap();
        if (map.value(QStringLiteral("name")).toString() == name) return map;
    }
    return {};
}

bool hasEntry(const QVariantList &list, const QString &name)
{
    return !entryNamed(list, name).isEmpty();
}

QStringList pathsOf(const QVariantList &list)
{
    QStringList out;
    for (const QVariant &value : list) out << value.toMap().value(QStringLiteral("path")).toString();
    return out;
}

// 最小实例夹具：游戏目录 + 有效版本描述 + 假 Java；两个实例分别建立，互不共享实例目录。
struct Base {
    QTemporaryDir temp;
    QString game;
    QString version;
    QString java;
    QString instancesFile;
    QString instancesRoot;

    Base()
    {
        game = temp.filePath(QStringLiteral("game"));
        version = game + QStringLiteral("/versions/1.20.1");
        java = temp.filePath(QStringLiteral("jdk")) + QStringLiteral("/bin/java");
        instancesFile = temp.filePath(QStringLiteral("instances.json"));
        instancesRoot = temp.filePath(QStringLiteral("instances"));
        putFile(version + QStringLiteral("/1.20.1.json"),
                QByteArrayLiteral("{\"id\":\"1.20.1\",\"mainClass\":\"net.minecraft.client.main.Main\"}"));
        putFile(java, QByteArrayLiteral("#!/bin/sh\nexit 0\n"));
        QFile::setPermissions(java, QFileDevice::ExeOwner | QFileDevice::ReadOwner);
    }

    GameInstance makeInstance(const QString &name)
    {
        InstanceStore store(instancesFile, instancesRoot);
        InstanceRequest request;
        request.versionDirectory = version;
        request.name = name;
        request.javaExecutable = java;
        QString error;
        const GameInstance created = store.create(request, &error);
        if (!created.isValid()) qFatal("instance create failed: %s", qPrintable(error));
        return created;
    }
};

// 与运行时约定一致的假实例控制器：instanceDetails/updateInstance/launchInstance/stopInstance/
// runningInstanceId/launchChanged/instancesChanged。只用于窗口 QML 测试，不替代 InstanceFiles。
class FakeInstances : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString runningInstanceId READ runningInstanceId NOTIFY launchChanged)
    Q_PROPERTY(QString currentInstanceId READ currentInstanceId NOTIFY launchChanged)
    Q_PROPERTY(bool running READ running NOTIFY launchChanged)
    Q_PROPERTY(QString launchState READ launchState NOTIFY launchChanged)
    Q_PROPERTY(QString launchPhaseText READ launchPhaseText NOTIFY launchChanged)
    Q_PROPERTY(QString launchFailureReason READ launchFailureReason NOTIFY launchChanged)
    Q_PROPERTY(QString launchSuggestion READ launchSuggestion NOTIFY launchChanged)
    Q_PROPERTY(QString launchLogExcerpt READ launchLogExcerpt NOTIFY launchChanged)
    Q_PROPERTY(QString actionError READ actionError NOTIFY launchChanged)
public:
    QString runningId;
    QString state = QStringLiteral("idle");
    QString phaseText;
    QString failureReason;
    QString suggestion;
    QString excerpt;
    QString errorText;
    bool failLaunch = false;
    bool failUpdate = false;
    // 模拟真实控制器：instanceDetails 每次按当前界面语言渲染 loaderText/javaText。
    bool localizedDetail = false;
    int launchCount = 0;
    int stopCount = 0;
    QHash<QString, QVariantMap> data;

    QString runningInstanceId() const { return runningId; }
    QString currentInstanceId() const { return runningId; }
    bool running() const { return !runningId.isEmpty(); }
    QString launchState() const { return state; }
    QString launchPhaseText() const { return phaseText; }
    QString launchFailureReason() const { return failureReason; }
    QString launchSuggestion() const { return suggestion; }
    QString launchLogExcerpt() const { return excerpt; }
    QString actionError() const { return errorText; }

    void forceRunning(const QString &id)
    {
        runningId = id;
        state = QStringLiteral("running");
        emit launchChanged();
    }

    Q_INVOKABLE QVariantMap instanceDetails(const QString &id)
    {
        QVariantMap map = data.value(id);
        if (localizedDetail && !map.isEmpty()) {
            map.insert(QStringLiteral("loaderText"), i18n::text("instance.loader.vanilla"));
            map.insert(QStringLiteral("javaText"), i18n::text("instance.java.summary.follow"));
        }
        return map;
    }

    Q_INVOKABLE bool updateInstance(const QString &id, const QVariantMap &values)
    {
        if (failUpdate || !data.contains(id)) return false;
        QVariantMap &map = data[id];
        for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
            if (it.key() == QStringLiteral("javaChoice")) {
                const QString choice = it.value().toString();
                map.insert(QStringLiteral("javaChoice"), choice);
                map.insert(QStringLiteral("javaText"), choice.isEmpty() ? QStringLiteral("系统 Java 17") : choice);
            } else {
                map.insert(it.key(), it.value());
            }
        }
        emit instancesChanged();
        return true;
    }

    Q_INVOKABLE bool launchInstance(const QString &id)
    {
        ++launchCount;
        errorText.clear();
        if (failLaunch || !data.contains(id)) {
            state = QStringLiteral("failed");
            failureReason = QStringLiteral("缺少 Java 运行时");
            suggestion = QStringLiteral("请在「设置」里选择兼容的 Java 运行时后重试。");
            excerpt = QStringLiteral("Error: Java runtime not found");
            errorText = QStringLiteral("测试：无法启动实例");
            emit launchChanged();
            return false;
        }
        runningId = id;
        state = QStringLiteral("running");
        phaseText.clear();
        failureReason.clear();
        suggestion.clear();
        excerpt.clear();
        emit launchChanged();
        return true;
    }

    Q_INVOKABLE bool stopInstance(const QString &id)
    {
        if (runningId != id) {
            errorText = QStringLiteral("没有正在运行的实例");
            return false;
        }
        ++stopCount;
        runningId.clear();
        state = QStringLiteral("idle");
        errorText.clear();
        emit launchChanged();
        return true;
    }

    void removeInstance(const QString &id)
    {
        data.remove(id);
        if (runningId == id) {
            runningId.clear();
            state = QStringLiteral("idle");
            emit launchChanged();
        }
        emit instancesChanged();
    }

signals:
    void instancesChanged();
    void launchChanged();
};

// 与 SettingsController 同名的全局检查开关（verifyGame / verifyJava）。
class FakeSettings : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool verifyGame READ verifyGame WRITE setVerifyGame NOTIFY changed)
    Q_PROPERTY(bool verifyJava READ verifyJava WRITE setVerifyJava NOTIFY changed)
public:
    bool verifyGame() const { return m_game; }
    bool verifyJava() const { return m_java; }
    void setVerifyGame(bool value) { if (m_game == value) return; m_game = value; emit changed(); }
    void setVerifyJava(bool value) { if (m_java == value) return; m_java = value; emit changed(); }
signals:
    void changed();
private:
    bool m_game = true;
    bool m_java = true;
};

QVariantMap instanceMap(const QVariantMap &extra = {})
{
    QVariantMap map;
    map.insert(QStringLiteral("id"), QStringLiteral("id"));
    map.insert(QStringLiteral("name"), QStringLiteral("name"));
    map.insert(QStringLiteral("group"), QString());
    map.insert(QStringLiteral("icon"), QString());
    map.insert(QStringLiteral("directory"), QString());
    map.insert(QStringLiteral("versionDirectory"), QString());
    map.insert(QStringLiteral("gameVersion"), QStringLiteral("1.20.1"));
    map.insert(QStringLiteral("loaderText"), QString());
    map.insert(QStringLiteral("javaChoice"), QString());
    map.insert(QStringLiteral("javaText"), QStringLiteral("系统 Java 17"));
    map.insert(QStringLiteral("notes"), QString());
    map.insert(QStringLiteral("useGlobalChecks"), true);
    map.insert(QStringLiteral("verifyGame"), true);
    map.insert(QStringLiteral("verifyJava"), true);
    for (auto it = extra.constBegin(); it != extra.constEnd(); ++it) map.insert(it.key(), it.value());
    return map;
}

void seedFake(FakeInstances &fake, const GameInstance &instance, const QVariantMap &extra = {})
{
    QVariantMap map = instanceMap(extra);
    map.insert(QStringLiteral("id"), instance.id);
    map.insert(QStringLiteral("name"), instance.name);
    map.insert(QStringLiteral("directory"), instance.directory);
    map.insert(QStringLiteral("versionDirectory"), instance.versionDirectory);
    map.insert(QStringLiteral("gameVersion"), instance.gameVersion);
    map.insert(QStringLiteral("group"), instance.group);
    map.insert(QStringLiteral("icon"), instance.icon);
    map.insert(QStringLiteral("notes"), instance.notes);
    for (auto it = extra.constBegin(); it != extra.constEnd(); ++it) map.insert(it.key(), it.value());
    fake.data.insert(instance.id, map);
}

// 语言切换测试用：把 HOME / XDG_DATA_HOME 隔离到临时目录，避免读写玩家真实的 language.txt 与设置。
struct TempAppData {
    QTemporaryDir dir;
    QByteArray oldXdg;
    bool hadXdg = false;
    QByteArray oldHome;
    bool hadHome = false;

    TempAppData()
    {
        hadXdg = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        oldXdg = qgetenv("XDG_DATA_HOME");
        qputenv("XDG_DATA_HOME", (dir.path() + QStringLiteral("/share")).toUtf8());
        hadHome = qEnvironmentVariableIsSet("HOME");
        oldHome = qgetenv("HOME");
        QDir().mkpath(dir.path() + QStringLiteral("/home"));
        qputenv("HOME", (dir.path() + QStringLiteral("/home")).toUtf8());
    }
    ~TempAppData()
    {
        if (hadXdg) qputenv("XDG_DATA_HOME", oldXdg);
        else qunsetenv("XDG_DATA_HOME");
        if (hadHome) qputenv("HOME", oldHome);
        else qunsetenv("HOME");
    }
};

// 窗口/分区里声明的文件对话框（含 id 的 FileDialog 是 QObject 子对象，不一定是可见项）。
QList<QObject *> findFileDialogs(QObject *root)
{
    QList<QObject *> result;
    if (!root) return result;
    const auto objects = root->findChildren<QObject *>();
    for (QObject *object : objects) {
        const QMetaObject *meta = object->metaObject();
        if (!QString::fromLatin1(meta->className()).contains(QStringLiteral("FileDialog"))) continue;
        if (meta->indexOfProperty("acceptLabel") < 0 || meta->indexOfProperty("rejectLabel") < 0
            || meta->indexOfProperty("fileMode") < 0 || meta->indexOfProperty("title") < 0)
            continue;
        result << object;
    }
    return result;
}

QObject *fileDialogTitled(QObject *root, const QString &title)
{
    for (QObject *dialog : findFileDialogs(root)) {
        if (dialog->property("title").toString() == title) return dialog;
    }
    return nullptr;
}

QObject *findByName(QObject *root, const QString &name)
{
    if (!root) return nullptr;
    if (root->objectName() == name) return root;
    const auto children = root->children();
    for (QObject *child : children) {
        if (QObject *found = findByName(child, name)) return found;
    }
    return nullptr;
}

QQuickItem *findText(QQuickItem *parent, const QString &text)
{
    if (!parent || !parent->isVisible()) return nullptr;
    if (parent->property("text").toString() == text && parent->width() > 0) return parent;
    for (QQuickItem *item : parent->childItems()) {
        if (QQuickItem *found = findText(item, text)) return found;
    }
    return nullptr;
}

QQuickItem *findTextContaining(QQuickItem *parent, const QString &needle)
{
    if (!parent || !parent->isVisible()) return nullptr;
    if (parent->property("text").toString().contains(needle) && parent->width() > 0) return parent;
    for (QQuickItem *item : parent->childItems()) {
        if (QQuickItem *found = findTextContaining(item, needle)) return found;
    }
    return nullptr;
}

QQuickItem *findItemByName(QQuickItem *root, const QString &name)
{
    if (!root) return nullptr;
    if (root->objectName() == name) return root;
    for (QQuickItem *child : root->childItems()) {
        if (QQuickItem *found = findItemByName(child, name)) return found;
    }
    return nullptr;
}

QQuickItem *visibleItem(QObject *root, const QString &name)
{
    auto *window = qobject_cast<QQuickWindow *>(root);
    auto *item = window ? findItemByName(window->contentItem(), name) : nullptr;
    if (!item) item = qobject_cast<QQuickItem *>(findByName(root, name));
    return item && item->isVisible() ? item : nullptr;
}

// 目标位置是否真的可点：Qt Quick Controls 的模态对话框关闭时会播放退出过渡
// （org.kde.desktop 的 Dialog 会淡出遮罩），过渡期间 QQuickOverlay 仍可见并拦截鼠标。
// 用「点击位置命中的顶层内容项是目标自身或祖先」判断目标是否被遮罩盖住，比固定 sleep
// 或只看某个按钮隐藏更可靠。
bool clickReachesItem(QQuickItem *item)
{
    if (!item || !item->isVisible() || !item->isEnabled()) return false;
    QQuickWindow *window = item->window();
    if (!window || !window->contentItem()) return false;
    const QPoint point = item->mapToScene(item->boundingRect().center()).toPoint();
    QQuickItem *hit = window->contentItem()->childAt(point.x(), point.y());
    for (QQuickItem *ancestor = item; ancestor; ancestor = ancestor->parentItem()) {
        if (ancestor == hit) return true;
    }
    return false;
}

// 模态遮罩是否仍可见（对话框打开中或退出过渡尚未结束）。
bool modalOverlayActive(QQuickWindow *window)
{
    if (!window || !window->contentItem()) return false;
    const auto children = window->contentItem()->childItems();
    for (QQuickItem *child : children) {
        if (child->inherits("QQuickOverlay")) return child->isVisible();
    }
    return false;
}

void pressItem(QQuickItem *item)
{
    QVERIFY2(item, "item missing");
    // 等布局稳定再取屏幕坐标，避免刚加载的分区还没完成排版时点到旧位置。
    QTest::qWait(30);
    QCoreApplication::processEvents();
    QVERIFY2(item->isVisible(), qPrintable(item->objectName() + " is hidden"));
    QVERIFY2(item->isEnabled(), qPrintable(item->objectName() + " is disabled"));
    QQuickWindow *window = item->window();
    QVERIFY(window);
    // 等目标不再被关闭过渡中的模态遮罩盖住再点，避免点击被遮罩吞掉。
    QTRY_VERIFY_WITH_TIMEOUT(clickReachesItem(item), 5000);
    const QPoint point = item->mapToScene(item->boundingRect().center()).toPoint();
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
}

struct QmlFixture {
    Base base;
    InstanceFiles files;
    FakeInstances fake;
    FakeSettings fakeSettings;
    QQmlEngine engine;
    QScopedPointer<QQmlComponent> component;
    QPointer<QQuickWindow> win;
    QStringList warnings;

    QmlFixture() : files(base.instancesFile, base.instancesRoot)
    {
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &list) {
            for (const QQmlError &error : list) warnings << error.toString();
        });
        engine.rootContext()->setContextProperty(QStringLiteral("instances"), &fake);
        engine.rootContext()->setContextProperty(QStringLiteral("instanceFiles"), &files);
        engine.rootContext()->setContextProperty(QStringLiteral("settings"), &fakeSettings);
        // 与 main.cpp 相同：注入 i18n 上下文，并在语言切换后让引擎重新求值 qsTrId 绑定。
        I18n *i18nContext = I18n::instance();
        engine.rootContext()->setContextProperty(QStringLiteral("i18n"), i18nContext);
        QObject::connect(i18nContext, &I18n::languageChanged, &engine, [this] { engine.retranslate(); });
    }
    ~QmlFixture() { cleanup(); }

    void cleanup()
    {
        const auto windows = QGuiApplication::topLevelWindows();
        for (QWindow *window : windows) {
            auto *quick = qobject_cast<QQuickWindow *>(window);
            if (quick && (quick->objectName() == QStringLiteral("instanceWindow")
                          || quick->objectName() == QStringLiteral("packExportWindow"))) {
                quick->close();
            }
        }
        for (int i = 0; i < 8; ++i) QCoreApplication::processEvents();
        if (win) {
            win->close();
            QCoreApplication::processEvents();
            if (win) delete win.data();
        }
        for (int i = 0; i < 8; ++i) QCoreApplication::processEvents();
    }

    void load(const QString &instanceId)
    {
        const QString path = QFINDTESTDATA("../qml/dialogs/InstanceWindow.qml");
        QVERIFY2(!path.isEmpty(), "InstanceWindow.qml not found");
        component.reset(new QQmlComponent(&engine, QUrl::fromLocalFile(path)));
        if (component->status() != QQmlComponent::Ready) {
            QStringList errors;
            for (const QQmlError &error : component->errors()) errors << error.toString();
            QVERIFY2(false, qPrintable("InstanceWindow.qml failed to load:\n" + errors.join("\n")));
        }
        QVariantMap initial;
        initial.insert(QStringLiteral("instanceId"), instanceId);
        QObject *object = component->createWithInitialProperties(initial, engine.rootContext());
        win = qobject_cast<QQuickWindow *>(object);
        QVERIFY2(win, qPrintable("InstanceWindow is not a window: " + component->errorString()));
        win->show();
        QTRY_VERIFY_WITH_TIMEOUT(win && win->isVisible(), 5000);
    }

    void assertNoWarnings()
    {
        QVERIFY2(warnings.isEmpty(), qPrintable(QStringLiteral("QML warnings:\n") + warnings.join("\n")));
    }
};

// 在实例 a 里准备一套真实文件：日志、Mod、资源包、光影包、世界、截图、服务器列表。
void seedInstanceFiles(const Base &base, InstanceFiles &files, const GameInstance &a)
{
    putFile(a.directory + "/logs/latest.log", QByteArrayLiteral("line one\nAlpha error line\nthird line\n"));
    putFile(a.directory + "/logs/debug.log", QByteArrayLiteral("debug line\n"));
    putFile(a.directory + "/logs/launcher-20260101-000000.log", QByteArrayLiteral("launcher output\n"));
    putFile(a.directory + "/logs/2025-12-31-1.log.gz", gzipBytes(QByteArrayLiteral("old archived log\n")));
    putFile(a.directory + "/logs/ignored.bin", QByteArrayLiteral("binary"));
    putFile(a.directory + "/crash-reports/crash-2026-01-01.txt", QByteArrayLiteral("crash report body\n"));
    putFile(a.directory + "/mods/demo.jar", QByteArrayLiteral("sample mod"));
    putFile(a.directory + "/mods/off.jar.disabled", QByteArrayLiteral("disabled mod"));
    putFile(a.directory + "/resourcepacks/pack.zip", QByteArrayLiteral("zip"));
    putFile(a.directory + "/resourcepacks/CoolPack/pack.mcmeta", QByteArrayLiteral("{\"pack\":{}}"));
    putFile(a.directory + "/shaderpacks/shine.zip", QByteArrayLiteral("zip"));
    putFile(a.directory + "/saves/World A/level.dat", QByteArrayLiteral("level"));
    putFile(a.directory + "/saves/World A/icon.png", pngBytes(4, 4));
    putFile(a.directory + "/saves/World B/level.dat", QByteArrayLiteral("level"));
    putFile(a.directory + "/screenshots/shot1.png", pngBytes(2, 3));
    putFile(a.directory + "/screenshots/not-image.txt", QByteArrayLiteral("text"));
    const QString shotIcon = QString::fromLatin1(pngBytes(8, 8).toBase64());
    QVERIFY(files.saveServers(a.id, QVariantList{
        QVariantMap{{QStringLiteral("name"), QStringLiteral("示例服")},
                    {QStringLiteral("ip"), QStringLiteral("play.example.com:25565")},
                    {QStringLiteral("icon"), shotIcon},
                    {QStringLiteral("acceptTextures"), true}},
        QVariantMap{{QStringLiteral("name"), QStringLiteral("二号")},
                    {QStringLiteral("ip"), QStringLiteral("127.0.0.1:25565")}}}));
    Q_UNUSED(base);
}

} // namespace

class InstanceFilesTests : public QObject {
    Q_OBJECT

private slots:
    // ---- 文件管理：实例隔离、启停、添加、导入、删除 ----
    void instanceScopedFilesAndToggles()
    {
        Base base;
        auto a = base.makeInstance(QStringLiteral("Alpha"));
        auto b = base.makeInstance(QStringLiteral("Beta"));
        InstanceFiles files(base.instancesFile, base.instancesRoot);
        putFile(a.directory + "/mods/demo.jar", "sample");
        putFile(a.directory + "/mods/off.jar.disabled", "disabled");
        putFile(b.directory + "/mods/only-b.jar", "b");

        // 实例隔离：a 的清单里看不到 b 的 Mod，反之亦然。
        QVariantList entries = files.entries(a.id, QStringLiteral("mods"));
        QVERIFY2(files.lastError().isEmpty(), qPrintable(files.lastError()));
        QCOMPARE(entries.size(), 2);
        QVERIFY(hasEntry(entries, QStringLiteral("demo.jar")));
        QVERIFY(hasEntry(entries, QStringLiteral("off.jar.disabled")));
        QVERIFY(!hasEntry(entries, QStringLiteral("only-b.jar")));
        const auto demo = entryNamed(entries, QStringLiteral("demo.jar"));
        QCOMPARE(demo.value("displayName").toString(), QStringLiteral("demo.jar"));
        QCOMPARE(demo.value("path").toString(), QStringLiteral("mods/demo.jar"));
        QVERIFY(demo.value("enabled").toBool());
        QVERIFY(!demo.value("isDir").toBool());
        const auto off = entryNamed(entries, QStringLiteral("off.jar.disabled"));
        QCOMPARE(off.value("displayName").toString(), QStringLiteral("off.jar"));
        QVERIFY(!off.value("enabled").toBool());
        QVERIFY(hasEntry(files.entries(b.id, QStringLiteral("mods")), QStringLiteral("only-b.jar")));
        QVERIFY(!hasEntry(files.entries(b.id, QStringLiteral("mods")), QStringLiteral("demo.jar")));

        // 启用/禁用只改名，不改内容；重复设置同一状态是无操作。
        QVERIFY(files.setEnabled(a.id, QStringLiteral("mods"), QStringLiteral("mods/demo.jar"), false));
        QVERIFY(QFileInfo::exists(a.directory + "/mods/demo.jar.disabled"));
        QVERIFY(!QFileInfo::exists(a.directory + "/mods/demo.jar"));
        QCOMPARE(readFile(a.directory + "/mods/demo.jar.disabled"), QByteArray("sample"));
        QVERIFY(files.setEnabled(a.id, QStringLiteral("mods"), QStringLiteral("mods/demo.jar.disabled"), false));
        QVERIFY(files.setEnabled(a.id, QStringLiteral("mods"), QStringLiteral("mods/off.jar.disabled"), true));
        QVERIFY(QFileInfo::exists(a.directory + "/mods/off.jar"));
        QVERIFY(!hasEntry(files.entries(a.id, QStringLiteral("mods")), QStringLiteral("off.jar.disabled")));
        QVERIFY(hasEntry(files.entries(a.id, QStringLiteral("mods")), QStringLiteral("off.jar")));
        // 启用时目标名已存在：拒绝并保留原文件。
        putFile(a.directory + "/mods/clash.jar.disabled", "old");
        putFile(a.directory + "/mods/clash.jar", "new");
        QVERIFY(!files.setEnabled(a.id, QStringLiteral("mods"), QStringLiteral("mods/clash.jar.disabled"), true));
        QVERIFY(!files.lastError().isEmpty());
        QVERIFY(QFileInfo::exists(a.directory + "/mods/clash.jar.disabled"));
        QCOMPARE(readFile(a.directory + "/mods/clash.jar"), QByteArray("new"));

        // 添加本地文件：同名原子替换；源文件在实例目录内时拒绝。
        const QString sourceDir = base.temp.filePath(QStringLiteral("downloads"));
        putFile(sourceDir + "/extra.jar", "extra");
        QVERIFY(files.addFiles(a.id, QStringLiteral("mods"), QVariantList{QUrl::fromLocalFile(sourceDir + "/extra.jar")}));
        QCOMPARE(readFile(a.directory + "/mods/extra.jar"), QByteArray("extra"));
        putFile(sourceDir + "/extra.jar", "extra-v2");
        QVERIFY(files.addFiles(a.id, QStringLiteral("mods"), QVariantList{QUrl::fromLocalFile(sourceDir + "/extra.jar")}));
        QCOMPARE(readFile(a.directory + "/mods/extra.jar"), QByteArray("extra-v2"));
        QVERIFY(!files.addFiles(a.id, QStringLiteral("mods"), QVariantList{QUrl::fromLocalFile(a.directory + "/mods/extra.jar")}));
        QVERIFY(!files.lastError().isEmpty());
        QVERIFY(!files.addFiles(a.id, QStringLiteral("mods"), QVariantList{QUrl::fromLocalFile(sourceDir + "/missing.jar")}));
        QVERIFY(!files.addFiles(a.id, QStringLiteral("mods"), QVariantList{}));

        // 导入文件夹：资源包要求 pack.mcmeta；世界要求 level.dat；同名拒绝；不覆盖。
        const QString packDir = base.temp.filePath(QStringLiteral("MyPack"));
        putFile(packDir + "/pack.mcmeta", "{}");
        putFile(packDir + "/assets/readme.txt", "resource");
        QVERIFY2(files.importFolder(a.id, QStringLiteral("resourcepacks"), packDir), qPrintable(files.lastError()));
        QVERIFY(QFileInfo::exists(a.directory + "/resourcepacks/MyPack/pack.mcmeta"));
        QCOMPARE(readFile(a.directory + "/resourcepacks/MyPack/assets/readme.txt"), QByteArray("resource"));
        QVERIFY(!files.importFolder(a.id, QStringLiteral("resourcepacks"), packDir));
        QVERIFY(files.lastError().contains(QStringLiteral("已存在")));
        const QString badWorld = base.temp.filePath(QStringLiteral("NotAWorld"));
        putFile(badWorld + "/readme.txt", "x");
        QVERIFY(!files.importFolder(a.id, QStringLiteral("saves"), badWorld));
        QVERIFY(files.lastError().contains(QStringLiteral("level.dat")));
        const QString worldDir = base.temp.filePath(QStringLiteral("ImportedWorld"));
        putFile(worldDir + "/level.dat", "level");
        putFile(worldDir + "/region/r.0.0.mca", "region");
        QVERIFY2(files.importFolder(a.id, QStringLiteral("saves"), worldDir), qPrintable(files.lastError()));
        QVERIFY(QFileInfo::exists(a.directory + "/saves/ImportedWorld/region/r.0.0.mca"));
        // 光影包文件夹必须含 shaders/ 目录。
        const QString badShader = base.temp.filePath(QStringLiteral("NotShader"));
        putFile(badShader + "/readme.txt", "x");
        QVERIFY(!files.importFolder(a.id, QStringLiteral("shaderpacks"), badShader));
        QVERIFY(files.lastError().contains(QStringLiteral("shaders")));
        const QString shaderDir = base.temp.filePath(QStringLiteral("MyShader"));
        putFile(shaderDir + "/shaders/basic.fsh", "shader");
        QVERIFY2(files.importFolder(a.id, QStringLiteral("shaderpacks"), shaderDir), qPrintable(files.lastError()));
        QVERIFY(QFileInfo::exists(a.directory + "/shaderpacks/MyShader/shaders/basic.fsh"));

        // 删除：只接受允许目录的直接子项；目录递归删除；不影响其他实例和共享目录。
        QVERIFY(files.removeEntry(a.id, QStringLiteral("mods/extra.jar")));
        QVERIFY(!QFileInfo::exists(a.directory + "/mods/extra.jar"));
        QVERIFY(files.removeEntry(a.id, QStringLiteral("saves/ImportedWorld")));
        QVERIFY(!QFileInfo::exists(a.directory + "/saves/ImportedWorld"));
        QVERIFY(!files.removeEntry(a.id, QStringLiteral("saves")));
        QVERIFY(!files.removeEntry(a.id, QStringLiteral("mods/../saves/ImportedWorld")));
        QVERIFY(!files.removeEntry(a.id, QStringLiteral("../instances.json")));
        QVERIFY(!files.removeEntry(a.id, QStringLiteral("logs/latest.log")));
        QVERIFY(QFileInfo(a.directory + "/saves").isDir());
        QVERIFY(QFileInfo::exists(b.directory + "/mods/only-b.jar"));
        QVERIFY(QFileInfo::exists(base.version));
        QVERIFY(!files.removeEntry(QStringLiteral("no-such-id"), QStringLiteral("mods/demo.jar")));
        QVERIFY(!files.lastError().isEmpty());
    }

    // ---- 目录穿越、符号链接与错误实例 id 全部拒绝 ----
    void traversalAndSymlinkProtection()
    {
        Base base;
        auto a = base.makeInstance(QStringLiteral("Alpha"));
        auto b = base.makeInstance(QStringLiteral("Beta"));
        InstanceFiles files(base.instancesFile, base.instancesRoot);
        putFile(a.directory + "/mods/demo.jar", "sample");
        putFile(a.directory + "/logs/latest.log", "safe log\n");
        const QString outsideDir = base.temp.filePath(QStringLiteral("outside"));
        putFile(outsideDir + "/secret.log", "outside secret\n");
        putFile(outsideDir + "/secret.jar", "evil");

        // 符号链接：列表里不出现，启停/删除/读取/导出全部拒绝，链接目标不受影响。
        QVERIFY(QDir().mkpath(a.directory + "/resourcepacks"));
        QVERIFY(QFile::link(outsideDir + "/secret.jar", a.directory + "/mods/evil.jar"));
        QVERIFY(QFile::link(outsideDir + "/secret.log", a.directory + "/logs/evil.log"));
        QVERIFY(QFile::link(outsideDir, a.directory + "/resourcepacks/linked"));
        QVERIFY(!hasEntry(files.entries(a.id, QStringLiteral("mods")), QStringLiteral("evil.jar")));
        QVERIFY(QFileInfo(a.directory + "/mods/evil.jar").isSymLink());
        QVERIFY(!files.setEnabled(a.id, QStringLiteral("mods"), QStringLiteral("mods/evil.jar"), false));
        QVERIFY(!files.lastError().isEmpty());
        QVERIFY(!files.removeEntry(a.id, QStringLiteral("mods/evil.jar")));
        QVERIFY(QFileInfo::exists(outsideDir + "/secret.jar"));
        QVERIFY(QFileInfo::exists(a.directory + "/mods/evil.jar"));
        QVERIFY(!hasEntry(files.entries(a.id, QStringLiteral("resourcepacks")), QStringLiteral("linked")));
        // logs 不是文件管理目录：entries 拒绝并说明原因；日志列表里不包含符号链接。
        QVERIFY(files.entries(a.id, QStringLiteral("logs")).isEmpty());
        QVERIFY(!files.lastError().isEmpty());
        for (const QVariant &value : files.logs(a.id, QStringLiteral("game"))) {
            QVERIFY(value.toMap().value("name").toString() != QStringLiteral("evil.log"));
        }
        const QVariantMap evilRead = files.readLog(a.id, QStringLiteral("logs/evil.log"), 0);
        QVERIFY(!evilRead.value("ok").toBool());
        QVERIFY(!evilRead.value("error").toString().isEmpty());
        QVERIFY(!files.exportLog(a.id, QStringLiteral("logs/evil.log"), base.temp.filePath(QStringLiteral("out.log"))));
        QCOMPARE(readFile(outsideDir + "/secret.log"), QByteArray("outside secret\n"));

        // 穿越路径一律拒绝：不存在的目标、相对路径、绝对路径、反斜杠、子目录。
        for (const QString &bad : {QStringLiteral("../outside/secret.log"),
                                   QStringLiteral("logs/../../outside/secret.log"),
                                   QStringLiteral("logs/../mods/demo.jar"),
                                   QStringLiteral("/etc/hostname"),
                                   QStringLiteral("logs/..\\outside\\secret.log"),
                                   QStringLiteral("logs/latest.log/.."),
                                   QStringLiteral("logs"),
                                   QStringLiteral(".")}) {
            const QVariantMap result = files.readLog(a.id, bad, 0);
            QVERIFY2(!result.value("ok").toBool(), qPrintable(bad));
            QVERIFY2(!files.exportLog(a.id, bad, base.temp.filePath(QStringLiteral("bad.log"))), qPrintable(bad));
        }
        for (const QString &bad : {QStringLiteral("mods/../mods/demo.jar"),
                                   QStringLiteral("mods/sub/demo.jar"),
                                   QStringLiteral("/etc/passwd"),
                                   QStringLiteral(".."),
                                   QStringLiteral("saves/World/..")}) {
            QVERIFY2(!files.removeEntry(a.id, bad), qPrintable(bad));
            QVERIFY2(!files.setEnabled(a.id, QStringLiteral("mods"), bad, false), qPrintable(bad));
        }
        QVERIFY(QFileInfo::exists(a.directory + "/mods/demo.jar"));

        // 不支持的目录名与未知实例 id。
        QVERIFY(files.entries(a.id, QStringLiteral("saves")).isEmpty());
        QVERIFY(files.entries(a.id, QStringLiteral("mods/../saves")).isEmpty());
        QVERIFY(!files.lastError().isEmpty());
        QVERIFY(files.entries(QStringLiteral("missing"), QStringLiteral("mods")).isEmpty());
        QVERIFY(files.logs(QStringLiteral("missing"), QStringLiteral("game")).isEmpty());
        QVERIFY(!files.servers(QStringLiteral("missing")).value("ok").toBool());
        QVERIFY(files.worlds(QStringLiteral("missing")).isEmpty());
        QVERIFY(files.screenshots(QStringLiteral("missing")).isEmpty());
        QVERIFY(!files.setEnabled(QStringLiteral("missing"), QStringLiteral("mods"), QStringLiteral("mods/demo.jar"), false));
        QVERIFY(!files.openFolder(a.id, QStringLiteral("../outside")));
        QVERIFY(!files.openPath(a.id, QStringLiteral("logs/../mods/demo.jar")));

        // 目录本身是指向实例外的符号链接：拒绝读写，不跟随。
        QVERIFY(QDir().mkpath(outsideDir + "/fake"));
        QVERIFY(QFile::link(outsideDir, b.directory + "/resourcepacks"));
        QVERIFY(files.entries(b.id, QStringLiteral("resourcepacks")).isEmpty());
        QVERIFY(!files.lastError().isEmpty());
        putFile(outsideDir + "/newpack/pack.mcmeta", "{}");
        QVERIFY(!files.importFolder(b.id, QStringLiteral("resourcepacks"), outsideDir + "/newpack"));
        QVERIFY(!files.addFiles(b.id, QStringLiteral("resourcepacks"), QVariantList{QUrl::fromLocalFile(outsideDir + "/secret.jar")}));
        QVERIFY(!QFileInfo::exists(outsideDir + "/secret.jar.disabled"));
        // logs 目录被替换成符号链接：日志列表拒绝、读取拒绝。
        QDir(a.directory + "/logs").removeRecursively();
        QVERIFY(QFile::link(outsideDir, a.directory + "/logs"));
        QVERIFY(files.logs(a.id, QStringLiteral("game")).isEmpty());
        QVERIFY(!files.lastError().isEmpty());
        QVERIFY(!files.readLog(a.id, QStringLiteral("logs/secret.log"), 0).value("ok").toBool());
    }

    // ---- 日志：分组建模、尾部截断、gzip、导出文本 ----
    void logsListingReadingAndExport()
    {
        Base base;
        auto a = base.makeInstance(QStringLiteral("Alpha"));
        InstanceFiles files(base.instancesFile, base.instancesRoot);
        putFile(a.directory + "/logs/latest.log", QByteArrayLiteral("line one\r\nAlpha error line\nthird line\n"));
        putFile(a.directory + "/logs/debug.log", QByteArrayLiteral("debug line\n"));
        putFile(a.directory + "/logs/launcher-20260101-000000.log", QByteArrayLiteral("launcher output\n"));
        putFile(a.directory + "/logs/2025-12-31-1.log.gz", gzipBytes(QByteArrayLiteral("old archived log\n")));
        putFile(a.directory + "/logs/ignored.bin", QByteArrayLiteral("binary"));
        putFile(a.directory + "/logs/evil.txt.gz", gzipBytes(QByteArrayLiteral("compressed text\n")));
        putFile(a.directory + "/crash-reports/crash-2026-01-01.txt", QByteArrayLiteral("crash report body\n"));
        putFile(a.directory + "/crash-reports/ignored.dat", QByteArrayLiteral("ignored"));
        putFile(a.directory + "/screenshots/x.png", pngBytes());

        const QVariantList game = files.logs(a.id, QStringLiteral("game"));
        QVERIFY2(files.lastError().isEmpty(), qPrintable(files.lastError()));
        QStringList gameNames;
        for (const QVariant &value : game) gameNames << value.toMap().value("name").toString();
        QVERIFY2(gameNames.contains(QStringLiteral("latest.log")), qPrintable(gameNames.join(",")));
        QCOMPARE(gameNames.first(), QStringLiteral("latest.log"));
        QCOMPARE(gameNames.at(1), QStringLiteral("debug.log"));
        QVERIFY(!gameNames.contains(QStringLiteral("launcher-20260101-000000.log")));
        QVERIFY(!gameNames.contains(QStringLiteral("2025-12-31-1.log.gz")));
        QVERIFY(!gameNames.contains(QStringLiteral("ignored.bin")));
        QVERIFY(!gameNames.contains(QStringLiteral("crash-2026-01-01.txt")));
        for (const QVariant &value : game) {
            const QVariantMap item = value.toMap();
            QVERIFY(item.value("path").toString().startsWith(QStringLiteral("logs/")));
            QCOMPARE(item.value("kind").toString(), QStringLiteral("game"));
        }

        const QVariantList other = files.logs(a.id, QStringLiteral("other"));
        QHash<QString, QVariantMap> otherByName;
        for (const QVariant &value : other) {
            const QVariantMap item = value.toMap();
            otherByName.insert(item.value("name").toString(), item);
        }
        QVERIFY(otherByName.contains(QStringLiteral("launcher-20260101-000000.log")));
        QCOMPARE(otherByName.value(QStringLiteral("launcher-20260101-000000.log")).value("kind").toString(), QStringLiteral("launcher"));
        QVERIFY(otherByName.value(QStringLiteral("launcher-20260101-000000.log")).value("label").toString().startsWith(QStringLiteral("启动日志")));
        QVERIFY(otherByName.contains(QStringLiteral("2025-12-31-1.log.gz")));
        QCOMPARE(otherByName.value(QStringLiteral("2025-12-31-1.log.gz")).value("kind").toString(), QStringLiteral("archive"));
        QVERIFY(otherByName.value(QStringLiteral("2025-12-31-1.log.gz")).value("compressed").toBool());
        QVERIFY(otherByName.contains(QStringLiteral("crash-2026-01-01.txt")));
        QCOMPARE(otherByName.value(QStringLiteral("crash-2026-01-01.txt")).value("kind").toString(), QStringLiteral("crash"));
        QVERIFY(otherByName.value(QStringLiteral("crash-2026-01-01.txt")).value("label").toString().startsWith(QStringLiteral("崩溃报告")));
        QVERIFY(!otherByName.contains(QStringLiteral("ignored.dat")));
        QVERIFY(!otherByName.contains(QStringLiteral("latest.log")));
        QVERIFY(files.logs(a.id, QStringLiteral("nope")).isEmpty());
        QVERIFY(!files.lastError().isEmpty());

        // 普通日志：CRLF 归一化为 LF，totalBytes 是磁盘大小。
        QVariantMap read = files.readLog(a.id, QStringLiteral("logs/latest.log"), 0);
        QVERIFY2(read.value("ok").toBool(), qPrintable(read.value("error").toString()));
        QCOMPARE(read.value("text").toString(), QStringLiteral("line one\nAlpha error line\nthird line\n"));
        QVERIFY(!read.value("truncated").toBool());
        QVERIFY(!read.value("compressed").toBool());
        QCOMPARE(read.value("totalBytes").toLongLong(), QFileInfo(a.directory + "/logs/latest.log").size());

        // gzip 归档：解压后按文本返回。
        read = files.readLog(a.id, QStringLiteral("logs/2025-12-31-1.log.gz"), 0);
        QVERIFY2(read.value("ok").toBool(), qPrintable(read.value("error").toString()));
        QCOMPARE(read.value("text").toString(), QStringLiteral("old archived log\n"));
        QVERIFY(read.value("compressed").toBool());
        QCOMPARE(read.value("totalBytes").toLongLong(), qint64(17));

        // 崩溃报告（.txt）同样可读。
        read = files.readLog(a.id, QStringLiteral("crash-reports/crash-2026-01-01.txt"), 0);
        QVERIFY(read.value("ok").toBool());
        QCOMPARE(read.value("text").toString(), QStringLiteral("crash report body\n"));

        // 尾部截断：只保留末尾 maxBytes，并丢掉开头残行；truncated 为真、totalBytes 为全量大小。
        QByteArray big;
        for (int i = 0; i < 600; ++i) big += QByteArray("line-") + QByteArray::number(i).rightJustified(4, '0') + "|abcdefghijklmnopqrstuvwxyz\n";
        putFile(a.directory + "/logs/big.log", big);
        read = files.readLog(a.id, QStringLiteral("logs/big.log"), 4096);
        QVERIFY2(read.value("ok").toBool(), qPrintable(read.value("error").toString()));
        QVERIFY(read.value("truncated").toBool());
        const QString tail = read.value("text").toString();
        QVERIFY(tail.startsWith(QStringLiteral("line-")));
        QVERIFY(tail.endsWith(QStringLiteral("abcdefghijklmnopqrstuvwxyz\n")));
        QVERIFY(tail.contains(QStringLiteral("line-0599|")));
        QVERIFY(!tail.contains(QStringLiteral("line-0000|")));
        QVERIFY(tail.toUtf8().size() <= 4096);
        QCOMPARE(read.value("totalBytes").toLongLong(), big.size());
        QVERIFY(read.value("loadedBytes").toLongLong() > 0 && read.value("loadedBytes").toLongLong() <= 4096);
        // 不截断时不丢内容。
        read = files.readLog(a.id, QStringLiteral("logs/big.log"), 0);
        QVERIFY(!read.value("truncated").toBool());
        QCOMPARE(read.value("text").toString().toUtf8(), big);

        // 导出：普通日志按原字节，gz 解压为文本；目标目录不存在时失败且不留文件。
        const QString outDir = base.temp.filePath(QStringLiteral("exports"));
        QDir().mkpath(outDir);
        QVERIFY2(files.exportLog(a.id, QStringLiteral("logs/latest.log"), outDir + "/latest.log"), qPrintable(files.lastError()));
        QCOMPARE(readFile(outDir + "/latest.log"), readFile(a.directory + "/logs/latest.log"));
        QVERIFY2(files.exportLog(a.id, QStringLiteral("logs/2025-12-31-1.log.gz"), outDir + "/old.log"), qPrintable(files.lastError()));
        QCOMPARE(readFile(outDir + "/old.log"), QByteArray("old archived log\n"));
        // 已有文件会被替换（覆盖前由文件对话框确认）。
        putFile(outDir + "/latest.log", "previous");
        QVERIFY(files.exportLog(a.id, QStringLiteral("logs/latest.log"), outDir + "/latest.log"));
        QCOMPARE(readFile(outDir + "/latest.log"), readFile(a.directory + "/logs/latest.log"));
        QVERIFY(!files.exportLog(a.id, QStringLiteral("logs/latest.log"), base.temp.filePath(QStringLiteral("missing-dir/out.log"))));
        QVERIFY(!files.lastError().isEmpty());
        QVERIFY(!files.exportLog(a.id, QStringLiteral("mods/demo.jar"), outDir + "/bad.log"));
        QVERIFY(!QFileInfo::exists(outDir + "/bad.log"));
        // 目标是已存在目录：拒绝且不覆盖目录。
        QVERIFY(!files.exportLog(a.id, QStringLiteral("logs/latest.log"), outDir));
        QVERIFY(!files.lastError().isEmpty());
        QVERIFY(QFileInfo(outDir).isDir());
    }

    // ---- 真实 servers.dat：未压缩 raw NBT 读写、旧 gzip 兼容、三态 acceptTextures、图标保留、容量/路径限制、损坏保护 ----
    void serversDatRoundTripAndCorruption()
    {
        Base base;
        auto a = base.makeInstance(QStringLiteral("Alpha"));
        InstanceFiles files(base.instancesFile, base.instancesRoot);
        const QString dat = a.directory + "/servers.dat";

        // 初始没有 servers.dat：ok 且 exists=false、空列表。
        QVariantMap result = files.servers(a.id);
        QVERIFY(result.value("ok").toBool());
        QVERIFY(!result.value("exists").toBool());
        QVERIFY(result.value("servers").toList().isEmpty());
        QVERIFY(!QFileInfo::exists(dat));

        // 写入三条：MUTF-8 中文名、带图标、空名称用地址代替、三态 acceptTextures（允许/拒绝/缺失）。
        const QString icon = QString::fromLatin1(pngBytes(8, 8).toBase64());
        const QVariantList input{
            QVariantMap{{QStringLiteral("name"), QStringLiteral("示例服务器")},
                        {QStringLiteral("ip"), QStringLiteral("play.example.com:25565")},
                        {QStringLiteral("icon"), icon},
                        {QStringLiteral("acceptTextures"), true}},
            QVariantMap{{QStringLiteral("name"), QString()},
                        {QStringLiteral("ip"), QStringLiteral("127.0.0.1:25565")},
                        {QStringLiteral("acceptTextures"), false}},
            QVariantMap{{QStringLiteral("name"), QStringLiteral("默认询问")},
                        {QStringLiteral("ip"), QStringLiteral("ask.example.com")}}
        };
        QVERIFY2(files.saveServers(a.id, input), qPrintable(files.lastError()));
        QVERIFY(QFileInfo::exists(dat));
        QByteArray raw = readFile(dat);
        // Java 版客户端的 servers.dat 是未压缩 raw NBT，通常以根 compound 0A 00 00 开头，绝不是 gzip。
        QVERIFY(raw.size() > 10);
        QVERIFY2(raw.startsWith(QByteArray::fromHex("0a0000")), raw.left(16).toHex().constData());
        QVERIFY(!(static_cast<uchar>(raw.at(0)) == 0x1f && static_cast<uchar>(raw.at(1)) == 0x8b));
        QVERIFY(raw.startsWith(QByteArray::fromHex("0a0000090007736572766572730a00000003")));
        QVERIFY(raw.contains(QByteArray("play.example.com:25565")));
        QVERIFY(raw.contains(QStringLiteral("示例服务器").toUtf8()));
        QVERIFY(raw.contains(QStringLiteral("默认询问").toUtf8()));
        QVERIFY(raw.contains(icon.toLatin1()));
        // 只给前两条写 acceptTextures（1 与 0），第三条缺失（游戏会询问）。
        QCOMPARE(raw.count("acceptTextures"), 2);
        QVERIFY(raw.contains(QByteArray::fromHex("01000e616363657074546578747572657301")));
        QVERIFY(raw.contains(QByteArray::fromHex("01000e616363657074546578747572657300")));

        result = files.servers(a.id);
        QVERIFY2(result.value("ok").toBool(), qPrintable(result.value("error").toString()));
        QVERIFY(result.value("exists").toBool());
        QVariantList list = result.value("servers").toList();
        QCOMPARE(list.size(), 3);
        QVariantMap first = list.at(0).toMap();
        QCOMPARE(first.value("name").toString(), QStringLiteral("示例服务器"));
        QCOMPARE(first.value("ip").toString(), QStringLiteral("play.example.com:25565"));
        QCOMPARE(first.value("icon").toString(), icon);
        QCOMPARE(first.value("iconUrl").toString(), QStringLiteral("data:image/png;base64,") + icon);
        QVERIFY(first.value("iconUrl").toString().size() > 30);
        QCOMPARE(first.value("acceptTextures").toInt(), 1);
        QVariantMap second = list.at(1).toMap();
        QCOMPARE(second.value("name").toString(), QStringLiteral("127.0.0.1:25565"));
        QCOMPARE(second.value("ip").toString(), QStringLiteral("127.0.0.1:25565"));
        QVERIFY(second.value("iconUrl").toString().isEmpty());
        QCOMPARE(second.value("acceptTextures").toInt(), 0);
        QVariantMap third = list.at(2).toMap();
        QCOMPARE(third.value("name").toString(), QStringLiteral("默认询问"));
        QCOMPARE(third.value("ip").toString(), QStringLiteral("ask.example.com"));
        QCOMPARE(third.value("acceptTextures").toInt(), -1);

        // 损坏的图标仍保留原始字符串，但不生成 data URL（界面按无图标显示，不报图片解码错误）。
        QVERIFY(files.saveServers(a.id, QVariantList{QVariantMap{{QStringLiteral("name"), QStringLiteral("坏图标")},
                                                                      {QStringLiteral("ip"), QStringLiteral("bad-icon.example.com")},
                                                                      {QStringLiteral("icon"), QStringLiteral("iVBORw0KGgo=")}}}));
        const QVariantMap badIcon = files.servers(a.id).value("servers").toList().first().toMap();
        QCOMPARE(badIcon.value("icon").toString(), QStringLiteral("iVBORw0KGgo="));
        QVERIFY(badIcon.value("iconUrl").toString().isEmpty());
        QCOMPARE(badIcon.value("acceptTextures").toInt(), -1);
        // 重复写入原来的三条，继续后续断言。
        QVERIFY(files.saveServers(a.id, input));
        QCOMPARE(files.servers(a.id).value("servers").toList().size(), 3);

        // 删除可见条目再保存：列表与文件同步；空地址/控制字符/超长/超大图标均拒绝且不改文件。
        QVERIFY(files.saveServers(a.id, QVariantList{second}));
        QCOMPARE(files.servers(a.id).value("servers").toList().size(), 1);
        QCOMPARE(files.servers(a.id).value("servers").toList().first().toMap().value("acceptTextures").toInt(), 0);
        const QByteArray beforeRejected = readFile(dat);
        QVERIFY(!files.saveServers(a.id, QVariantList{QVariantMap{{QStringLiteral("name"), QStringLiteral("x")}, {QStringLiteral("ip"), QString()}}}));
        QVERIFY(!files.lastError().isEmpty());
        QVERIFY(!files.saveServers(a.id, QVariantList{QVariantMap{{QStringLiteral("ip"), QStringLiteral("bad\naddr")}}}));
        QVERIFY(!files.saveServers(a.id, QVariantList{QVariantMap{{QStringLiteral("name"), QString(600, 'x')}, {QStringLiteral("ip"), QStringLiteral("a:1")}}}));
        QVERIFY(!files.saveServers(a.id, QVariantList{QVariantMap{{QStringLiteral("name"), QStringLiteral("大图标")}, {QStringLiteral("ip"), QStringLiteral("a:2")}, {QStringLiteral("icon"), QStringLiteral("A").repeated(60001)}}}));
        QVERIFY(files.lastError().contains(QStringLiteral("图标")));
        QCOMPARE(readFile(dat), beforeRejected);
        QCOMPARE(files.servers(a.id).value("servers").toList().size(), 1);

        // 新增服务器缺省不带 acceptTextures：读回为 -1（询问），文件里不伪造 0/1。
        QVERIFY(files.saveServers(a.id, QVariantList{QVariantMap{{QStringLiteral("name"), QStringLiteral("新默认")}, {QStringLiteral("ip"), QStringLiteral("ask2.example.com")}}}));
        const QVariantMap askRow = files.servers(a.id).value("servers").toList().first().toMap();
        QCOMPARE(askRow.value("acceptTextures").toInt(), -1);
        QVERIFY(!readFile(dat).contains(QByteArray("acceptTextures")));
        QVERIFY(readFile(dat).startsWith(QByteArray::fromHex("0a0000")));

        // 旧版 gzip servers.dat 仍可读；再次保存时一律改写为 raw NBT。
        const QByteArray rawNbt = readFile(dat);
        const QByteArray legacyGzip = gzipBytes(rawNbt);
        QVERIFY(legacyGzip.startsWith(QByteArray::fromHex("1f8b")));
        putFile(dat, legacyGzip);
        result = files.servers(a.id);
        QVERIFY2(result.value("ok").toBool(), qPrintable(result.value("error").toString()));
        QVariantList legacyList = result.value("servers").toList();
        QCOMPARE(legacyList.size(), 1);
        QCOMPARE(legacyList.first().toMap().value("name").toString(), QStringLiteral("新默认"));
        QCOMPARE(legacyList.first().toMap().value("acceptTextures").toInt(), -1);
        QVERIFY(files.saveServers(a.id, legacyList));
        raw = readFile(dat);
        QVERIFY(raw.startsWith(QByteArray::fromHex("0a0000")));
        QVERIFY(!(static_cast<uchar>(raw.at(0)) == 0x1f && static_cast<uchar>(raw.at(1)) == 0x8b));
        QCOMPARE(files.servers(a.id).value("servers").toList().size(), 1);

        // 损坏的 raw NBT：只读失败并说明原因；保存拒绝覆盖，原文件保持原样。
        const QByteArray junk = QByteArrayLiteral("not a gzip nbt file");
        putFile(dat, junk);
        result = files.servers(a.id);
        QVERIFY(!result.value("ok").toBool());
        QVERIFY(!result.value("error").toString().isEmpty());
        QVERIFY(!files.lastError().isEmpty());
        QVERIFY(!files.saveServers(a.id, QVariantList{QVariantMap{{QStringLiteral("name"), QStringLiteral("新服")}, {QStringLiteral("ip"), QStringLiteral("new.example.com")}}}));
        QVERIFY(files.lastError().contains(QStringLiteral("无法解析")));
        QCOMPARE(readFile(dat), junk);

        // 截断的 raw NBT 同样受保护。
        const QByteArray truncated = rawNbt.left(rawNbt.size() / 2);
        putFile(dat, truncated);
        result = files.servers(a.id);
        QVERIFY(!result.value("ok").toBool());
        QVERIFY(!files.saveServers(a.id, QVariantList{QVariantMap{{QStringLiteral("ip"), QStringLiteral("new.example.com")}}}));
        QVERIFY(files.lastError().contains(QStringLiteral("无法解析")));
        QCOMPARE(readFile(dat), truncated);

        // 损坏的 gzip（旧格式）也不得被覆盖。
        const QByteArray badGzip = QByteArray::fromHex("1f8b080000000000") + QByteArrayLiteral("broken");
        putFile(dat, badGzip);
        result = files.servers(a.id);
        QVERIFY(!result.value("ok").toBool());
        QVERIFY(!result.value("error").toString().isEmpty());
        QVERIFY(!files.saveServers(a.id, QVariantList{QVariantMap{{QStringLiteral("ip"), QStringLiteral("new.example.com")}}}));
        QVERIFY(files.lastError().contains(QStringLiteral("无法解析")));
        QCOMPARE(readFile(dat), badGzip);

        // 超过 8 MiB 的 servers.dat 不读取、不覆盖（保留容量限制）。
        const QByteArray oversized(8 * 1024 * 1024 + 1, 'x');
        putFile(dat, oversized);
        result = files.servers(a.id);
        QVERIFY(!result.value("ok").toBool());
        QVERIFY(result.value("error").toString().contains(QStringLiteral("过大")));
        QVERIFY(!files.saveServers(a.id, QVariantList{QVariantMap{{QStringLiteral("name"), QStringLiteral("新服")}, {QStringLiteral("ip"), QStringLiteral("new.example.com")}}}));
        QVERIFY(files.lastError().contains(QStringLiteral("无法解析")));
        QCOMPARE(readFile(dat).size(), oversized.size());
        QCOMPARE(readFile(dat).left(32), oversized.left(32));
        QCOMPARE(readFile(dat).right(32), oversized.right(32));

        // 符号链接的 servers.dat 不读不写，链接目标保持原样。
        const QString outside = base.temp.filePath(QStringLiteral("outside-servers.dat"));
        putFile(outside, rawNbt);
        QFile::remove(dat);
        QVERIFY(QFile::link(outside, dat));
        QVERIFY(QFileInfo(dat).isSymLink());
        result = files.servers(a.id);
        QVERIFY(!result.value("ok").toBool());
        QVERIFY(result.value("error").toString().contains(QStringLiteral("不是普通文件")));
        QVERIFY(!files.saveServers(a.id, QVariantList{QVariantMap{{QStringLiteral("ip"), QStringLiteral("new.example.com")}}}));
        QVERIFY(!files.lastError().isEmpty());
        QCOMPARE(readFile(outside), rawNbt);
        QVERIFY(QFileInfo(dat).isSymLink());

        // 链接形式的 servers.dat 无法经文件服务删除（拒绝链接），手动移除后可以重新创建 raw servers.dat。
        QVERIFY(!files.removeEntry(a.id, QStringLiteral("servers.dat")));
        QFile::remove(dat);
        QVERIFY2(files.saveServers(a.id, QVariantList{QVariantMap{{QStringLiteral("name"), QStringLiteral("新服")}, {QStringLiteral("ip"), QStringLiteral("new.example.com")}}}), qPrintable(files.lastError()));
        QCOMPARE(files.servers(a.id).value("servers").toList().size(), 1);
        QVERIFY(readFile(dat).startsWith(QByteArray::fromHex("0a0000")));
    }

    // ---- raw NBT 保真：独立手造 raw 字节与旧 gzip；隐藏项不暴露不丢失，未知字段/额外根字段/acceptedCodeOfConduct 原样保留 ----
    void serversDatPreservesRawEntriesAndRootFields()
    {
        Base base;
        auto a = base.makeInstance(QStringLiteral("Alpha"));
        InstanceFiles files(base.instancesFile, base.instancesRoot);
        const QString dat = a.directory + "/servers.dat";

        // 独立手造的 raw NBT（不经过被测代码）：
        // 根 compound 含额外根字段 extraRoot(int 0x11223344)；
        // servers 列表 3 条：
        //   0 可见「手造服」：icon、acceptTextures=1、hidden=0、acceptedCodeOfConduct(int 0x0BADF00D)、customTag、blob(byte[3])；
        //   1 隐藏「隐藏服」：acceptTextures=0、hidden=1、secret；
        //   2 可见「中文二号」：acceptTextures 字段缺失、rank(int 7)。
        const QByteArray rawNbt = QByteArray::fromHex(
            "0a00000300096578747261526f6f7411223344090007736572766572730a000000030800046e616d650009e6898be980"
            "a0e69c8d080002697000157261772e6578616d706c652e636f6d3a323535363508000469636f6e000c6956424f527730"
            "4b47676f3d01000e61636365707454657874757265730101000668696464656e000300156163636570746564436f6465"
            "4f66436f6e647563740badf00d080009637573746f6d54616700076b6565702d6d65070004626c6f6200000003deadbe"
            "000800046e616d650009e99a90e8978fe69c8d0800026970001868696464656e2e6578616d706c652e636f6d3a323535"
            "363501000e61636365707454657874757265730001000668696464656e01080006736563726574000b646f2d6e6f742d"
            "73686f77000800046e616d65000ce4b8ade69687e4ba8ce58fb70800026970000f3132372e302e302e313a3235353635"
            "03000472616e6b000000070000");
        QCOMPARE(rawNbt.size(), 349);
        const QByteArray extraRootRaw = QByteArray::fromHex("0300096578747261526f6f7411223344");
        const QByteArray acceptedRaw = QByteArray::fromHex("0300156163636570746564436f64654f66436f6e647563740badf00d");
        const QByteArray customTagRaw = QByteArray::fromHex("080009637573746f6d54616700076b6565702d6d65");
        const QByteArray blobRaw = QByteArray::fromHex("070004626c6f6200000003deadbe");
        const QByteArray rankRaw = QByteArray::fromHex("03000472616e6b00000007");
        const QByteArray secretRaw = QByteArray::fromHex("080006736563726574000b646f2d6e6f742d73686f77");
        const QByteArray hiddenEntryRaw = QByteArray::fromHex(
            "0800046e616d650009e99a90e8978fe69c8d0800026970001868696464656e2e6578616d706c652e636f6d3a323535"
            "363501000e61636365707454657874757265730001000668696464656e01080006736563726574000b646f2d6e6f742d"
            "73686f7700");
        QVERIFY(rawNbt.contains(hiddenEntryRaw));
        QVERIFY(rawNbt.contains(extraRootRaw));

        putFile(dat, rawNbt);
        QVariantMap result = files.servers(a.id);
        QVERIFY2(result.value("ok").toBool(), qPrintable(result.value("error").toString()));
        QVERIFY(result.value("exists").toBool());
        QVariantList visible = result.value("servers").toList();
        QCOMPARE(visible.size(), 2); // 隐藏条目不在界面暴露
        const QVariantMap rowA = visible.at(0).toMap();
        QCOMPARE(rowA.value("name").toString(), QStringLiteral("手造服"));
        QCOMPARE(rowA.value("ip").toString(), QStringLiteral("raw.example.com:25565"));
        QCOMPARE(rowA.value("icon").toString(), QStringLiteral("iVBORw0KGgo="));
        QVERIFY(rowA.value("iconUrl").toString().isEmpty()); // 过短图标不生成 data URL
        QCOMPARE(rowA.value("acceptTextures").toInt(), 1);
        const QVariantMap rowC = visible.at(1).toMap();
        QCOMPARE(rowC.value("name").toString(), QStringLiteral("中文二号"));
        QCOMPARE(rowC.value("ip").toString(), QStringLiteral("127.0.0.1:25565"));
        QCOMPARE(rowC.value("acceptTextures").toInt(), -1); // 缺失=询问
        for (const QVariant &value : visible) {
            QVERIFY(!value.toMap().value("name").toString().contains(QStringLiteral("隐藏")));
            QVERIFY(!value.toMap().value("ip").toString().contains(QStringLiteral("hidden.example.com")));
        }

        // 编辑两条可见服务器：手造服改名并把 acceptTextures 改为 0；中文二号改地址并把 acceptTextures 设为 1。
        // 两者仍按原地址/名称对应旧条目，未知字段与 acceptedCodeOfConduct 不应丢失；隐藏条目不参与编辑。
        QVERIFY2(files.saveServers(a.id, QVariantList{
            QVariantMap{{QStringLiteral("name"), QStringLiteral("手造服改")},
                        {QStringLiteral("ip"), QStringLiteral("raw.example.com:25565")},
                        {QStringLiteral("icon"), QStringLiteral("iVBORw0KGgo=")},
                        {QStringLiteral("acceptTextures"), 0}},
            QVariantMap{{QStringLiteral("name"), QStringLiteral("中文二号")},
                        {QStringLiteral("ip"), QStringLiteral("127.0.0.2:25565")},
                        {QStringLiteral("acceptTextures"), 1}}
        }), qPrintable(files.lastError()));
        QByteArray saved = readFile(dat);
        QVERIFY(saved.startsWith(QByteArray::fromHex("0a0000")));
        QVERIFY(!(static_cast<uchar>(saved.at(0)) == 0x1f && static_cast<uchar>(saved.at(1)) == 0x8b));
        QVERIFY(saved.contains(extraRootRaw));
        QVERIFY(saved.contains(hiddenEntryRaw));
        QVERIFY(saved.contains(secretRaw));
        QVERIFY(saved.contains(acceptedRaw));
        QVERIFY(saved.contains(customTagRaw));
        QVERIFY(saved.contains(blobRaw));
        QVERIFY(saved.contains(rankRaw));
        result = files.servers(a.id);
        visible = result.value("servers").toList();
        QCOMPARE(visible.size(), 2);
        QCOMPARE(visible.at(0).toMap().value("name").toString(), QStringLiteral("手造服改"));
        QCOMPARE(visible.at(0).toMap().value("ip").toString(), QStringLiteral("raw.example.com:25565"));
        QCOMPARE(visible.at(0).toMap().value("acceptTextures").toInt(), 0);
        QCOMPARE(visible.at(0).toMap().value("icon").toString(), QStringLiteral("iVBORw0KGgo="));
        QCOMPARE(visible.at(1).toMap().value("name").toString(), QStringLiteral("中文二号"));
        QCOMPARE(visible.at(1).toMap().value("ip").toString(), QStringLiteral("127.0.0.2:25565"));
        QCOMPARE(visible.at(1).toMap().value("acceptTextures").toInt(), 1);

        // 通过界面数据新增一条（acceptTextures 省略）：默认缺失；原有未知字段与隐藏条目继续保留。
        QVariantList next = visible;
        next.append(QVariantMap{{QStringLiteral("name"), QStringLiteral("新增服")}, {QStringLiteral("ip"), QStringLiteral("new.example.com")}});
        QVERIFY2(files.saveServers(a.id, next), qPrintable(files.lastError()));
        saved = readFile(dat);
        QVERIFY(saved.startsWith(QByteArray::fromHex("0a0000")));
        QVERIFY(saved.contains(extraRootRaw));
        QVERIFY(saved.contains(hiddenEntryRaw));
        QVERIFY(saved.contains(acceptedRaw));
        QVERIFY(saved.contains(customTagRaw));
        QVERIFY(saved.contains(blobRaw));
        QVERIFY(saved.contains(rankRaw));
        // 手造服改=0、隐藏服=0、中文二号=1、新增服缺失。
        QCOMPARE(saved.count(QByteArrayLiteral("acceptTextures")), 3);
        QCOMPARE(saved.count(QByteArray::fromHex("01000e616363657074546578747572657300")), 2);
        QCOMPARE(saved.count(QByteArray::fromHex("01000e616363657074546578747572657301")), 1);
        result = files.servers(a.id);
        visible = result.value("servers").toList();
        QCOMPARE(visible.size(), 3);
        QCOMPARE(visible.at(2).toMap().value("name").toString(), QStringLiteral("新增服"));
        QCOMPARE(visible.at(2).toMap().value("acceptTextures").toInt(), -1);

        // 删除一条可见服务器（中文二号）：只移除该条与其未知字段；隐藏条目、额外根字段和其他条目的附加数据仍在。
        QVERIFY2(files.saveServers(a.id, QVariantList{visible.at(0), visible.at(2)}), qPrintable(files.lastError()));
        saved = readFile(dat);
        QVERIFY(saved.startsWith(QByteArray::fromHex("0a0000")));
        QVERIFY(saved.contains(extraRootRaw));
        QVERIFY(saved.contains(hiddenEntryRaw));
        QVERIFY(saved.contains(acceptedRaw));
        QVERIFY(saved.contains(customTagRaw));
        QVERIFY(saved.contains(blobRaw));
        QVERIFY(!saved.contains(rankRaw)); // 中文二号被删除，其未知字段随之移除
        visible = files.servers(a.id).value("servers").toList();
        QCOMPARE(visible.size(), 2);
        QCOMPARE(visible.at(0).toMap().value("name").toString(), QStringLiteral("手造服改"));
        QCOMPARE(visible.at(1).toMap().value("name").toString(), QStringLiteral("新增服"));
        for (const QVariant &value : visible) {
            QVERIFY(!value.toMap().value("name").toString().contains(QStringLiteral("隐藏")));
        }

        // 清空可见列表：隐藏条目与额外根字段仍原样保留，文件仍是 raw NBT。
        QVERIFY2(files.saveServers(a.id, QVariantList{}), qPrintable(files.lastError()));
        saved = readFile(dat);
        QVERIFY(saved.startsWith(QByteArray::fromHex("0a0000")));
        QVERIFY(saved.contains(extraRootRaw));
        QVERIFY(saved.contains(hiddenEntryRaw));
        QVERIFY(!saved.contains(acceptedRaw));
        QVERIFY(!saved.contains(customTagRaw));
        result = files.servers(a.id);
        QVERIFY(result.value("ok").toBool());
        QVERIFY(result.value("exists").toBool());
        QVERIFY(result.value("servers").toList().isEmpty());

        // 旧 gzip 文件：隐藏项/未知字段/额外根字段读入后仍可见（隐藏项不暴露）；保存时改写成 raw NBT 并保留全部附加数据。
        putFile(dat, gzipBytes(rawNbt));
        result = files.servers(a.id);
        QVERIFY2(result.value("ok").toBool(), qPrintable(result.value("error").toString()));
        visible = result.value("servers").toList();
        QCOMPARE(visible.size(), 2);
        QCOMPARE(visible.at(0).toMap().value("acceptTextures").toInt(), 1);
        QCOMPARE(visible.at(1).toMap().value("acceptTextures").toInt(), -1);
        QVERIFY2(files.saveServers(a.id, visible), qPrintable(files.lastError()));
        saved = readFile(dat);
        QVERIFY(saved.startsWith(QByteArray::fromHex("0a0000")));
        QVERIFY(!(static_cast<uchar>(saved.at(0)) == 0x1f && static_cast<uchar>(saved.at(1)) == 0x8b));
        QVERIFY(saved.contains(extraRootRaw));
        QVERIFY(saved.contains(hiddenEntryRaw));
        QVERIFY(saved.contains(acceptedRaw));
        QVERIFY(saved.contains(customTagRaw));
        QVERIFY(saved.contains(blobRaw));
        QVERIFY(saved.contains(rankRaw));
        visible = files.servers(a.id).value("servers").toList();
        QCOMPARE(visible.size(), 2);
        QCOMPARE(visible.at(0).toMap().value("name").toString(), QStringLiteral("手造服"));
        QCOMPARE(visible.at(0).toMap().value("acceptTextures").toInt(), 1);
        QCOMPARE(visible.at(1).toMap().value("name").toString(), QStringLiteral("中文二号"));
        QCOMPARE(visible.at(1).toMap().value("acceptTextures").toInt(), -1);
    }

    // ---- 服务器分区：隐藏项不显示不丢失、三态保留、新增默认缺失、写回 raw NBT ----
    void serversPaneKeepsHiddenEntriesAndTriState()
    {
        QmlFixture fixture;
        auto a = fixture.base.makeInstance(QStringLiteral("Alpha"));
        seedFake(fixture.fake, a);
        const QString dat = a.directory + "/servers.dat";
        // 与 data 用例同源的独立手造 raw NBT：可见「手造服」(acceptTextures=1、未知字段)、隐藏「隐藏服」、可见「中文二号」(acceptTextures 缺失)。
        const QByteArray rawNbt = QByteArray::fromHex(
            "0a00000300096578747261526f6f7411223344090007736572766572730a000000030800046e616d650009e6898be980"
            "a0e69c8d080002697000157261772e6578616d706c652e636f6d3a323535363508000469636f6e000c6956424f527730"
            "4b47676f3d01000e61636365707454657874757265730101000668696464656e000300156163636570746564436f6465"
            "4f66436f6e647563740badf00d080009637573746f6d54616700076b6565702d6d65070004626c6f6200000003deadbe"
            "000800046e616d650009e99a90e8978fe69c8d0800026970001868696464656e2e6578616d706c652e636f6d3a323535"
            "363501000e61636365707454657874757265730001000668696464656e01080006736563726574000b646f2d6e6f742d"
            "73686f77000800046e616d65000ce4b8ade69687e4ba8ce58fb70800026970000f3132372e302e302e313a3235353635"
            "03000472616e6b000000070000");
        const QByteArray extraRootRaw = QByteArray::fromHex("0300096578747261526f6f7411223344");
        const QByteArray acceptedRaw = QByteArray::fromHex("0300156163636570746564436f64654f66436f6e647563740badf00d");
        const QByteArray customTagRaw = QByteArray::fromHex("080009637573746f6d54616700076b6565702d6d65");
        const QByteArray rankRaw = QByteArray::fromHex("03000472616e6b00000007");
        const QByteArray hiddenEntryRaw = QByteArray::fromHex(
            "0800046e616d650009e99a90e8978fe69c8d0800026970001868696464656e2e6578616d706c652e636f6d3a323535"
            "363501000e61636365707454657874757265730001000668696464656e01080006736563726574000b646f2d6e6f742d"
            "73686f7700");
        putFile(dat, rawNbt);
        fixture.load(a.id);
        QVERIFY(fixture.win);
        QQuickWindow *win = fixture.win.data();
        pressItem(findText(win->contentItem(), QStringLiteral("服务器")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-servers")), 5000);
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("手造服")));
        QVERIFY(findText(win->contentItem(), QStringLiteral("中文二号")));
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("共 2 个服务器（位于 servers.dat）")));
        // 隐藏条目不暴露在界面。
        QVERIFY(!findTextContaining(win->contentItem(), QStringLiteral("隐藏服")));
        QVERIFY(!findTextContaining(win->contentItem(), QStringLiteral("hidden.example.com")));
        // 通过界面添加新服务器：默认 acceptTextures 缺失；隐藏项/未知字段/额外根字段保留，写回 raw NBT。
        auto *serverName = visibleItem(win, QStringLiteral("serverNameField"));
        auto *serverIp = visibleItem(win, QStringLiteral("serverIpField"));
        QVERIFY(serverName && serverIp);
        serverName->setProperty("text", QStringLiteral("界面新增"));
        serverIp->setProperty("text", QStringLiteral("ui.example.com:25565"));
        pressItem(visibleItem(win, QStringLiteral("serverAddButton")));
        QTRY_COMPARE(fixture.files.servers(a.id).value("servers").toList().size(), 3);
        QVariantList saved = fixture.files.servers(a.id).value("servers").toList();
        QCOMPARE(saved.at(0).toMap().value("name").toString(), QStringLiteral("手造服"));
        QCOMPARE(saved.at(0).toMap().value("acceptTextures").toInt(), 1);
        QCOMPARE(saved.at(1).toMap().value("acceptTextures").toInt(), -1);
        QCOMPARE(saved.at(2).toMap().value("name").toString(), QStringLiteral("界面新增"));
        QCOMPARE(saved.at(2).toMap().value("acceptTextures").toInt(), -1);
        const QByteArray afterAdd = readFile(dat);
        QVERIFY(afterAdd.startsWith(QByteArray::fromHex("0a0000")));
        QVERIFY(!(static_cast<uchar>(afterAdd.at(0)) == 0x1f && static_cast<uchar>(afterAdd.at(1)) == 0x8b));
        QVERIFY(afterAdd.contains(hiddenEntryRaw));
        QVERIFY(afterAdd.contains(extraRootRaw));
        QVERIFY(afterAdd.contains(acceptedRaw));
        QVERIFY(afterAdd.contains(customTagRaw));
        QVERIFY(afterAdd.contains(rankRaw));
        QVERIFY(!findTextContaining(win->contentItem(), QStringLiteral("隐藏服")));
        // 删除界面第 0 条（手造服）后保存：隐藏项与额外根字段仍在，中文二号的 rank 保留，手造服附加数据随条目移除。
        pressItem(visibleItem(win, QStringLiteral("serverDelete-0")));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("serverRemoveConfirmButton")));
        pressItem(visibleItem(win, QStringLiteral("serverRemoveConfirmButton")));
        QTRY_VERIFY_WITH_TIMEOUT(!modalOverlayActive(win), 5000);
        QTRY_COMPARE(fixture.files.servers(a.id).value("servers").toList().size(), 2);
        const QByteArray afterDelete = readFile(dat);
        QVERIFY(afterDelete.startsWith(QByteArray::fromHex("0a0000")));
        QVERIFY(!(static_cast<uchar>(afterDelete.at(0)) == 0x1f && static_cast<uchar>(afterDelete.at(1)) == 0x8b));
        QVERIFY(afterDelete.contains(hiddenEntryRaw));
        QVERIFY(afterDelete.contains(extraRootRaw));
        QVERIFY(afterDelete.contains(rankRaw));
        QVERIFY(!afterDelete.contains(acceptedRaw));
        QVERIFY(!afterDelete.contains(customTagRaw));
        QTRY_VERIFY(!findTextContaining(win->contentItem(), QStringLiteral("手造服")));
        QVERIFY(findText(win->contentItem(), QStringLiteral("中文二号")));
        QVERIFY(findText(win->contentItem(), QStringLiteral("界面新增")));
        QVERIFY(!findTextContaining(win->contentItem(), QStringLiteral("隐藏服")));
        QVERIFY(!findTextContaining(win->contentItem(), QStringLiteral("hidden.example.com")));
        fixture.assertNoWarnings();
    }

    // ---- 世界、截图与实例隔离；截图尺寸来自真实图片 ----
    void worldsScreenshotsAndScoping()
    {
        Base base;
        auto a = base.makeInstance(QStringLiteral("Alpha"));
        auto b = base.makeInstance(QStringLiteral("Beta"));
        InstanceFiles files(base.instancesFile, base.instancesRoot);
        putFile(a.directory + "/saves/World A/level.dat", "level");
        putFile(a.directory + "/saves/World A/icon.png", pngBytes(4, 4));
        putFile(a.directory + "/saves/World B/level.dat", "level");
        putFile(a.directory + "/saves/Broken/readme.txt", "x");
        putFile(a.directory + "/saves/ignored-file.txt", "x");
        putFile(b.directory + "/saves/Beta World/level.dat", "level");
        putFile(a.directory + "/screenshots/shot1.png", pngBytes(2, 3));
        putFile(a.directory + "/screenshots/shot2.jpg", pngBytes(5, 2));
        putFile(a.directory + "/screenshots/not-image.txt", "text");
        putFile(b.directory + "/screenshots/beta.png", pngBytes());
        putFile(a.directory + "/screenshots/.dot.png", pngBytes());
        putFile(base.temp.filePath(QStringLiteral("outside.png")), pngBytes());
        QVERIFY(QFile::link(base.temp.filePath(QStringLiteral("outside.png")), a.directory + "/screenshots/link.png"));

        const QVariantList worlds = files.worlds(a.id);
        QVERIFY2(files.lastError().isEmpty(), qPrintable(files.lastError()));
        QSet<QString> names;
        for (const QVariant &value : worlds) names.insert(value.toMap().value("name").toString());
        QVERIFY(names.contains(QStringLiteral("World A")));
        QVERIFY(names.contains(QStringLiteral("World B")));
        QVERIFY(names.contains(QStringLiteral("Broken")));
        QVERIFY(!names.contains(QStringLiteral("Beta World")));
        QVERIFY(!names.contains(QStringLiteral("ignored-file.txt")));
        const QVariantMap worldA = entryNamed(worlds, QStringLiteral("World A"));
        QCOMPARE(worldA.value("path").toString(), QStringLiteral("saves/World A"));
        QVERIFY(worldA.value("hasLevel").toBool());
        QVERIFY(worldA.value("iconUrl").toString().startsWith(QStringLiteral("file://")));
        QVERIFY(QFileInfo::exists(QUrl(worldA.value("iconUrl").toString()).toLocalFile()));
        QVERIFY(worldA.value("modifiedMs").toLongLong() > 0);
        QVERIFY(!entryNamed(worlds, QStringLiteral("Broken")).value("hasLevel").toBool());
        QVERIFY(entryNamed(worlds, QStringLiteral("Broken")).value("iconUrl").toString().isEmpty());

        const QVariantList shots = files.screenshots(a.id);
        QVERIFY2(files.lastError().isEmpty(), qPrintable(files.lastError()));
        QCOMPARE(shots.size(), 2);
        const QVariantMap shot1 = entryNamed(shots, QStringLiteral("shot1.png"));
        QCOMPARE(shot1.value("path").toString(), QStringLiteral("screenshots/shot1.png"));
        QCOMPARE(shot1.value("width").toInt(), 2);
        QCOMPARE(shot1.value("height").toInt(), 3);
        QCOMPARE(shot1.value("size").toLongLong(), qint64(pngBytes(2, 3).size()));
        QVERIFY(shot1.value("url").toString().startsWith(QStringLiteral("file://")));
        const QImage decoded(QUrl(shot1.value("url").toString()).toLocalFile());
        QVERIFY(!decoded.isNull());
        QCOMPARE(decoded.size(), QSize(2, 3));
        const QVariantMap shot2 = entryNamed(shots, QStringLiteral("shot2.jpg"));
        QCOMPARE(shot2.value("width").toInt(), 5);
        QCOMPARE(shot2.value("height").toInt(), 2);
        QVERIFY(!hasEntry(shots, QStringLiteral("beta.png")));
        QVERIFY(!hasEntry(shots, QStringLiteral("not-image.txt")));
        QVERIFY(!hasEntry(shots, QStringLiteral("link.png")));
        QVERIFY(!hasEntry(shots, QStringLiteral(".dot.png")));
        QVERIFY(hasEntry(files.screenshots(b.id), QStringLiteral("beta.png")));
        QVERIFY(!hasEntry(files.screenshots(b.id), QStringLiteral("shot1.png")));

        // 删除世界/截图（直接经文件服务；窗口另有二次确认）；符号链接目标不受影响。
        QVERIFY(files.removeEntry(a.id, QStringLiteral("screenshots/shot2.jpg")));
        QVERIFY(!QFileInfo::exists(a.directory + "/screenshots/shot2.jpg"));
        QVERIFY(files.removeEntry(a.id, QStringLiteral("saves/World B")));
        QVERIFY(!QFileInfo::exists(a.directory + "/saves/World B"));
        QVERIFY(QFileInfo::exists(a.directory + "/saves/World A"));
        QVERIFY(QFileInfo::exists(b.directory + "/saves/Beta World"));
        QVERIFY(!files.removeEntry(a.id, QStringLiteral("screenshots/link.png")));
        QVERIFY(QFileInfo::exists(base.temp.filePath(QStringLiteral("outside.png"))));
    }

    // ---- 窗口 QML：固定实例、11 个分区按顺序可切换且各自加载真实数据、无 QML 警告 ----
    void windowShowsOrderedSectionsAndPanes()
    {
        QmlFixture fixture;
        auto a = fixture.base.makeInstance(QStringLiteral("Alpha"));
        auto b = fixture.base.makeInstance(QStringLiteral("Beta"));
        seedFake(fixture.fake, a, {{QStringLiteral("group"), QStringLiteral("生存")},
                                   {QStringLiteral("icon"), QStringLiteral("applications-games")}});
        seedFake(fixture.fake, b, {{QStringLiteral("group"), QStringLiteral("另一个分组")}});
        seedInstanceFiles(fixture.base, fixture.files, a);
        fixture.load(a.id);
        QVERIFY(fixture.win);
        QQuickWindow *win = fixture.win.data();
        QCOMPARE(win->property("instanceId").toString(), a.id);
        QTRY_VERIFY(win->title().contains(a.name));
        QVERIFY(!win->title().contains(b.name));
        // 头部分组与图标来自本实例详情；不显示主窗口选中的其他实例。
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("生存")));
        QVERIFY(!findText(win->contentItem(), QStringLiteral("另一个分组")));

        struct Section { const char *label; const char *key; const char *pane; };
        const QList<Section> sections = {
            {"Minecraft 日志", "logs", "instancePane-logs"},
            {"版本", "version", "instancePane-version"},
            {"模组", "mods", "instancePane-mods"},
            {"资源包", "resourcepacks", "instancePane-resourcepacks"},
            {"光影包", "shaderpacks", "instancePane-shaderpacks"},
            {"备注", "notes", "instancePane-notes"},
            {"世界", "worlds", "instancePane-worlds"},
            {"服务器", "servers", "instancePane-servers"},
            {"截图", "screenshots", "instancePane-screenshots"},
            {"设置", "settings", "instancePane-settings"},
            {"其他日志", "otherLogs", "instancePane-otherLogs"},
        };

        // 左侧分区按要求的顺序自上而下排列，标签文字与导航项一一对应。
        qreal lastY = -1;
        for (const Section &section : sections) {
            auto *nav = findItemByName(win->contentItem(), QStringLiteral("instanceNav-") + QString::fromUtf8(section.key));
            QVERIFY2(nav, section.key);
            QVERIFY2(nav->isVisible(), section.key);
            const qreal y = nav->mapToScene(QPointF(0, 0)).y();
            QVERIFY2(y > lastY, section.key);
            lastY = y;
            auto *label = findText(win->contentItem(), QString::fromUtf8(section.label));
            QVERIFY2(label, section.label);
            QVERIFY2(nav->boundingRect().contains(nav->mapFromScene(label->mapToScene(label->boundingRect().center()))), section.label);
        }

        // 点击每个分区标签：对应分区加载，且默认直接显示真实的 Minecraft 日志。
        for (const Section &section : sections) {
            auto *label = findText(win->contentItem(), QString::fromUtf8(section.label));
            QVERIFY2(label, section.label);
            pressItem(label);
            QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QString::fromUtf8(section.pane)), 5000);
            QCoreApplication::processEvents();
        }

        // 日志分区确实读到 latest.log；Mod 分区列出真实的 demo.jar；世界/服务器/截图有真实条目。
        pressItem(findText(win->contentItem(), QStringLiteral("Minecraft 日志")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("logTextArea")), 5000);
        QTRY_VERIFY(visibleItem(win, QStringLiteral("logTextArea"))->property("text").toString().contains(QStringLiteral("Alpha error line")));
        pressItem(findText(win->contentItem(), QStringLiteral("模组")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("fileList")), 5000);
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("demo.jar")));
        pressItem(findText(win->contentItem(), QStringLiteral("世界")));
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("World A")));
        pressItem(findText(win->contentItem(), QStringLiteral("服务器")));
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("示例服")));
        pressItem(findText(win->contentItem(), QStringLiteral("截图")));
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("shot1.png")));
        pressItem(findText(win->contentItem(), QStringLiteral("其他日志")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-otherLogs")), 5000);
        auto *otherCombo = visibleItem(win, QStringLiteral("logFileCombo"));
        QVERIFY(otherCombo);
        QTRY_COMPARE(otherCombo->property("count").toInt(), 3);
        auto *otherArea = visibleItem(win, QStringLiteral("logTextArea"));
        QVERIFY(otherArea);
        const QStringList otherTexts{QStringLiteral("crash report body\n"), QStringLiteral("launcher output\n"), QStringLiteral("old archived log\n")};
        QTRY_VERIFY(otherTexts.contains(otherArea->property("text").toString()));
        fixture.assertNoWarnings();
    }

    // ---- 日志分区：搜索命中/上下跳转、换行、复制、刷新、尾部跟随与运行状态自动刷新 ----
    void logsPaneSearchWrapCopyAndRefresh()
    {
        QmlFixture fixture;
        auto a = fixture.base.makeInstance(QStringLiteral("Alpha"));
        seedFake(fixture.fake, a);
        seedInstanceFiles(fixture.base, fixture.files, a);
        fixture.load(a.id);
        QVERIFY(fixture.win);
        QQuickWindow *win = fixture.win.data();
        auto *area = visibleItem(win, QStringLiteral("logTextArea"));
        QVERIFY(area);
        QTRY_VERIFY(area->property("text").toString().contains(QStringLiteral("Alpha error line")));
        QVERIFY2(area->property("text").toString().startsWith(QStringLiteral("line one\n")), qPrintable(area->property("text").toString()));

        // 搜索：不区分大小写；命中数、选中文本与上一处/下一处循环。
        pressItem(visibleItem(win, QStringLiteral("logSearchToggle")));
        QQuickItem *field = nullptr;
        QTRY_VERIFY((field = visibleItem(win, QStringLiteral("logSearchField"))) != nullptr);
        field->setProperty("text", QStringLiteral("alpha"));
        auto *count = visibleItem(win, QStringLiteral("logSearchCount"));
        QVERIFY(count);
        QTRY_COMPARE(count->property("text").toString(), QStringLiteral("1 / 1"));
        QTRY_COMPARE(area->property("selectedText").toString(), QStringLiteral("Alpha"));
        field->setProperty("text", QStringLiteral("line"));
        QTRY_COMPARE(count->property("text").toString(), QStringLiteral("1 / 3"));
        pressItem(visibleItem(win, QStringLiteral("logSearchNextButton")));
        QTRY_COMPARE(count->property("text").toString(), QStringLiteral("2 / 3"));
        pressItem(visibleItem(win, QStringLiteral("logSearchNextButton")));
        QTRY_COMPARE(count->property("text").toString(), QStringLiteral("3 / 3"));
        pressItem(visibleItem(win, QStringLiteral("logSearchNextButton")));
        QTRY_COMPARE(count->property("text").toString(), QStringLiteral("1 / 3"));
        pressItem(visibleItem(win, QStringLiteral("logSearchPrevButton")));
        QTRY_COMPARE(count->property("text").toString(), QStringLiteral("3 / 3"));
        field->setProperty("text", QStringLiteral("no-such-text"));
        QTRY_COMPARE(count->property("text").toString(), QStringLiteral("无匹配"));
        // 关闭搜索：搜索框隐藏、选中清除。
        pressItem(visibleItem(win, QStringLiteral("logSearchToggle")));
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("logSearchField")));
        QCOMPARE(area->property("selectedText").toString(), QString());

        // 换行开关：WrapAnywhere(3) ↔ NoWrap(0)。
        QQuickItem *wrapCheck = visibleItem(win, QStringLiteral("logWrapCheck"));
        QVERIFY(wrapCheck);
        QVERIFY(wrapCheck->property("checked").toBool());
        QCOMPARE(area->property("wrapMode").toInt(), 3);
        pressItem(wrapCheck);
        QTRY_COMPARE(area->property("wrapMode").toInt(), 0);
        pressItem(wrapCheck);
        QTRY_COMPARE(area->property("wrapMode").toInt(), 3);

        // 尾部跟随开关默认开启；刷新后仍显示最新内容。
        QQuickItem *followCheck = visibleItem(win, QStringLiteral("logFollowCheck"));
        QVERIFY(followCheck);
        QVERIFY(followCheck->property("checked").toBool());
        pressItem(followCheck);
        QTRY_VERIFY(!followCheck->property("checked").toBool());
        pressItem(followCheck);
        QTRY_VERIFY(followCheck->property("checked").toBool());

        // 复制：复制当前显示内容到剪贴板，并在状态栏提示。
        pressItem(visibleItem(win, QStringLiteral("logCopyButton")));
        auto *status = visibleItem(win, QStringLiteral("logStatusLabel"));
        QVERIFY(status);
        QTRY_VERIFY(status->property("text").toString().contains(QStringLiteral("已复制")));
        if (QClipboard *clipboard = QGuiApplication::clipboard()) {
            if (!clipboard->text().isEmpty())
                QCOMPARE(clipboard->text(), area->property("text").toString());
        }

        // 刷新读到磁盘上的新内容（显式刷新，不靠定时器）。
        {
            QFile logFile(a.directory + "/logs/latest.log");
            QVERIFY(logFile.open(QIODevice::Append));
            logFile.write("fourth line after refresh\n");
            logFile.close();
        }
        pressItem(visibleItem(win, QStringLiteral("logRefreshButton")));
        QTRY_VERIFY(area->property("text").toString().contains(QStringLiteral("fourth line after refresh")));

        // 运行状态变化时自动重新读取日志（事件驱动）；停止后再次刷新。
        {
            QFile logFile(a.directory + "/logs/latest.log");
            QVERIFY(logFile.open(QIODevice::Append));
            logFile.write("runtime line\n");
            logFile.close();
        }
        fixture.fake.forceRunning(a.id);
        QTRY_VERIFY(area->property("text").toString().contains(QStringLiteral("runtime line")));
        QVERIFY(fixture.fake.stopInstance(a.id));
        QTRY_VERIFY(!area->property("text").toString().contains(QStringLiteral("never")));
        QVERIFY(visibleItem(win, QStringLiteral("logExportButton"))->isEnabled());
        fixture.assertNoWarnings();
    }

    // ---- 文件管理分区：启停、刷新后添加、删除确认、共享分区切换、运行中保护 ----
    void filesPaneManagesModsAndRunningGuard()
    {
        QmlFixture fixture;
        auto a = fixture.base.makeInstance(QStringLiteral("Alpha"));
        seedFake(fixture.fake, a);
        seedInstanceFiles(fixture.base, fixture.files, a);
        fixture.load(a.id);
        QVERIFY(fixture.win);
        QQuickWindow *win = fixture.win.data();

        pressItem(findText(win->contentItem(), QStringLiteral("模组")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-mods")), 5000);
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("demo.jar")));
        QVERIFY(findText(win->contentItem(), QStringLiteral("off.jar")));
        QVERIFY(findText(win->contentItem(), QStringLiteral("已启用")));
        QVERIFY(findText(win->contentItem(), QStringLiteral("已禁用")));

        // 禁用/启用：真实改名为 .disabled 再恢复；界面条目与按钮文字随刷新更新。
        pressItem(visibleItem(win, QStringLiteral("fileToggle-0")));
        QTRY_VERIFY(QFileInfo::exists(a.directory + "/mods/demo.jar.disabled"));
        QVERIFY(!QFileInfo::exists(a.directory + "/mods/demo.jar"));
        QTRY_COMPARE(visibleItem(win, QStringLiteral("fileToggle-0"))->property("text").toString(), QStringLiteral("启用"));
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("已禁用 demo.jar")));
        pressItem(visibleItem(win, QStringLiteral("fileToggle-0")));
        QTRY_VERIFY(QFileInfo::exists(a.directory + "/mods/demo.jar"));
        QTRY_COMPARE(visibleItem(win, QStringLiteral("fileToggle-0"))->property("text").toString(), QStringLiteral("禁用"));

        // 添加：经文件服务放入后点「刷新」出现；删除需二次确认。
        const QString external = fixture.base.temp.filePath(QStringLiteral("added.jar"));
        putFile(external, "added");
        QVERIFY(fixture.files.addFiles(a.id, QStringLiteral("mods"), QVariantList{QUrl::fromLocalFile(external)}));
        pressItem(visibleItem(win, QStringLiteral("fileRefreshButton")));
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("added.jar")));
        QCOMPARE(visibleItem(win, QStringLiteral("fileList"))->property("count").toInt(), 3);
        pressItem(visibleItem(win, QStringLiteral("fileDelete-0")));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("fileRemoveConfirmButton")));
        // 取消：文件保留，对话框关闭。
        pressItem(visibleItem(win, QStringLiteral("fileRemoveCancelButton")));
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("fileRemoveConfirmButton")));
        QTRY_VERIFY_WITH_TIMEOUT(!modalOverlayActive(win), 5000);
        QVERIFY(QFileInfo::exists(a.directory + "/mods/added.jar"));
        pressItem(visibleItem(win, QStringLiteral("fileDelete-0")));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("fileRemoveConfirmButton")));
        pressItem(visibleItem(win, QStringLiteral("fileRemoveConfirmButton")));
        QTRY_VERIFY_WITH_TIMEOUT(!modalOverlayActive(win), 5000);
        QTRY_VERIFY(!QFileInfo::exists(a.directory + "/mods/added.jar"));
        QTRY_VERIFY(!findText(win->contentItem(), QStringLiteral("added.jar")));
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("已删除 added.jar")));

        // 资源包/光影包与 Mod 共用同一个分区文件：切换后显示对应目录，不会串数据。
        pressItem(findText(win->contentItem(), QStringLiteral("资源包")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-resourcepacks")), 5000);
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("pack.zip")));
        QVERIFY(findText(win->contentItem(), QStringLiteral("CoolPack")));
        QVERIFY(!findText(win->contentItem(), QStringLiteral("demo.jar")));
        pressItem(findText(win->contentItem(), QStringLiteral("光影包")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-shaderpacks")), 5000);
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("shine.zip")));
        QVERIFY(!findText(win->contentItem(), QStringLiteral("pack.zip")));
        // 切回模组：列表回到 mods/。
        pressItem(findText(win->contentItem(), QStringLiteral("模组")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-mods")), 5000);
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("demo.jar")));
        QVERIFY(!findText(win->contentItem(), QStringLiteral("shine.zip")));

        // 运行中保护：添加/启停/删除禁用并显示提示；结束运行后可操作。
        fixture.fake.forceRunning(a.id);
        QTRY_VERIFY(visibleItem(win, QStringLiteral("fileRunningHint")));
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("fileAddButton"))->isEnabled());
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("fileDelete-0"))->isEnabled());
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("fileToggle-0"))->isEnabled());
        QVERIFY(QFileInfo::exists(a.directory + "/mods/demo.jar"));
        // 运行中点击禁用按钮无效（按钮禁用，直接调用函数也应被保护）。
        QVariantMap entry;
        entry.insert(QStringLiteral("path"), QStringLiteral("mods/demo.jar"));
        entry.insert(QStringLiteral("enabled"), true);
        entry.insert(QStringLiteral("displayName"), QStringLiteral("demo.jar"));
        QVERIFY(QMetaObject::invokeMethod(visibleItem(win, QStringLiteral("instancePane-mods")), "toggle", Q_ARG(QVariant, QVariant(entry))));
        QCoreApplication::processEvents();
        QVERIFY(QFileInfo::exists(a.directory + "/mods/demo.jar"));
        QVERIFY(fixture.fake.stopInstance(a.id));
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("fileRunningHint")));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("fileAddButton"))->isEnabled());
        QTRY_VERIFY(visibleItem(win, QStringLiteral("fileDelete-0"))->isEnabled());
        fixture.assertNoWarnings();
    }

    // ---- 世界/服务器/截图：真实数据、图标预览、添加与删除确认、世界导入 ----
    void worldsServersScreenshotsPanes()
    {
        QmlFixture fixture;
        auto a = fixture.base.makeInstance(QStringLiteral("Alpha"));
        auto b = fixture.base.makeInstance(QStringLiteral("Beta"));
        seedFake(fixture.fake, a);
        seedFake(fixture.fake, b);
        seedInstanceFiles(fixture.base, fixture.files, a);
        // 让 World B 成为最近修改的世界（列表按最后修改时间倒序，索引 0 即 World B）。
        QTest::qWait(30);
        putFile(a.directory + "/saves/World B/level.dat", QByteArrayLiteral("level-new"));
        fixture.load(a.id);
        QVERIFY(fixture.win);
        QQuickWindow *win = fixture.win.data();

        // ---- 世界 ----
        pressItem(findText(win->contentItem(), QStringLiteral("世界")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-worlds")), 5000);
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("World A")));
        QVERIFY(findText(win->contentItem(), QStringLiteral("World B")));
        // World A 的 icon.png 作为真实世界图标预览（索引 1）。
        auto *worldIcon = findItemByName(win->contentItem(), QStringLiteral("worldIcon-1"));
        QVERIFY(worldIcon);
        QVERIFY2(worldIcon->property("source").toString().startsWith(QStringLiteral("file://")), qPrintable(worldIcon->property("source").toString()));
        QTRY_COMPARE(worldIcon->property("status").toInt(), 1);
        // 删除需要二次确认：取消保留，确认才删。
        pressItem(visibleItem(win, QStringLiteral("worldDelete-0")));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("worldRemoveConfirmButton")));
        pressItem(visibleItem(win, QStringLiteral("worldRemoveCancelButton")));
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("worldRemoveConfirmButton")));
        QTRY_VERIFY_WITH_TIMEOUT(!modalOverlayActive(win), 5000);
        QVERIFY(QFileInfo::exists(a.directory + "/saves/World B/level.dat"));
        pressItem(visibleItem(win, QStringLiteral("worldDelete-0")));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("worldRemoveConfirmButton")));
        pressItem(visibleItem(win, QStringLiteral("worldRemoveConfirmButton")));
        QTRY_VERIFY_WITH_TIMEOUT(!modalOverlayActive(win), 5000);
        QTRY_VERIFY(!QFileInfo::exists(a.directory + "/saves/World B"));
        QTRY_VERIFY(!findText(win->contentItem(), QStringLiteral("World B")));
        QVERIFY(QFileInfo::exists(a.directory + "/saves/World A/level.dat"));
        QVERIFY(findText(win->contentItem(), QStringLiteral("World A")));
        // 导入世界文件夹（目录选择器选中的路径交给分区函数，走真实复制与校验）。
        const QString imported = fixture.base.temp.filePath(QStringLiteral("ImportedWorld"));
        putFile(imported + "/level.dat", QByteArrayLiteral("level"));
        auto *worldsPane = visibleItem(win, QStringLiteral("instancePane-worlds"));
        QVERIFY(worldsPane);
        QVERIFY(QMetaObject::invokeMethod(worldsPane, "importWorldPath", Q_ARG(QVariant, QVariant(imported))));
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("ImportedWorld")));
        QVERIFY(QFileInfo::exists(a.directory + "/saves/ImportedWorld/level.dat"));
        QVERIFY(QFileInfo::exists(imported + "/level.dat"));

        // ---- 服务器（真实 servers.dat） ----
        pressItem(findText(win->contentItem(), QStringLiteral("服务器")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-servers")), 5000);
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("示例服")));
        QVERIFY(findText(win->contentItem(), QStringLiteral("二号")));
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("共 2 个服务器（位于 servers.dat）")));
        // 服务器图标来自 servers.dat 里的真实 base64 PNG，显示为 data URL 预览。
        auto *serverIcon = findItemByName(win->contentItem(), QStringLiteral("serverIcon-0"));
        QVERIFY(serverIcon);
        QVERIFY2(serverIcon->property("source").toString().startsWith(QStringLiteral("data:image/png;base64,")), qPrintable(serverIcon->property("source").toString()));
        QTRY_COMPARE(serverIcon->property("status").toInt(), 1);
        // 添加服务器：写回真实 servers.dat，并清空输入框。
        auto *serverName = visibleItem(win, QStringLiteral("serverNameField"));
        auto *serverIp = visibleItem(win, QStringLiteral("serverIpField"));
        QVERIFY(serverName && serverIp);
        serverName->setProperty("text", QStringLiteral("新服"));
        serverIp->setProperty("text", QStringLiteral("new.example.com:25565"));
        pressItem(visibleItem(win, QStringLiteral("serverAddButton")));
        QTRY_COMPARE(fixture.files.servers(a.id).value("servers").toList().size(), 3);
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("新服")));
        QTRY_COMPARE(visibleItem(win, QStringLiteral("serverNameField"))->property("text").toString(), QString());
        QCOMPARE(visibleItem(win, QStringLiteral("serverIpField"))->property("text").toString(), QString());
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("已保存到 servers.dat（3 个服务器）")));
        const QVariantList saved = fixture.files.servers(a.id).value("servers").toList();
        QCOMPARE(saved.at(2).toMap().value("name").toString(), QStringLiteral("新服"));
        QCOMPARE(saved.at(2).toMap().value("ip").toString(), QStringLiteral("new.example.com:25565"));
        // 删除服务器：确认后写回 servers.dat。
        pressItem(visibleItem(win, QStringLiteral("serverDelete-0")));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("serverRemoveConfirmButton")));
        pressItem(visibleItem(win, QStringLiteral("serverRemoveConfirmButton")));
        QTRY_VERIFY_WITH_TIMEOUT(!modalOverlayActive(win), 5000);
        QTRY_COMPARE(fixture.files.servers(a.id).value("servers").toList().size(), 2);
        QTRY_VERIFY(!findText(win->contentItem(), QStringLiteral("示例服")));
        QVERIFY(findText(win->contentItem(), QStringLiteral("新服")));
        QVERIFY(findText(win->contentItem(), QStringLiteral("二号")));
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("已删除服务器并保存到 servers.dat")));

        // ---- 截图（真实缩略图与放大预览） ----
        pressItem(findText(win->contentItem(), QStringLiteral("截图")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-screenshots")), 5000);
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("shot1.png")));
        auto *thumb = findItemByName(win->contentItem(), QStringLiteral("screenshotThumb-0"));
        QVERIFY(thumb);
        QVERIFY2(thumb->property("source").toString().startsWith(QStringLiteral("file://")), qPrintable(thumb->property("source").toString()));
        QTRY_COMPARE(thumb->property("status").toInt(), 1);
        QTRY_VERIFY(findTextContaining(win->contentItem(), QStringLiteral("2×3")));
        pressItem(visibleItem(win, QStringLiteral("screenshotPreview-0")));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("screenshotPreviewCloseButton")));
        auto *caption = visibleItem(win, QStringLiteral("screenshotPreviewCaption"));
        QVERIFY(caption);
        QVERIFY2(caption->property("text").toString().contains(QStringLiteral("shot1.png")), qPrintable(caption->property("text").toString()));
        QVERIFY(caption->property("text").toString().contains(QStringLiteral("2×3")));
        pressItem(visibleItem(win, QStringLiteral("screenshotPreviewCloseButton")));
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("screenshotPreviewCloseButton")));
        QTRY_VERIFY_WITH_TIMEOUT(!modalOverlayActive(win), 5000);
        // 删除截图：确认后文件消失、空态提示出现。
        pressItem(visibleItem(win, QStringLiteral("screenshotDelete-0")));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("screenshotRemoveConfirmButton")));
        pressItem(visibleItem(win, QStringLiteral("screenshotRemoveConfirmButton")));
        QTRY_VERIFY_WITH_TIMEOUT(!modalOverlayActive(win), 5000);
        QTRY_VERIFY(!QFileInfo::exists(a.directory + "/screenshots/shot1.png"));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("screenshotEmptyLabel")));
        fixture.assertNoWarnings();
    }

    // ---- 设置分区（全局总开关、完整性/Java 兼容性、Java 指派、失败恢复）与备注分区 ----
    void settingsNotesJavaPanes()
    {
        QmlFixture fixture;
        auto a = fixture.base.makeInstance(QStringLiteral("Alpha"));
        seedFake(fixture.fake, a);
        seedInstanceFiles(fixture.base, fixture.files, a);
        fixture.load(a.id);
        QVERIFY(fixture.win);
        QQuickWindow *win = fixture.win.data();

        pressItem(findText(win->contentItem(), QStringLiteral("设置")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-settings")), 5000);
        auto *useGlobalSwitch = visibleItem(win, QStringLiteral("settingsUseGlobalSwitch"));
        auto *gameCheck = visibleItem(win, QStringLiteral("settingsVerifyGameCheck"));
        auto *javaCheck = visibleItem(win, QStringLiteral("settingsVerifyJavaCheck"));
        auto *globalHint = visibleItem(win, QStringLiteral("settingsGlobalHint"));
        auto *javaTextLabel = visibleItem(win, QStringLiteral("settingsJavaText"));
        auto *clearJava = visibleItem(win, QStringLiteral("settingsClearJavaButton"));
        auto *status = visibleItem(win, QStringLiteral("settingsStatusLabel"));
        QVERIFY(useGlobalSwitch && gameCheck && javaCheck && globalHint && javaTextLabel && clearJava);

        // 默认跟随全局设置：两个检查项显示全局值且不可单独改。
        QVERIFY(useGlobalSwitch->property("checked").toBool());
        QVERIFY(gameCheck->property("checked").toBool());
        QVERIFY(!gameCheck->property("enabled").toBool());
        QVERIFY(javaCheck->property("checked").toBool());
        QVERIFY(!javaCheck->property("enabled").toBool());
        QVERIFY(globalHint->isVisible());
        QVERIFY(globalHint->property("text").toString().contains(QStringLiteral("跟随全局设置")));
        QVERIFY(!visibleItem(win, QStringLiteral("settingsLocalHint")));

        // 关闭总开关：两个检查项变为可编辑，且不改动全局设置。
        pressItem(useGlobalSwitch);
        QTRY_VERIFY(!fixture.fake.data.value(a.id).value("useGlobalChecks").toBool());
        QTRY_VERIFY(visibleItem(win, QStringLiteral("settingsVerifyGameCheck"))->property("enabled").toBool());
        QTRY_VERIFY(visibleItem(win, QStringLiteral("settingsVerifyJavaCheck"))->property("enabled").toBool());
        QVERIFY(visibleItem(win, QStringLiteral("settingsLocalHint")));
        QVERIFY(!visibleItem(win, QStringLiteral("settingsGlobalHint")));
        QVERIFY(fixture.fakeSettings.verifyGame());
        QVERIFY(fixture.fakeSettings.verifyJava());

        // 单独关闭本实例的两项检查：立即保存到实例数据，全局设置不变。
        pressItem(visibleItem(win, QStringLiteral("settingsVerifyGameCheck")));
        QTRY_VERIFY(!fixture.fake.data.value(a.id).value("verifyGame").toBool());
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("settingsVerifyGameCheck"))->property("checked").toBool());
        pressItem(visibleItem(win, QStringLiteral("settingsVerifyJavaCheck")));
        QTRY_VERIFY(!fixture.fake.data.value(a.id).value("verifyJava").toBool());
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("settingsVerifyJavaCheck"))->property("checked").toBool());

        // 保存失败：开关恢复原值并显示错误，不写坏假数据。
        fixture.fake.failUpdate = true;
        pressItem(visibleItem(win, QStringLiteral("settingsVerifyGameCheck")));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("settingsStatusLabel")));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("settingsStatusLabel"))->property("text").toString().contains(QStringLiteral("无法保存实例设置")));
        QVERIFY(!fixture.fake.data.value(a.id).value("verifyGame").toBool());
        QVERIFY(!visibleItem(win, QStringLiteral("settingsVerifyGameCheck"))->property("checked").toBool());
        fixture.fake.failUpdate = false;
        pressItem(visibleItem(win, QStringLiteral("settingsVerifyGameCheck")));
        QTRY_VERIFY(fixture.fake.data.value(a.id).value("verifyGame").toBool());

        // 本实例单独设置时不受全局开关影响（本地值可反向覆盖全局）。
        fixture.fakeSettings.setVerifyGame(false);
        QTest::qWait(80);
        QVERIFY(visibleItem(win, QStringLiteral("settingsVerifyGameCheck"))->property("enabled").toBool());
        QVERIFY(visibleItem(win, QStringLiteral("settingsVerifyGameCheck"))->property("checked").toBool());
        fixture.fakeSettings.setVerifyGame(true);
        QTest::qWait(80);
        QVERIFY(visibleItem(win, QStringLiteral("settingsVerifyGameCheck"))->property("enabled").toBool());
        // 重新打开「使用全局设置」：按全局值显示、不可单独改；全局开关变化实时反映。
        pressItem(visibleItem(win, QStringLiteral("settingsUseGlobalSwitch")));
        QTRY_VERIFY(fixture.fake.data.value(a.id).value("useGlobalChecks").toBool());
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("settingsVerifyGameCheck"))->property("enabled").toBool());
        QTRY_VERIFY(visibleItem(win, QStringLiteral("settingsVerifyGameCheck"))->property("checked").toBool());
        fixture.fakeSettings.setVerifyGame(false);
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("settingsVerifyGameCheck"))->property("checked").toBool());
        QTRY_VERIFY(visibleItem(win, QStringLiteral("settingsGlobalHint"))->property("text").toString().contains(QStringLiteral("关闭")));
        fixture.fakeSettings.setVerifyGame(true);
        QTRY_VERIFY(visibleItem(win, QStringLiteral("settingsVerifyGameCheck"))->property("checked").toBool());
        fixture.fakeSettings.setVerifyJava(false);
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("settingsVerifyJavaCheck"))->property("checked").toBool());
        QTRY_VERIFY(visibleItem(win, QStringLiteral("settingsGlobalHint"))->property("text").toString().contains(QStringLiteral("关闭")));
        fixture.fakeSettings.setVerifyJava(true);
        QTRY_VERIFY(visibleItem(win, QStringLiteral("settingsVerifyJavaCheck"))->property("checked").toBool());

        // Java 指派：选择路径只写入本实例的 javaChoice；取消指定回到跟随启动检查。
        QVERIFY(!visibleItem(win, QStringLiteral("settingsClearJavaButton"))->property("enabled").toBool());
        QVERIFY(visibleItem(win, QStringLiteral("settingsJavaText"))->property("text").toString().contains(QStringLiteral("跟随启动检查结果")));
        const QString chosenJava = QStringLiteral("/opt/jdk17/bin/java");
        QVERIFY(QMetaObject::invokeMethod(visibleItem(win, QStringLiteral("instancePane-settings")), "chooseJavaPath", Q_ARG(QVariant, QVariant(chosenJava))));
        QTRY_COMPARE(fixture.fake.data.value(a.id).value("javaChoice").toString(), chosenJava);
        QTRY_COMPARE(fixture.fake.data.value(a.id).value("javaText").toString(), chosenJava);
        QTRY_VERIFY(visibleItem(win, QStringLiteral("settingsJavaText"))->property("text").toString().contains(QStringLiteral("已指定")));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("settingsJavaText"))->property("text").toString().contains(chosenJava));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("settingsClearJavaButton"))->property("enabled").toBool());
        pressItem(visibleItem(win, QStringLiteral("settingsClearJavaButton")));
        QTRY_VERIFY(fixture.fake.data.value(a.id).value("javaChoice").toString().isEmpty());
        QTRY_COMPARE(fixture.fake.data.value(a.id).value("javaText").toString(), QStringLiteral("系统 Java 17"));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("settingsJavaText"))->property("text").toString().contains(QStringLiteral("跟随启动检查结果")));
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("settingsClearJavaButton"))->property("enabled").toBool());

        // ---- 备注：保存到实例索引；切换分区/关闭分区时自动保存未保存修改 ----
        pressItem(findText(win->contentItem(), QStringLiteral("备注")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-notes")), 5000);
        auto *notesArea = visibleItem(win, QStringLiteral("notesTextArea"));
        QVERIFY(notesArea);
        notesArea->setProperty("text", QStringLiteral("这是我的备注"));
        QTRY_COMPARE(visibleItem(win, QStringLiteral("notesDirtyLabel"))->property("text").toString(), QStringLiteral("有未保存的修改"));
        pressItem(visibleItem(win, QStringLiteral("notesSaveButton")));
        QTRY_COMPARE(fixture.fake.data.value(a.id).value("notes").toString(), QStringLiteral("这是我的备注"));
        QTRY_COMPARE(visibleItem(win, QStringLiteral("notesDirtyLabel"))->property("text").toString(), QStringLiteral("已保存"));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("notesStatusLabel"))->property("text").toString().contains(QStringLiteral("已保存")));
        // 切换分区后再回来：文本保留并来自实例数据。
        pressItem(findText(win->contentItem(), QStringLiteral("版本")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-version")), 5000);
        pressItem(findText(win->contentItem(), QStringLiteral("备注")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-notes")), 5000);
        auto *notesAgain = visibleItem(win, QStringLiteral("notesTextArea"));
        QVERIFY(notesAgain);
        QTRY_COMPARE(notesAgain->property("text").toString(), QStringLiteral("这是我的备注"));
        // 不点保存直接切走：离开分区时自动保存，避免输入丢失。
        notesAgain->setProperty("text", QStringLiteral("自动保存的第二次修改"));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("notesDirtyLabel"))->property("text").toString() == QStringLiteral("有未保存的修改"));
        pressItem(findText(win->contentItem(), QStringLiteral("版本")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-version")), 5000);
        QTRY_COMPARE(fixture.fake.data.value(a.id).value("notes").toString(), QStringLiteral("自动保存的第二次修改"));
        pressItem(findText(win->contentItem(), QStringLiteral("备注")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-notes")), 5000);
        auto *notesFinal = visibleItem(win, QStringLiteral("notesTextArea"));
        QVERIFY(notesFinal);
        QTRY_COMPARE(notesFinal->property("text").toString(), QStringLiteral("自动保存的第二次修改"));
        fixture.assertNoWarnings();
    }

    // 语言热切换：打开中的实例管理窗口重读 locale-dependent 只读详情（加载器/Java 说明），
    // 不清原始数据（名称/分组/未保存备注草稿）与窗口状态（当前分区）；FileDialog 操作标签同步切换。
    void windowLanguageSwitchRefreshesDetailText()
    {
        TempAppData appData;
        const QString appDataPath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QVERIFY2(!appDataPath.isEmpty() && appDataPath.startsWith(appData.dir.path()),
                 qPrintable(QStringLiteral("AppDataLocation 未隔离到临时目录：%1").arg(appDataPath)));
        I18n *i18nContext = I18n::instance();
        QVERIFY(i18nContext);
        QVERIFY(i18nContext->setLanguage(QStringLiteral("zh_CN")));
        const auto restoreLanguage = qScopeGuard([i18nContext] { i18nContext->setLanguage(QStringLiteral("zh_CN")); });

        QmlFixture fixture;
        auto a = fixture.base.makeInstance(QStringLiteral("Alpha"));
        fixture.fake.localizedDetail = true;
        seedFake(fixture.fake, a, {{QStringLiteral("group"), QStringLiteral("生存")}});
        seedInstanceFiles(fixture.base, fixture.files, a);
        fixture.load(a.id);
        QVERIFY(fixture.win);
        QQuickWindow *win = fixture.win.data();

        // 初始简中：分区键「模组」、头部加载器说明「原版」都来自稳定键/控制器当前语言。
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("模组")));
        QVERIFY(!findText(win->contentItem(), QStringLiteral("Mods")));
        auto *versionLine = visibleItem(win, QStringLiteral("instanceVersionLine"));
        QVERIFY(versionLine);
        QTRY_VERIFY(versionLine->property("text").toString().contains(QStringLiteral("原版")));
        QVERIFY(findText(win->contentItem(), QStringLiteral("生存")));

        // 日志分区导出（保存）对话框：简中操作标签为 保存/取消。
        QObject *exportDialog = fileDialogTitled(win, QStringLiteral("导出日志"));
        QVERIFY2(exportDialog, "日志分区应有导出日志 FileDialog");
        QCOMPARE(exportDialog->property("acceptLabel").toString(), QStringLiteral("保存"));
        QCOMPARE(exportDialog->property("rejectLabel").toString(), QStringLiteral("取消"));

        // 模组分区添加（多选）对话框：简中操作标签为 打开/取消。
        pressItem(findText(win->contentItem(), QStringLiteral("模组")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-mods")), 5000);
        QObject *addDialog = fileDialogTitled(win, QStringLiteral("添加 Mod 文件"));
        QVERIFY2(addDialog, "模组分区应有添加文件 FileDialog");
        QCOMPARE(addDialog->property("acceptLabel").toString(), QStringLiteral("打开"));
        QCOMPARE(addDialog->property("rejectLabel").toString(), QStringLiteral("取消"));

        // 设置分区：Java 说明是 locale-dependent 只读实例文本；对话框为 OpenFile 打开/取消。
        pressItem(findText(win->contentItem(), QStringLiteral("设置")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-settings")), 5000);
        auto *javaText = visibleItem(win, QStringLiteral("settingsJavaText"));
        QVERIFY(javaText);
        QTRY_VERIFY(javaText->property("text").toString().contains(QStringLiteral("跟随启动检查结果")));
        QVERIFY(javaText->property("text").toString().contains(QStringLiteral("实例 Java")));
        QObject *javaDialog = fileDialogTitled(win, QStringLiteral("选择 Java 可执行文件"));
        QVERIFY2(javaDialog, "设置分区应有选择 Java 的 FileDialog");
        QCOMPARE(javaDialog->property("acceptLabel").toString(), QStringLiteral("打开"));
        QCOMPARE(javaDialog->property("rejectLabel").toString(), QStringLiteral("取消"));

        // 切到英文：打开中的窗口/分区立即刷新（qsTrId、稳定键分区标签、控制器只读详情）。
        QVERIFY2(i18nContext->setLanguage(QStringLiteral("en_US")), qPrintable(i18nContext->lastError()));
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("Mods")));
        QVERIFY(!findText(win->contentItem(), QStringLiteral("模组")));
        QTRY_VERIFY(versionLine->property("text").toString().contains(QStringLiteral("Vanilla")));
        QVERIFY(!versionLine->property("text").toString().contains(QStringLiteral("原版")));
        QVERIFY2(visibleItem(win, QStringLiteral("instancePane-settings")), "语言切换不应重置当前分区");
        QCOMPARE(win->property("currentSection").toString(), QStringLiteral("settings"));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("settingsJavaText"))->property("text").toString()
                        .contains(QStringLiteral("Follow startup check result")));
        QVERIFY(visibleItem(win, QStringLiteral("settingsJavaText"))->property("text").toString()
                    .contains(QStringLiteral("Instance Java")));
        // 原始数据（实例名称/分组）直通，不随语言翻译；FileDialog 标签切换为英文 Open/Cancel。
        QVERIFY(findText(win->contentItem(), QStringLiteral("Alpha")));
        QVERIFY(findText(win->contentItem(), QStringLiteral("生存")));
        QObject *javaDialogEn = fileDialogTitled(win, QStringLiteral("Select Java executable file"));
        QVERIFY2(javaDialogEn, "设置分区 FileDialog 标题应随重译更新");
        QCOMPARE(javaDialogEn->property("acceptLabel").toString(), QStringLiteral("Open"));
        QCOMPARE(javaDialogEn->property("rejectLabel").toString(), QStringLiteral("Cancel"));

        // 英文下切到模组分区：添加文件 FileDialog 为 Open/Cancel；再切到备注写下未保存草稿。
        pressItem(findText(win->contentItem(), QStringLiteral("Mods")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-mods")), 5000);
        QObject *addDialogEn = fileDialogTitled(win, QStringLiteral("Add Mod File"));
        QVERIFY2(addDialogEn, "模组分区 FileDialog 标题应随重译更新");
        QCOMPARE(addDialogEn->property("acceptLabel").toString(), QStringLiteral("Open"));
        QCOMPARE(addDialogEn->property("rejectLabel").toString(), QStringLiteral("Cancel"));
        pressItem(findText(win->contentItem(), QStringLiteral("Notes")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-notes")), 5000);
        auto *notesArea = visibleItem(win, QStringLiteral("notesTextArea"));
        QVERIFY(notesArea);
        notesArea->setProperty("text", QStringLiteral("草稿备注"));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("notesDirtyLabel"))->property("text").toString()
                        .contains(QStringLiteral("unsaved changes")));

        // 备注草稿存在时切回简中：只刷新只读文本，不清草稿、不切走分区、不改原始备注数据。
        QVERIFY2(i18nContext->setLanguage(QStringLiteral("zh_CN")), qPrintable(i18nContext->lastError()));
        QTRY_VERIFY(findText(win->contentItem(), QStringLiteral("模组")));
        QTRY_VERIFY(versionLine->property("text").toString().contains(QStringLiteral("原版")));
        QCOMPARE(win->property("currentSection").toString(), QStringLiteral("notes"));
        QVERIFY2(visibleItem(win, QStringLiteral("instancePane-notes")), "语言切换不应卸载当前分区");
        QCOMPARE(visibleItem(win, QStringLiteral("notesTextArea"))->property("text").toString(), QStringLiteral("草稿备注"));
        QTRY_COMPARE(visibleItem(win, QStringLiteral("notesDirtyLabel"))->property("text").toString(), QStringLiteral("有未保存的修改"));
        QVERIFY2(!fixture.fake.data.value(a.id).value("notes").toString().contains(QStringLiteral("草稿备注")),
                 "语言切换不应自动保存或改写备注原始数据");
        // 切换后草稿仍可正常保存（证明草稿未被失效/清空）。
        pressItem(visibleItem(win, QStringLiteral("notesSaveButton")));
        QTRY_COMPARE(fixture.fake.data.value(a.id).value("notes").toString(), QStringLiteral("草稿备注"));
        fixture.assertNoWarnings();
    }

    // 语言热切换：文件服务失败原因/提示按稳定消息快照重渲染，不重跑动作或文件 I/O。
    // 覆盖：启停冲突、原始键样/%2 文件名、局部稳定键提示、控制器清除/刷新后的错误快照。
    void languageSwitchRerendersFileErrorsAndSnapshots()
    {
        TempAppData appData;
        const QString appDataPath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QVERIFY2(!appDataPath.isEmpty() && appDataPath.startsWith(appData.dir.path()),
                 qPrintable(QStringLiteral("AppDataLocation 未隔离到临时目录：%1").arg(appDataPath)));
        I18n *i18nContext = I18n::instance();
        QVERIFY(i18nContext);
        QVERIFY2(i18nContext->setLanguage(QStringLiteral("zh_CN")), qPrintable(i18nContext->lastError()));
        const auto restoreLanguage = qScopeGuard([i18nContext] { i18nContext->setLanguage(QStringLiteral("zh_CN")); });

        QmlFixture fixture;
        auto a = fixture.base.makeInstance(QStringLiteral("Alpha"));
        seedFake(fixture.fake, a);
        seedInstanceFiles(fixture.base, fixture.files, a);
        // 启停冲突：启用 .disabled 时目标同名已存在；另放原始键样/%2 文件名验证不查表、不重格式化。
        putFile(a.directory + "/mods/clash.jar", "clash");
        putFile(a.directory + "/mods/clash.jar.disabled", "clash-off");
        putFile(a.directory + "/mods/%2.jar", "percent");
        putFile(a.directory + "/mods/%2.jar.disabled", "percent-off");
        putFile(a.directory + "/mods/imports.files.error.entry_missing", "key-like");
        putFile(a.directory + "/mods/imports.files.error.entry_missing.disabled", "key-like-off");
        fixture.load(a.id);
        QVERIFY(fixture.win);
        QQuickWindow *win = fixture.win.data();
        pressItem(findText(win->contentItem(), QStringLiteral("模组")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-mods")), 5000);
        QQuickItem *pane = visibleItem(win, QStringLiteral("instancePane-mods"));
        QVERIFY(pane);
        const int initialCount = visibleItem(win, QStringLiteral("fileList"))->property("count").toInt();
        QCOMPARE(initialCount, 8);
        auto statusText = [&]() {
            QQuickItem *label = visibleItem(win, QStringLiteral("fileStatusLabel"));
            return label ? label->property("text").toString() : QString();
        };
        auto toggleEntry = [&](const QString &name, bool enabled) {
            QVariantMap entry;
            entry.insert(QStringLiteral("path"), QStringLiteral("mods/") + name);
            entry.insert(QStringLiteral("enabled"), enabled);
            entry.insert(QStringLiteral("displayName"), name.endsWith(QStringLiteral(".disabled"))
                                                             ? name.left(name.size() - 9) : name);
            QVERIFY(QMetaObject::invokeMethod(pane, "toggle", Q_ARG(QVariant, QVariant(entry))));
        };

        // 1. 局部稳定键提示：禁用 demo.jar 后提示随语言切换重渲染，不重复执行禁用动作。
        toggleEntry(QStringLiteral("demo.jar"), true);
        QTRY_VERIFY(QFileInfo::exists(a.directory + "/mods/demo.jar.disabled"));
        QTRY_COMPARE(statusText(), QStringLiteral("已禁用 demo.jar"));
        QVERIFY2(i18nContext->setLanguage(QStringLiteral("en_US")), qPrintable(i18nContext->lastError()));
        QTRY_COMPARE(statusText(), QStringLiteral("Disabled demo.jar"));
        QVERIFY(!QFileInfo::exists(a.directory + "/mods/demo.jar"));
        QVERIFY(QFileInfo::exists(a.directory + "/mods/demo.jar.disabled"));

        // 2. 启停冲突只触发一次：切到英文后从同一稳定消息快照重渲染，不重跑动作。
        QVERIFY2(i18nContext->setLanguage(QStringLiteral("zh_CN")), qPrintable(i18nContext->lastError()));
        toggleEntry(QStringLiteral("clash.jar.disabled"), false);
        const QString clashZh = QStringLiteral("无法启用 clash.jar.disabled：已存在同名条目 clash.jar");
        const QString clashEn = QStringLiteral("Unable Enable clash.jar.disabled: Entry with the same name already exists clash.jar");
        QTRY_COMPARE(statusText(), clashZh);
        const QVariantMap clashSnapshot = fixture.files.errorMessage();
        const qint64 clashToken = clashSnapshot.value(QStringLiteral("token")).toLongLong();
        QVERIFY(clashToken > 0);
        QCOMPARE(clashSnapshot.value(QStringLiteral("text")).toString(), clashZh);
        QVERIFY2(i18nContext->setLanguage(QStringLiteral("en_US")), qPrintable(i18nContext->lastError()));
        QTRY_COMPARE(statusText(), clashEn);
        QCOMPARE(fixture.files.errorMessage().value(QStringLiteral("token")).toLongLong(), clashToken);
        QCOMPARE(fixture.files.lastError(), clashEn);
        QVERIFY(QFileInfo::exists(a.directory + "/mods/clash.jar.disabled"));
        QCOMPARE(readFile(a.directory + "/mods/clash.jar"), QByteArray("clash"));

        // 3. 错误快照在控制器清除当前错误（entries 成功刷新）后仍存在：可按当前语言重渲染。
        QVERIFY(fixture.files.entries(a.id, QStringLiteral("mods")).size() > 0);
        QVERIFY(fixture.files.errorMessage().isEmpty());
        QVERIFY(fixture.files.lastError().isEmpty());
        QCOMPARE(fixture.files.messageText(clashToken), clashEn);
        QTRY_COMPARE(statusText(), clashEn);
        QVERIFY2(i18nContext->setLanguage(QStringLiteral("zh_CN")), qPrintable(i18nContext->lastError()));
        QCOMPARE(fixture.files.messageText(clashToken), clashZh);
        QTRY_COMPARE(statusText(), clashZh);
        QVERIFY(fixture.files.errorMessage().isEmpty());

        // 4. 原始键样/%2 文件名只作为原始参数直通：不反向查表、不被二次占位符格式化。
        toggleEntry(QStringLiteral("imports.files.error.entry_missing.disabled"), false);
        const QString keyLikeZh = QStringLiteral("无法启用 imports.files.error.entry_missing.disabled：已存在同名条目 imports.files.error.entry_missing");
        QTRY_COMPARE(statusText(), keyLikeZh);
        QVERIFY2(!statusText().contains(QStringLiteral("文件或目录不存在")), "原始键样文件名不得被反向查表翻译");
        QVERIFY2(i18nContext->setLanguage(QStringLiteral("en_US")), qPrintable(i18nContext->lastError()));
        const QString keyLikeEn = QStringLiteral("Unable Enable imports.files.error.entry_missing.disabled: Entry with the same name already exists imports.files.error.entry_missing");
        QTRY_COMPARE(statusText(), keyLikeEn);
        QVERIFY2(!statusText().contains(QStringLiteral("File or directory does not exist")), "原始键样文件名不得被反向查表翻译");

        toggleEntry(QStringLiteral("%2.jar.disabled"), false);
        const QString percentEn = QStringLiteral("Unable Enable %2.jar.disabled: Entry with the same name already exists %2.jar");
        QTRY_COMPARE(statusText(), percentEn);
        QVERIFY2(i18nContext->setLanguage(QStringLiteral("zh_CN")), qPrintable(i18nContext->lastError()));
        const QString percentZh = QStringLiteral("无法启用 %2.jar.disabled：已存在同名条目 %2.jar");
        QTRY_COMPARE(statusText(), percentZh);
        QCOMPARE(readFile(a.directory + "/mods/%2.jar"), QByteArray("percent"));

        // 5. addPaths 失败后先 refresh() 清除 InstanceFiles.error，再显示保存的失败快照；
        // 切到英文仍从快照重渲染，且不重跑添加动作、不改列表/当前分区/文件内容。
        const QVariantList insideUrls{QUrl::fromLocalFile(a.directory + "/mods/clash.jar")};
        QVERIFY(QMetaObject::invokeMethod(pane, "addPaths", Q_ARG(QVariant, QVariant(insideUrls))));
        const QString insideZh = QStringLiteral("不能添加实例目录内的文件：clash.jar");
        const QString insideEn = QStringLiteral("Unable to add file in instance directory: clash.jar");
        QTRY_COMPARE(statusText(), insideZh);
        QVERIFY2(fixture.files.lastError().isEmpty(), qPrintable(fixture.files.lastError()));
        QVERIFY(fixture.files.errorMessage().isEmpty());
        QVERIFY2(i18nContext->setLanguage(QStringLiteral("en_US")), qPrintable(i18nContext->lastError()));
        QTRY_COMPARE(statusText(), insideEn);
        QVERIFY(fixture.files.lastError().isEmpty());
        QCOMPARE(win->property("currentSection").toString(), QStringLiteral("mods"));
        QVERIFY(visibleItem(win, QStringLiteral("instancePane-mods")));
        QCOMPARE(visibleItem(win, QStringLiteral("fileList"))->property("count").toInt(), initialCount);
        QVERIFY(findText(win->contentItem(), QStringLiteral("imports.files.error.entry_missing")));
        QCOMPARE(readFile(a.directory + "/mods/clash.jar"), QByteArray("clash"));
        fixture.assertNoWarnings();
    }

    // ---- 底部：启动、结束进程（二次确认）、启动失败诊断、另一实例运行、实例被删除、导出 LQJ 窗口清理 ----
    void launchStopFailureMissingAndExport()
    {
        QmlFixture fixture;
        auto a = fixture.base.makeInstance(QStringLiteral("Alpha"));
        auto b = fixture.base.makeInstance(QStringLiteral("Beta"));
        seedFake(fixture.fake, a);
        seedFake(fixture.fake, b);
        seedInstanceFiles(fixture.base, fixture.files, a);
        fixture.load(a.id);
        QVERIFY(fixture.win);
        QQuickWindow *win = fixture.win.data();
        QVERIFY(visibleItem(win, QStringLiteral("instanceLaunchButton"))->isEnabled());
        QVERIFY(!visibleItem(win, QStringLiteral("instanceStopButton"))->isEnabled());
        QCOMPARE(visibleItem(win, QStringLiteral("instanceLaunchButton"))->property("text").toString(), QStringLiteral("启动游戏"));
        QCOMPARE(visibleItem(win, QStringLiteral("instanceRunningBadge"))->property("text").toString(), QStringLiteral("未运行"));

        // 启动：按固定实例 id 调用 launchInstance，进入运行中状态。
        pressItem(visibleItem(win, QStringLiteral("instanceLaunchButton")));
        QTRY_COMPARE(fixture.fake.launchCount, 1);
        QTRY_COMPARE(fixture.fake.runningId, a.id);
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("instanceLaunchButton"))->isEnabled());
        QTRY_VERIFY(visibleItem(win, QStringLiteral("instanceStopButton"))->isEnabled());
        QTRY_COMPARE(visibleItem(win, QStringLiteral("instanceLaunchButton"))->property("text").toString(), QStringLiteral("游戏运行中"));
        QTRY_COMPARE(visibleItem(win, QStringLiteral("instanceRunningBadge"))->property("text").toString(), QStringLiteral("运行中"));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("instanceStatusLabel"))->property("text").toString().contains(QStringLiteral("游戏运行中")));

        // 结束进程：先确认；取消则进程保留，确认后按 id 结束。
        pressItem(visibleItem(win, QStringLiteral("instanceStopButton")));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("instanceStopConfirmButton")));
        pressItem(visibleItem(win, QStringLiteral("instanceStopCancelButton")));
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("instanceStopConfirmButton")));
        QTRY_VERIFY_WITH_TIMEOUT(!modalOverlayActive(win), 5000);
        QCOMPARE(fixture.fake.runningId, a.id);
        QCOMPARE(fixture.fake.stopCount, 0);
        pressItem(visibleItem(win, QStringLiteral("instanceStopButton")));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("instanceStopConfirmButton")));
        pressItem(visibleItem(win, QStringLiteral("instanceStopConfirmButton")));
        QTRY_VERIFY_WITH_TIMEOUT(!modalOverlayActive(win), 5000);
        QTRY_VERIFY(fixture.fake.runningId.isEmpty());
        QTRY_COMPARE(fixture.fake.stopCount, 1);
        QTRY_VERIFY(visibleItem(win, QStringLiteral("instanceLaunchButton"))->isEnabled());
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("instanceStopButton"))->isEnabled());
        QTRY_COMPARE(visibleItem(win, QStringLiteral("instanceRunningBadge"))->property("text").toString(), QStringLiteral("未运行"));

        // 启动失败：显示原因、建议与日志片段；可关闭提示。
        fixture.fake.failLaunch = true;
        pressItem(visibleItem(win, QStringLiteral("instanceLaunchButton")));
        QTRY_COMPARE(fixture.fake.launchCount, 2);
        QTRY_VERIFY(visibleItem(win, QStringLiteral("instanceFailureBox")));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("instanceFailureReason"))->property("text").toString().contains(QStringLiteral("缺少 Java 运行时")));
        QVERIFY(visibleItem(win, QStringLiteral("instanceFailureSuggestion"))->property("text").toString().contains(QStringLiteral("Java")));
        QVERIFY(visibleItem(win, QStringLiteral("instanceFailureExcerpt"))->property("text").toString().contains(QStringLiteral("Error")));
        pressItem(visibleItem(win, QStringLiteral("instanceFailureDismissButton")));
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("instanceFailureBox")));
        fixture.fake.failLaunch = false;

        // 另一个实例正在运行：本窗口的启动与结束都禁用，并说明原因，不误操作别的实例。
        fixture.fake.forceRunning(b.id);
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("instanceLaunchButton"))->isEnabled());
        QTRY_VERIFY(!visibleItem(win, QStringLiteral("instanceStopButton"))->isEnabled());
        QTRY_VERIFY(visibleItem(win, QStringLiteral("instanceStatusLabel"))->property("text").toString().contains(QStringLiteral("另一个实例")));
        QVERIFY(fixture.fake.stopInstance(b.id));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("instanceLaunchButton"))->isEnabled());

        // 启动失败后点「查看启动日志」：切到其他日志分区，读到真实的启动日志/崩溃报告。
        fixture.fake.failLaunch = true;
        pressItem(visibleItem(win, QStringLiteral("instanceLaunchButton")));
        QTRY_VERIFY(visibleItem(win, QStringLiteral("instanceFailureLogsButton")));
        pressItem(visibleItem(win, QStringLiteral("instanceFailureLogsButton")));
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(win, QStringLiteral("instancePane-otherLogs")), 5000);
        auto *otherPane = visibleItem(win, QStringLiteral("instancePane-otherLogs"));
        QVERIFY(otherPane);
        auto *otherCombo = visibleItem(win, QStringLiteral("logFileCombo"));
        QVERIFY(otherCombo);
        QTRY_COMPARE(otherCombo->property("count").toInt(), 3);
        auto *otherArea = visibleItem(win, QStringLiteral("logTextArea"));
        QVERIFY(otherArea);
        const QStringList otherTexts{QStringLiteral("crash report body\n"), QStringLiteral("launcher output\n"), QStringLiteral("old archived log\n")};
        QTRY_VERIFY(otherTexts.contains(otherArea->property("text").toString()));
        fixture.fake.failLaunch = false;

        // 导出 LQJ：按需创建 PackExportWindow（传入同一 instanceId）；再次点击不重复创建；
        // 导出窗口自行关闭后清理；实例窗口关闭时一并关闭导出窗口。
        auto findExport = [&]() -> QQuickWindow * {
            for (QWindow *window : QGuiApplication::topLevelWindows()) {
                auto *quick = qobject_cast<QQuickWindow *>(window);
                if (quick && quick->isVisible() && quick->objectName() == QStringLiteral("packExportWindow")
                    && quick->property("instanceId").toString() == a.id)
                    return quick;
            }
            return nullptr;
        };
        QVERIFY(!findExport());
        QVERIFY(fixture.files.entries(a.id, QStringLiteral("mods")).size() > 0);
        pressItem(visibleItem(win, QStringLiteral("instanceExportLqjButton")));
        QTRY_VERIFY(findExport());
        QQuickWindow *firstExport = findExport();
        QVERIFY(firstExport->title().contains(QStringLiteral("导出")));
        pressItem(visibleItem(win, QStringLiteral("instanceExportLqjButton")));
        QTest::qWait(120);
        QVERIFY(findExport() == firstExport);
        firstExport->close();
        QTRY_VERIFY(!findExport());
        QTest::qWait(120);
        pressItem(visibleItem(win, QStringLiteral("instanceExportLqjButton")));
        QTRY_VERIFY(findExport());
        QQuickWindow *secondExport = findExport();
        QVERIFY(secondExport != firstExport);

        // 实例在窗口打开期间被删除：仍固定于原 ID，不切换到其他实例，操作禁用并明确提示。
        fixture.fake.removeInstance(a.id);
        QTRY_VERIFY(visibleItem(win, QStringLiteral("instanceMissingLabel")));
        QCOMPARE(win->property("instanceId").toString(), a.id);
        QVERIFY(!visibleItem(win, QStringLiteral("instanceLaunchButton"))->isEnabled());
        QVERIFY(!visibleItem(win, QStringLiteral("instanceStopButton"))->isEnabled());
        QVERIFY(!findText(win->contentItem(), b.name));
        QVERIFY(!win->title().contains(b.name));
        QVERIFY(fixture.fake.data.contains(b.id));

        win->close();
        QTRY_VERIFY(!findExport());
        QTest::qWait(120);
        fixture.assertNoWarnings();
    }
};

QTEST_MAIN(InstanceFilesTests)
#include "tst_instancefiles.moc"
