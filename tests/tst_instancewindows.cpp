#include "appcontroller.h"
#include "catalog.h"
#include "checksettings.h"
#include "downloadcontroller.h"
#include "gamedirectorycontroller.h"
#include "importcontroller.h"
#include "instancefiles.h"
#include "instancescontroller.h"
#include "packcontroller.h"
#include "packfixture.h"
#include "settingscontroller.h"

#include <QDir>
#include <QFileInfo>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStandardPaths>

namespace {

QQuickItem *findText(QQuickItem *parent, const QString &text)
{
    if (!parent || !parent->isVisible()) return nullptr;
    if (parent->property("text").toString() == text && parent->width() > 0) return parent;
    for (auto *item : parent->childItems())
        if (auto *match = findText(item, text)) return match;
    return nullptr;
}

QQuickItem *findObject(QQuickItem *parent, const QString &objectName)
{
    if (!parent) return nullptr;
    if (parent->objectName() == objectName) return parent;
    for (auto *child : parent->childItems())
        if (auto *match = findObject(child, objectName)) return match;
    return nullptr;
}

QList<QQuickWindow *> visibleWindows()
{
    QList<QQuickWindow *> result;
    for (auto *window : QGuiApplication::topLevelWindows())
        if (window->isVisible() && qobject_cast<QQuickWindow *>(window)) result.append(qobject_cast<QQuickWindow *>(window));
    return result;
}

QQuickWindow *instanceWindow(const QString &id)
{
    for (auto *window : visibleWindows())
        if (window->property("instanceId").toString() == id) return window;
    return nullptr;
}

QQuickWindow *wizardWindow()
{
    for (auto *window : visibleWindows())
        if (window->objectName() == QLatin1String("newInstanceWindow")) return window;
    return nullptr;
}

// 点击前先固定窗口指针：列表刷新会重建行委托，不能在两次点击之间继续使用旧控件指针。
void press(QQuickItem *item, bool twice = false)
{
    QVERIFY2(item && item->isVisible(), "要点击的控件不存在或不可见");
    QVERIFY2(item->isEnabled(), "要点击的控件当前不可用");
    QQuickWindow *window = item->window();
    QVERIFY2(window, "控件不在窗口中");
    const auto pos = item->mapToScene(item->boundingRect().center()).toPoint();
    if (twice) QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, pos);
    else QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, pos);
}

// 从实例行里的名称找到同一行内的操作按钮（「管理」等），不依赖列表顺序。
QQuickItem *rowAction(QQuickItem *view, const QString &name, const QString &action)
{
    auto *label = findText(view, name);
    for (auto *item = label; item; item = item->parentItem())
        if (auto *button = findText(item, action)) return button;
    return nullptr;
}

struct TestEnv {
    LocalGame g;
    explicit TestEnv(const QString &name)
    {
        qputenv("XDG_DATA_HOME", g.temp.filePath("data").toUtf8());
        qputenv("XDG_CONFIG_HOME", g.temp.filePath("config").toUtf8());
        qputenv("XDG_CACHE_HOME", g.temp.filePath("cache").toUtf8());
        QCoreApplication::setApplicationName(name + "-" + QFileInfo(g.temp.path()).fileName());
    }
};

// 与 main.cpp 相同的上下文属性；不启动真实游戏和网络请求。
struct Harness : TestEnv {
    QStringList errors;
    AppController app;
    SettingsController settingsController;
    InstanceStore store;
    InstancesController instances;
    InstanceFiles files;
    GameDirectoryController directory;
    ImportController importer;
    DownloadController creator;
    PackController packsController;
    QQmlApplicationEngine engine;
    QQuickWindow *main = nullptr;

    explicit Harness(const QString &name)
        : TestEnv(name)
        , instances(InstancesControllerOptions{{}, {}, {}, {}, {}, false, false})
    {
        packsController.setSetup(g.setup);
        // 新建实例窗口打开时会读取版本清单；这里给一个立即失败的离线取数，测试不访问网络。
        CatalogSetup offline;
        offline.fetch = [](const QUrl &, QByteArray *, QString *error) {
            if (error) *error = QStringLiteral("离线测试不取版本清单");
            return false;
        };
        offline.cache = CatalogCache{g.temp.filePath("cache")};
        creator.setCatalogSetup(offline);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &warnings) {
            for (const auto &w : warnings) {
                if (w.url().scheme() == "qrc" || w.description().contains("ReferenceError")
                    || w.description().contains("TypeError")) errors.append(w.toString());
            }
        });
        auto *context = engine.rootContext();
        context->setContextProperty("needsOnboarding", false);
        context->setContextProperty("app", &app);
        context->setContextProperty("instances", &instances);
        context->setContextProperty("settings", &settingsController);
        context->setContextProperty("gameDirectory", &directory);
        context->setContextProperty("importer", &importer);
        context->setContextProperty("creator", &creator);
        context->setContextProperty("packs", &packsController);
        context->setContextProperty("instanceFiles", &files);
    }

    bool open()
    {
        engine.load(QUrl("qrc:/Main.qml"));
        if (engine.rootObjects().isEmpty()) return false;
        main = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        if (!main) return false;
        main->show();
        return QMetaObject::invokeMethod(main, "navigate", Q_ARG(QVariant, "instances"));
    }

    GameInstance createInstance(const QString &name)
    {
        store.load();
        InstanceRequest request;
        request.name = name;
        request.versionDirectory = g.version;
        request.javaExecutable = g.java;
        const auto item = store.create(request);
        if (item.isValid()) instances.refresh();
        return item;
    }

    bool noQmlErrors() const { return errors.isEmpty(); }
};

} // namespace

class WindowTests : public QObject {
    Q_OBJECT
private slots:
    // 有效检查设置：跟随全局时用全局值；关闭「使用全局设置」后实例本地值可以反向覆盖全局。
    void inheritsEachValidationIndependently()
    {
        LocalGame game;
        qputenv("XDG_DATA_HOME", game.temp.filePath("data").toUtf8());
        qputenv("XDG_CONFIG_HOME", game.temp.filePath("config").toUtf8());
        QCoreApplication::setApplicationName("instance-policy-" + QFileInfo(game.temp.path()).fileName());
        SettingsController global;
        QVERIFY(global.property("verifyGame").toBool());
        QVERIFY(global.property("verifyJava").toBool());
        QVERIFY(global.setProperty("verifyGame", false));
        // 全局：完整性验证关、Java 兼容性验证开；实例本地：验证开、Java 关。
        const auto fromGlobal = effectiveChecks(true, true, false);
        QVERIFY2(!fromGlobal.verifyGame && fromGlobal.verifyJava, "跟随全局时使用全局值");
        const auto overrideBoth = effectiveChecks(false, true, false);
        QVERIFY2(overrideBoth.verifyGame, "关闭使用全局设置后，实例本地开启应反向覆盖全局的关闭");
        QVERIFY2(!overrideBoth.verifyJava, "关闭使用全局设置后，实例本地关闭应覆盖全局的开启");
        SettingsController restored;
        QVERIFY(!restored.property("verifyGame").toBool());
        QVERIFY(restored.property("verifyJava").toBool());
        QVERIFY(restored.setProperty("verifyJava", false));
        const auto overrideJava = effectiveChecks(false, false, true);
        QVERIFY2(!overrideJava.verifyGame, "实例本地关闭应覆盖全局的开启");
        QVERIFY2(overrideJava.verifyJava, "实例本地开启应反向覆盖全局的关闭");
    }

    // 单选只改变当前选择：不启动游戏，也不打开任何新窗口。
    void singleClickOnlySelects()
    {
        Harness h("tst-instance-single");
        const auto a = h.createInstance("沙盒甲");
        const auto b = h.createInstance("沙盒乙");
        QVERIFY(a.isValid() && b.isValid());
        QVERIFY(h.open());
        QTRY_VERIFY_WITH_TIMEOUT(h.main->isVisible(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(findText(h.main->contentItem(), "添加实例"), 5000);
        auto *view = h.main->contentItem();
        QTRY_VERIFY_WITH_TIMEOUT(findText(view, a.name), 5000);
        QCOMPARE(visibleWindows().size(), 1);
        press(findText(view, a.name));
        QTRY_COMPARE(h.instances.currentInstanceId(), a.id);
        QVERIFY2(!h.instances.running(), "单选不应启动游戏");
        QCOMPARE(h.instances.launchCount(), 0);
        QCOMPARE(visibleWindows().size(), 1);
        QVERIFY(!instanceWindow(a.id));
        QVERIFY(!wizardWindow());
        press(findText(view, b.name));
        QTRY_COMPARE(h.instances.currentInstanceId(), b.id);
        QVERIFY2(!h.instances.running(), "单选另一实例不应启动游戏");
        QCOMPARE(h.instances.launchCount(), 0);
        QCOMPARE(visibleWindows().size(), 1);
        QVERIFY(!instanceWindow(b.id));
        QVERIFY2(h.noQmlErrors(), qPrintable(h.errors.join("\n")));
    }

    // 双击同一行打开该实例的独立管理窗口；不同实例各自一窗；再次双击唤回已有窗口。
    void doubleClickOpensIndependentWindows()
    {
        Harness h("tst-instance-windows");
        const auto a = h.createInstance("沙盒甲");
        const auto b = h.createInstance("沙盒乙");
        QVERIFY(a.isValid() && b.isValid());
        put(a.directory + "/logs/latest.log", "Alpha game log");
        put(a.directory + "/mods/demo.jar", "sample");
        QVERIFY(h.open());
        QTRY_VERIFY_WITH_TIMEOUT(h.main->isVisible(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(findText(h.main->contentItem(), "添加实例"), 5000);
        auto *view = h.main->contentItem();
        QTRY_VERIFY_WITH_TIMEOUT(findText(view, a.name), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(findText(view, b.name), 5000);
        press(findText(view, a.name));
        QTRY_COMPARE(h.instances.currentInstanceId(), a.id);
        QVERIFY(!instanceWindow(a.id));
        press(findText(view, a.name), true);
        QTRY_VERIFY_WITH_TIMEOUT(instanceWindow(a.id), 5000);
        auto *first = instanceWindow(a.id);
        QVERIFY(first);
        QCOMPARE(first->title(), QString("沙盒甲 - 实例管理"));
        QCOMPARE(visibleWindows().size(), 2);
        // 单选另一实例：选中它，但不会启动、不会新开窗口，也不影响已打开的管理窗口。
        press(findText(view, b.name));
        QTRY_COMPARE(h.instances.currentInstanceId(), b.id);
        QCOMPARE(visibleWindows().size(), 2);
        QVERIFY(instanceWindow(a.id) == first);
        QVERIFY(!instanceWindow(b.id));
        QVERIFY2(!h.instances.running(), "单选或双击管理窗口都不应启动游戏");
        QCOMPARE(h.instances.launchCount(), 0);
        press(findText(view, b.name), true);
        QTRY_VERIFY_WITH_TIMEOUT(instanceWindow(b.id), 5000);
        auto *second = instanceWindow(b.id);
        QVERIFY(second && second != first);
        QCOMPARE(second->title(), QString("沙盒乙 - 实例管理"));
        QCOMPARE(visibleWindows().size(), 3);
        // 同一实例再次双击：唤回已有窗口，不重复创建。
        press(findText(view, a.name), true);
        QTRY_COMPARE(instanceWindow(a.id), first);
        QCOMPARE(visibleWindows().size(), 3);
        QCOMPARE(h.instances.launchCount(), 0);
        // 每个分区都能加载，且始终只服务打开时的实例。
        const QList<QPair<QString, QString>> tabs = {
            {QStringLiteral("Minecraft 日志"), QStringLiteral("instancePane-logs")},
            {QStringLiteral("版本"), QStringLiteral("instancePane-version")},
            {QStringLiteral("Mod"), QStringLiteral("instancePane-mods")},
            {QStringLiteral("资源包"), QStringLiteral("instancePane-resourcepacks")},
            {QStringLiteral("光影包"), QStringLiteral("instancePane-shaderpacks")},
            {QStringLiteral("备注"), QStringLiteral("instancePane-notes")},
            {QStringLiteral("世界"), QStringLiteral("instancePane-worlds")},
            {QStringLiteral("服务器"), QStringLiteral("instancePane-servers")},
            {QStringLiteral("截图"), QStringLiteral("instancePane-screenshots")},
            {QStringLiteral("设置"), QStringLiteral("instancePane-settings")},
            {QStringLiteral("其他日志"), QStringLiteral("instancePane-otherLogs")},
        };
        for (const auto &tab : tabs) {
            auto *nav = findText(first->contentItem(), tab.first);
            QVERIFY2(nav, qPrintable(tab.first));
            press(nav);
            QTRY_VERIFY2_WITH_TIMEOUT(findObject(first->contentItem(), tab.second), qPrintable(tab.second), 5000);
        }
        // 两个管理窗口的标题/实例标识保持各自打开时的实例，不跟随主列表选择变化。
        QCOMPARE(first->property("instanceId").toString(), a.id);
        QCOMPARE(second->property("instanceId").toString(), b.id);
        QTRY_COMPARE(first->property("detailName").toString(), a.name);
        QTRY_COMPARE(second->property("detailName").toString(), b.name);
        // 关闭一个管理窗口不影响另一个，也不启动游戏。
        second->close();
        QTRY_VERIFY(!instanceWindow(b.id));
        QVERIFY(instanceWindow(a.id) == first);
        QCOMPARE(visibleWindows().size(), 2);
        // 新建实例是独立窗口：从主窗口「添加实例」打开，不替代管理窗口。
        press(findText(view, "添加实例"));
        QTRY_VERIFY_WITH_TIMEOUT(wizardWindow(), 5000);
        auto *wizard = wizardWindow();
        QVERIFY(wizard && wizard != first && wizard != h.main);
        QCOMPARE(visibleWindows().size(), 3);
        press(findText(view, "添加实例"));
        QTRY_COMPARE(wizardWindow(), wizard);
        QCOMPARE(visibleWindows().size(), 3);
        wizard->close();
        QTRY_VERIFY(!wizardWindow());
        QCOMPARE(visibleWindows().size(), 2);
        QVERIFY2(!h.instances.running(), "管理窗口的新建/关闭不应启动游戏");
        QCOMPARE(h.instances.launchCount(), 0);
        first->close();
        QTRY_VERIFY(!instanceWindow(a.id));
        QCOMPARE(visibleWindows().size(), 1);
        QVERIFY2(h.noQmlErrors(), qPrintable(h.errors.join("\n")));
    }

    // 在实例管理窗口的「设置」分区里，实例可以反向覆盖全局检查设置，且不改写全局。
    void instanceSettingsOverrideGlobal()
    {
        Harness h("tst-instance-settings");
        const auto a = h.createInstance("设置沙盒");
        QVERIFY(a.isValid());
        // 全局：完整性验证关、Java 兼容性验证开。
        QVERIFY(h.settingsController.setProperty("verifyGame", false));
        QVERIFY(h.settingsController.property("verifyJava").toBool());
        QVERIFY(h.open());
        QTRY_VERIFY_WITH_TIMEOUT(h.main->isVisible(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(findText(h.main->contentItem(), "添加实例"), 5000);
        auto *view = h.main->contentItem();
        QTRY_VERIFY_WITH_TIMEOUT(findText(view, a.name), 5000);
        press(findText(view, a.name));
        QTRY_COMPARE(h.instances.currentInstanceId(), a.id);
        press(rowAction(view, a.name, "管理"));
        QTRY_VERIFY_WITH_TIMEOUT(instanceWindow(a.id), 5000);
        auto *win = instanceWindow(a.id);
        auto *content = win->contentItem();
        press(findText(content, "设置"));
        QTRY_VERIFY_WITH_TIMEOUT(findText(content, "使用全局设置"), 5000);
        auto *useGlobal = findText(content, "使用全局设置");
        QVERIFY(useGlobal);
        QVERIFY2(useGlobal->property("checked").toBool(), "新实例默认使用全局设置");
        auto *gameCheck = findText(content, "验证游戏完整性");
        auto *javaCheck = findText(content, "Java 兼容性");
        QVERIFY2(gameCheck && javaCheck, "实例设置分区应列出两项启动前检查");
        QVERIFY2(!gameCheck->isEnabled(), "跟随全局时，验证游戏完整性由全局决定，不能单独修改");
        QVERIFY2(!javaCheck->isEnabled(), "跟随全局时，Java 兼容性由全局决定，不能单独修改");
        QVERIFY2(!gameCheck->property("checked").toBool(), "全局关闭完整性验证时，跟随全局应显示为关闭");
        // 关闭「使用全局设置」后，实例按自己的本地值生效：本地默认开启完整性验证，
        // 即使全局关闭也反向覆盖；Java 兼容性同样跟随本地值。
        press(useGlobal);
        QTRY_VERIFY(!h.instances.instanceDetails(a.id).value("useGlobalChecks").toBool());
        gameCheck = findText(content, "验证游戏完整性");
        javaCheck = findText(content, "Java 兼容性");
        QVERIFY2(gameCheck && gameCheck->isEnabled(), "关闭使用全局设置后，实例应能单独调整验证游戏完整性");
        QVERIFY2(javaCheck && javaCheck->isEnabled(), "关闭使用全局设置后，实例应能单独调整 Java 兼容性验证");
        QTRY_VERIFY2(gameCheck && gameCheck->property("checked").toBool(),
                     "实例本地默认开启应反向覆盖全局关闭（有效设置应为开启）");
        QVERIFY2(javaCheck && javaCheck->property("checked").toBool(), "关闭使用全局设置后 Java 兼容性按本地默认开启");
        // 实例本地关闭 Java 兼容性：覆盖全局的开启，且不改全局。
        press(javaCheck);
        QTRY_VERIFY(!h.instances.instanceDetails(a.id).value("verifyJava").toBool());
        QTRY_VERIFY2(findText(content, "Java 兼容性") && !findText(content, "Java 兼容性")->property("checked").toBool(),
                     "实例本地关闭后有效设置应为关闭");
        // 实例本地关闭再重新开启验证游戏完整性：两种状态都写入本实例，重开后反向覆盖全局关闭。
        press(findText(content, "验证游戏完整性"));
        QTRY_VERIFY(!h.instances.instanceDetails(a.id).value("verifyGame").toBool());
        QTRY_VERIFY2(findText(content, "验证游戏完整性") && !findText(content, "验证游戏完整性")->property("checked").toBool(),
                     "实例本地关闭后有效设置应为关闭");
        press(findText(content, "验证游戏完整性"));
        QTRY_VERIFY(h.instances.instanceDetails(a.id).value("verifyGame").toBool());
        QTRY_VERIFY2(findText(content, "验证游戏完整性") && findText(content, "验证游戏完整性")->property("checked").toBool(),
                     "实例本地开启后有效设置应为开启（反向覆盖全局关闭）");
        // 实例设置只写入本实例，全局设置文件保持原样。
        QVERIFY(!h.settingsController.property("verifyGame").toBool());
        QVERIFY(h.settingsController.property("verifyJava").toBool());
        SettingsController reloaded;
        QVERIFY2(!reloaded.property("verifyGame").toBool(), "实例设置改写了全局 verifyGame");
        QVERIFY2(reloaded.property("verifyJava").toBool(), "实例设置改写了全局 verifyJava");
        const auto details = h.instances.instanceDetails(a.id);
        QVERIFY(details.value("useGlobalChecks").isValid() && !details.value("useGlobalChecks").toBool());
        QVERIFY(details.value("verifyGame").toBool());
        QVERIFY(!details.value("verifyJava").toBool());
        const auto effective = effectiveChecks(false, true, false);
        QVERIFY2(effective.verifyGame, "有效设置：实例本地开启应反向覆盖全局关闭");
        QVERIFY2(!effective.verifyJava, "有效设置：实例本地关闭应覆盖全局开启");
        QVERIFY2(h.noQmlErrors(), qPrintable(h.errors.join("\n")));
        win->close();
    }
};

QTEST_MAIN(WindowTests)
#include "tst_instancewindows.moc"
