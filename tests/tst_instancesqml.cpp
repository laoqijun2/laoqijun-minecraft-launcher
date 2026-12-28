#include "importcontroller.h"
#include "instancescontroller.h"
#include "instances.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QRectF>
#include <QSignalSpy>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QTest>
#include <QWindow>

namespace {

void putFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("sample file could not be written");
}

QObject *findByName(QObject *root, const QString &name)
{
    if (!root) return nullptr;
    if (root->objectName() == name) return root;
    const auto children = root->children();
    for (QObject *child : children) {
        if (auto *found = findByName(child, name)) return found;
    }
    // Repeater 的委托在视觉上属于父项但不一定是父项的 QObject 子对象；同时遍历 childItems。
    if (auto *item = qobject_cast<QQuickItem *>(root)) {
        const auto visualChildren = item->childItems();
        for (QQuickItem *child : visualChildren) {
            if (auto *found = findByName(child, name)) return found;
        }
    }
    return nullptr;
}

bool isVisible(QObject *root, const QString &name)
{
    auto *item = qobject_cast<QQuickItem *>(findByName(root, name));
    return item && item->isVisible();
}

void click(QObject *button, const char *name)
{
    QVERIFY2(button, name);
    const bool invoked = QMetaObject::invokeMethod(button, "clicked");
    QVERIFY2(invoked, name);
}

// 真实鼠标单击/双击某个 QML 项中心（用于列表行 TapHandler 的选中与双击管理路径）。
bool pressNamed(QObject *root, const QString &name, bool twice = false)
{
    auto *window = qobject_cast<QWindow *>(root);
    auto *item = qobject_cast<QQuickItem *>(findByName(root, name));
    if (!window || !item || !item->isVisible())
        return false;
    if (!window->isVisible()) {
        window->show();
        QCoreApplication::processEvents();
    }
    QTest::qWait(20);
    const QPointF scene = item->mapToScene(QPointF(item->width() / 2.0, item->height() / 2.0));
    if (twice) {
        // 两次快速单击；列表选中会重建行委托，页面按同一实例的两次单击识别双击。
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, scene.toPoint());
        QTest::qWait(10);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, scene.toPoint());
    } else {
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, scene.toPoint());
    }
    QTest::qWait(40);
    return true;
}

// 可见且在窗口内有真实尺寸的控件；用于断言固定位置的按钮可以点到。
QQuickItem *visibleItem(QObject *root, const QString &name)
{
    auto *item = qobject_cast<QQuickItem *>(findByName(root, name));
    if (!item || !item->isVisible() || item->width() <= 0 || item->height() <= 0)
        return nullptr;
    return item;
}

QRectF sceneRect(QQuickItem *item)
{
    if (!item)
        return QRectF();
    return QRectF(item->mapToScene(QPointF(0, 0)), QSizeF(item->width(), item->height()));
}

QString rectDescription(const QRectF &rect)
{
    return QStringLiteral("x=%1 y=%2 w=%3 h=%4 right=%5 bottom=%6")
        .arg(rect.x(), 0, 'f', 1).arg(rect.y(), 0, 'f', 1)
        .arg(rect.width(), 0, 'f', 1).arg(rect.height(), 0, 'f', 1)
        .arg(rect.right(), 0, 'f', 1).arg(rect.bottom(), 0, 'f', 1);
}

bool insideWindow(const QRectF &rect, const QWindow *window)
{
    return rect.left() >= -0.5 && rect.top() >= -0.5
            && rect.right() <= window->width() + 0.5 && rect.bottom() <= window->height() + 0.5;
}

bool sameRect(const QRectF &a, const QRectF &b)
{
    return qAbs(a.x() - b.x()) < 0.5 && qAbs(a.y() - b.y()) < 0.5
            && qAbs(a.width() - b.width()) < 0.5 && qAbs(a.height() - b.height()) < 0.5;
}

// 假 AppController：只记录页面跳转请求（首页/实例页的导航按钮）。
class FakeApp : public QObject {
    Q_OBJECT
public:
    QString lastPage;
    Q_INVOKABLE void navigate(const QString &page)
    {
        lastPage = page;
        emit navigated(page);
    }
signals:
    void navigated(const QString &page);
};

// 最小真实本地游戏夹具：版本描述/客户端/依赖库/资源 + 可存档/模组/配置 + 假 Java。
class Fixture {
public:
    QTemporaryDir temp;
    QString game = temp.filePath("game");
    QString version = game + "/versions/1.20.1";
    QString java = temp.filePath("jdk") + "/bin/java";
    QString instancesFile = temp.filePath("instances.json");
    QString instancesRoot = temp.filePath("instances");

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
        putFile(game + "/mods/示例.jar", "mod");
        putFile(game + "/config/options.txt", "fov=90");
        putFile(temp.filePath("jdk") + "/release", "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\"" + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
        putFile(java, "#!/bin/sh\nexit 0\n");
        QFile::setPermissions(java, QFileDevice::ExeOwner | QFileDevice::ReadOwner);
    }

    void scriptJava(const QByteArray &body)
    {
        QFile::remove(java); // 先移除只读/可执行权限的旧文件，再写新脚本。
        putFile(java, "#!/bin/sh\n" + body);
        QFile::setPermissions(java, QFileDevice::ExeOwner | QFileDevice::ReadOwner);
    }
};

} // namespace

class InstancesQmlTests : public QObject {
    Q_OBJECT

private slots:
    // 首页：无检查区/手动检查按钮与路径输入；保留快速启动、身份、账号入口、游戏目录、失败诊断与整合包导入入口。
    void homeQuickLaunchFailureDiagnosticsAndImport()
    {
        Fixture fixture;
        InstancesController instances({fixture.instancesFile, fixture.instancesRoot, {}, fixture.java, {}, false, true});
        ImportController importer({fixture.instancesFile, fixture.instancesRoot, fixture.java, {}, false});
        FakeApp app;
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("instances", &instances);
        engine.rootContext()->setContextProperty("importer", &importer);
        engine.rootContext()->setContextProperty("app", &app);
        engine.load(QUrl::fromLocalFile(QFINDTESTDATA("instancesqml_harness.qml")));
        QVERIFY2(!engine.rootObjects().isEmpty(), "QML test harness failed to load");
        QObject *root = engine.rootObjects().first();
        root->setProperty("pageSource", QStringLiteral("qrc:/pages/HomePage.qml"));
        QTRY_VERIFY_WITH_TIMEOUT(findByName(root, "launchButton"), 5000);
        QObject *page = findByName(root, "page-home");
        QVERIFY(page);
        QCOMPARE(page->objectName(), QString("page-home"));

        auto *launch = findByName(page, "launchButton");
        QVERIFY(launch);
        // 手动检查区、检查按钮与相关路径/检查提示已移除。
        for (const char *removed : {"checkButton", "homeBadge", "gamePathField", "javaPathField", "browseGameButton",
                                    "browseJavaButton", "issuesToggleButton", "homeStatusText", "homeVersionInfo",
                                    "homeJavaInfo", "homeInstanceJava", "createInstanceButton", "newInstanceNameField"}) {
            QVERIFY2(!findByName(page, removed), removed);
        }
        // 空态：没有实例时快速启动不可用，显示添加实例/导入入口与身份。
        QVERIFY(!launch->property("enabled").toBool());
        QVERIFY(isVisible(page, "homeEmptyState"));
        QVERIFY(!isVisible(page, "homeInstanceCombo"));
        QVERIFY(isVisible(page, "homeIdentity"));
        QVERIFY(findByName(page, "homeIdentity")->property("text").toString().contains("离线玩家"));
        QVERIFY(findByName(page, "homeEmptyPackButton"));

        // 入口：添加实例、整合包导入（空态与快捷入口）、账号跳转。
        QSignalSpy newSpy(page, SIGNAL(newInstanceRequested()));
        QSignalSpy packSpy(page, SIGNAL(packImportRequested()));
        click(findByName(page, "homeAddInstanceButton"), "homeAddInstanceButton");
        QCOMPARE(newSpy.count(), 1);
        click(findByName(page, "openPackImportButton"), "openPackImportButton");
        QCOMPARE(packSpy.count(), 1);
        click(findByName(page, "homeEmptyPackButton"), "homeEmptyPackButton");
        QCOMPARE(packSpy.count(), 2);
        click(findByName(page, "openAccountsButton"), "openAccountsButton");
        QCOMPARE(app.lastPage, QString("accounts"));

        // 实例准备：检查通过后建立实例；首页显示实例下拉框，快速启动可用（启动时仍会自动核对）。
        instances.setGamePath(fixture.version);
        instances.setJavaPath(fixture.java);
        instances.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(instances.ready(), 5000);
        QVERIFY(instances.createInstance(QString("生存实例")));
        QTRY_VERIFY_WITH_TIMEOUT(instances.hasInstances(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(isVisible(page, "homeInstanceCombo"), 3000);
        QVERIFY(!isVisible(page, "homeEmptyState"));
        QTRY_VERIFY_WITH_TIMEOUT(launch->property("enabled").toBool(), 5000);
        QCOMPARE(launch->property("text").toString(), QString("启动游戏"));

        // 实例管理入口：主窗口未提供窗口管理时回退为信号（主窗口路径由 tst_qmlshell 覆盖）。
        QSignalSpy manageSpy(page, SIGNAL(instanceManageRequested(QString)));
        click(findByName(page, "homeManageInstanceButton"), "homeManageInstanceButton");
        QTRY_COMPARE_WITH_TIMEOUT(manageSpy.count(), 1, 3000);
        QCOMPARE(manageSpy.at(0).at(0).toString(), instances.currentInstanceId());

        // 本地导入对话框：无效来源不能导入，取消后卸载，重开时从控制器重新填充来源路径。
        click(findByName(page, "openImportButton"), "openImportButton");
        QObject *dialog = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((dialog = findByName(page, "importDialog")) != nullptr, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(), 3000);
        const qreal width = dialog->property("width").toReal();
        QVERIFY2(width >= 540 && width <= 680, qPrintable(QString::number(width)));
        importer.setSourcePath(fixture.temp.filePath("missing-source"));
        click(findByName(dialog, "importPreviewButton"), "importPreviewButton");
        QTRY_VERIFY_WITH_TIMEOUT(findByName(dialog, "importProblems")->property("text").toString().contains("无法读取来源"), 3000);
        QVERIFY(!findByName(dialog, "importStartButton")->property("enabled").toBool());
        importer.setSourcePath(fixture.game);
        click(findByName(dialog, "importPreviewButton"), "importPreviewButton");
        QTRY_VERIFY_WITH_TIMEOUT(findByName(dialog, "importSummary")->property("text").toString().contains("可复制"), 3000);
        QVERIFY(findByName(dialog, "importStartButton")->property("enabled").toBool());
        click(findByName(dialog, "importCancelButton"), "importCancelButton");
        QTRY_VERIFY_WITH_TIMEOUT(!findByName(page, "importDialog"), 3000);
        QVERIFY(!importer.previewReady());
        QVERIFY(importer.sourcePath().isEmpty());
        click(findByName(page, "openImportButton"), "openImportButton");
        QTRY_VERIFY_WITH_TIMEOUT((dialog = findByName(page, "importDialog")) != nullptr, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(), 3000);
        QCOMPARE(importer.sourcePath(), instances.currentInstanceVersionDirectory());
        click(findByName(dialog, "importCancelButton"), "importCancelButton");
        QTRY_VERIFY_WITH_TIMEOUT(!findByName(page, "importDialog"), 3000);

        // 缺客户端时直接点启动：不再需要手动检查；自动核对失败，显示原因、恢复建议与诊断。
        QVERIFY(QFile::remove(fixture.version + "/1.20.1.jar"));
        QString copied;
        instances.setClipboardHandler([&copied](const QString &text) { copied = text; });
        click(launch, "launchButton");
        QTRY_COMPARE_WITH_TIMEOUT(instances.launchState(), QString("failed"), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(isVisible(page, "launchFailureReason"), 3000);
        const QString reason = findByName(page, "launchFailureReason")->property("text").toString();
        QVERIFY2(reason.contains("1.20.1.jar"), qPrintable(reason));
        QVERIFY(isVisible(page, "launchSuggestion"));
        QVERIFY(findByName(page, "launchSuggestion")->property("text").toString().contains("恢复建议"));
        // 失败后仍可直接重试启动（修复文件后无需手动检查）。
        QVERIFY(launch->property("enabled").toBool());
        QCOMPARE(launch->property("text").toString(), QString("启动游戏"));

        // 诊断文本可折叠；复制诊断使用脱敏文本并给出状态。
        click(findByName(page, "copyLaunchDiagnosticsButton"), "copyLaunchDiagnosticsButton");
        QTRY_VERIFY_WITH_TIMEOUT(!copied.isEmpty(), 3000);
        QCOMPARE(copied, instances.diagnosticsText());
        QVERIFY2(copied.contains("1.20.1.jar"), qPrintable(copied));
        QVERIFY(copied.contains("原因") || copied.contains("缺少") || copied.contains("无法") || copied.contains("1.20.1.jar"));
        QTRY_VERIFY_WITH_TIMEOUT(findByName(page, "diagnosticsCopyStatus")->property("text").toString().contains("已复制"), 3000);
        click(findByName(page, "diagnosticsToggleButton"), "diagnosticsToggleButton");
        QTRY_VERIFY_WITH_TIMEOUT(isVisible(page, "diagnosticsText"), 3000);
        QCOMPARE(findByName(page, "diagnosticsText")->property("text").toString(), instances.diagnosticsText());

        // 补齐客户端后直接再次点启动：自动核对通过并进入运行；按钮切换为「停止游戏」，可停止。
        putFile(fixture.version + "/1.20.1.jar", "abc");
        fixture.scriptJava("printf 'Setting user: Steve\\n'\n"
                           "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                           "sleep 4\n");
        click(launch, "launchButton");
        QTRY_VERIFY_WITH_TIMEOUT(findByName(page, "launchButton")->property("text").toString() == QString("取消启动")
                                    || findByName(page, "launchButton")->property("text").toString() == QString("停止游戏"), 8000);
        QTRY_COMPARE_WITH_TIMEOUT(instances.launchState(), QString("running"), 8000);
        QTRY_COMPARE_WITH_TIMEOUT(findByName(page, "launchButton")->property("text").toString(), QString("停止游戏"), 3000);
        QVERIFY(findByName(page, "launchPhaseText")->property("text").toString().contains("游戏已启动"));
        QVERIFY(launch->property("enabled").toBool());
        click(findByName(page, "launchButton"), "launchButton");
        QTRY_COMPARE_WITH_TIMEOUT(instances.launchState(), QString("idle"), 8000);
        QTRY_COMPARE_WITH_TIMEOUT(findByName(page, "launchButton")->property("text").toString(), QString("启动游戏"), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(findByName(page, "launchButton")->property("enabled").toBool(), 5000);
    }

    // 实例页：真实列表（图标/分组/版本）、顶部添加与导入、单击选中、双击管理、右下角启动、
    // 打开目录/删除/本地导入；启动调用 launchInstance(id) 且不依赖手动检查。
    void instancesPageListsLaunchesManagesAndImports()
    {
        Fixture fixture;
        InstancesController instances({fixture.instancesFile, fixture.instancesRoot, {}, fixture.java, {}, false, true});
        ImportController importer({fixture.instancesFile, fixture.instancesRoot, fixture.java, {}, false});
        importer.setOnImported([&instances](const QString &id) { instances.onInstanceImported(id); });
        FakeApp app;
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("instances", &instances);
        engine.rootContext()->setContextProperty("importer", &importer);
        engine.rootContext()->setContextProperty("app", &app);
        engine.load(QUrl::fromLocalFile(QFINDTESTDATA("instancesqml_harness.qml")));
        QVERIFY2(!engine.rootObjects().isEmpty(), "QML test harness failed to load");
        QObject *root = engine.rootObjects().first();
        root->setProperty("pageSource", QStringLiteral("qrc:/pages/InstancesPage.qml"));
        QTRY_VERIFY_WITH_TIMEOUT(findByName(root, "page-instances"), 5000);
        QObject *page = findByName(root, "page-instances");
        QVERIFY(page);
        QCOMPARE(page->objectName(), QString("page-instances"));

        // 旧的页内检查/新建表单已移除；列表为空时的空态引导。
        for (const char *removed : {"checkButton", "newInstanceNameField", "createInstanceButton", "createInstanceHint",
                                    "selectInstanceButton", "currentInstanceTitle", "instancesCurrentJava"}) {
            QVERIFY2(!findByName(page, removed), removed);
        }
        QVERIFY(isVisible(page, "emptyAddInstanceButton"));
        QVERIFY(isVisible(page, "emptyDownloadButton"));
        QVERIFY(isVisible(page, "emptyImportButton"));
        QCOMPARE(findByName(page, "instancesList")->property("count").toInt(), 0);
        QVERIFY(!findByName(page, "launchInstanceButton")->property("enabled").toBool());
        QVERIFY(!findByName(page, "deleteInstanceButton")->property("enabled").toBool());

        // 顶部「添加实例」与空态按钮：主窗口未提供窗口管理时回退为信号；下载入口跳转下载页。
        QSignalSpy newSpy(page, SIGNAL(newInstanceRequested()));
        QSignalSpy manageSpy(page, SIGNAL(instanceManageRequested(QString)));
        click(findByName(page, "addInstanceButton"), "addInstanceButton");
        click(findByName(page, "emptyAddInstanceButton"), "emptyAddInstanceButton");
        QCOMPARE(newSpy.count(), 2);
        click(findByName(page, "emptyDownloadButton"), "emptyDownloadButton");
        QCOMPARE(app.lastPage, QString("download"));

        // 空态导入本地游戏：对话框打开后取消并卸载。
        click(findByName(page, "emptyImportButton"), "emptyImportButton");
        QObject *dialog = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((dialog = findByName(page, "importDialog")) != nullptr, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(), 3000);
        click(findByName(dialog, "importCancelButton"), "importCancelButton");
        QTRY_VERIFY_WITH_TIMEOUT(!findByName(page, "importDialog"), 3000);

        // 建立两个实例：列表显示名称、版本；未分组时分组标签隐藏，默认图标。
        instances.setGamePath(fixture.version);
        instances.setJavaPath(fixture.java);
        instances.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(instances.ready(), 5000);
        QVERIFY(instances.createInstance(QString("生存实例")));
        QTRY_VERIFY_WITH_TIMEOUT(instances.instanceCount() == 1, 3000);
        const QString firstId = instances.currentInstanceId();
        QVERIFY(!firstId.isEmpty());
        QVERIFY(instances.createInstance(QString("第二实例")));
        QTRY_VERIFY_WITH_TIMEOUT(instances.instanceCount() == 2, 3000);
        const QString secondId = instances.currentInstanceId();
        QVERIFY(!secondId.isEmpty());
        QVERIFY(secondId != firstId);
        QCOMPARE(instances.currentInstanceName(), QString("第二实例"));
        QTRY_COMPARE_WITH_TIMEOUT(findByName(page, "instancesList")->property("count").toInt(), 2, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(findByName(page, "instanceName_" + firstId), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(findByName(page, "instanceName_" + secondId), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(findByName(page, "instanceVersion_" + firstId)->property("text").toString().contains("Minecraft 1.20.1"), 3000);
        QVERIFY(!isVisible(page, "instanceGroup_" + firstId));
        QTRY_COMPARE_WITH_TIMEOUT(findByName(page, "instanceIcon_" + firstId)->property("source").toString(), QString("applications-games"), 3000);
        QVERIFY(!isVisible(page, "emptyAddInstanceButton"));

        // 更新分组/图标后列表即时显示。
        QVERIFY(instances.updateInstance(firstId, QVariantMap{{QStringLiteral("group"), QStringLiteral("生存")},
                                                              {QStringLiteral("icon"), QStringLiteral("starred")}}));
        QTRY_VERIFY_WITH_TIMEOUT(isVisible(page, "instanceGroup_" + firstId), 3000);
        QCOMPARE(findByName(page, "instanceGroupText_" + firstId)->property("text").toString(), QString("生存"));
        QTRY_COMPARE_WITH_TIMEOUT(findByName(page, "instanceIcon_" + firstId)->property("source").toString(), QString("starred"), 3000);

        // 单击选中（不启动）；双击只打开实例管理（回退信号），不触发启动。
        QVERIFY(pressNamed(root, "instanceName_" + firstId, false));
        QTRY_COMPARE_WITH_TIMEOUT(instances.currentInstanceId(), firstId, 3000);
        QVERIFY(findByName(page, "launchInstanceButton")->property("enabled").toBool());
        QVERIFY(pressNamed(root, "instanceName_" + firstId, true));
        QTRY_VERIFY_WITH_TIMEOUT(manageSpy.count() >= 1, 3000);
        QCOMPARE(manageSpy.last().at(0).toString(), firstId);
        QCOMPARE(instances.launchCount(), 0);
        QCOMPARE(instances.launchState(), QString("idle"));
        // 行内「管理」按钮同样打开实例管理。
        click(findByName(page, "instanceManageButton_" + firstId), "instanceManageButton");
        QTRY_COMPARE_WITH_TIMEOUT(manageSpy.count(), 2, 3000);
        QCOMPARE(manageSpy.last().at(0).toString(), firstId);

        // 右下角启动：调用 launchInstance(id)（自动核对），运行中显示运行标记，再次点击按 id 停止。
        fixture.scriptJava("printf 'Setting user: Steve\\n'\n"
                           "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                           "sleep 4\n");
        click(findByName(page, "launchInstanceButton"), "launchInstanceButton");
        QTRY_COMPARE_WITH_TIMEOUT(instances.launchState(), QString("running"), 8000);
        QCOMPARE(instances.launchCount(), 1);
        QCOMPARE(instances.runningInstanceId(), firstId);
        QTRY_VERIFY_WITH_TIMEOUT(isVisible(page, "instanceRunning_" + firstId), 3000);
        QTRY_COMPARE_WITH_TIMEOUT(findByName(page, "launchInstanceButton")->property("text").toString(), QString("停止游戏"), 3000);
        click(findByName(page, "launchInstanceButton"), "launchInstanceButton");
        QTRY_COMPARE_WITH_TIMEOUT(instances.launchState(), QString("idle"), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(instances.runningInstanceId().isEmpty(), 3000);
        QTRY_COMPARE_WITH_TIMEOUT(findByName(page, "launchInstanceButton")->property("text").toString(), QString("启动游戏"), 3000);

        // 缺客户端时启动：自动核对失败，页内显示失败原因与恢复建议；不依赖手动检查。
        QVERIFY(QFile::remove(fixture.version + "/1.20.1.jar"));
        click(findByName(page, "launchInstanceButton"), "launchInstanceButton");
        QTRY_COMPARE_WITH_TIMEOUT(instances.launchState(), QString("failed"), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(isVisible(page, "instancesLaunchStatus"), 3000);
        const QString launchStatus = findByName(page, "instancesLaunchStatus")->property("text").toString();
        QVERIFY2(launchStatus.contains("启动失败"), qPrintable(launchStatus));
        QVERIFY2(launchStatus.contains("1.20.1.jar"), qPrintable(launchStatus));
        QVERIFY(findByName(page, "instancesLaunchStatus")->property("text").toString().contains("恢复建议"));
        QVERIFY(findByName(page, "launchInstanceButton")->property("enabled").toBool());
        putFile(fixture.version + "/1.20.1.jar", "abc");

        // 打开目录：控制器按 id 打开选中实例（fixture 不需要桌面会话，仅验证调用不报错）。
        click(findByName(page, "openFolderButton"), "openFolderButton");

        // 删除：先取消（实例保留），再确认（实例删除、目录清理、选中项切换）。
        const QString firstDirectory = instances.currentInstanceDirectory();
        click(findByName(page, "deleteInstanceButton"), "deleteInstanceButton");
        QObject *deleteDialog = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((deleteDialog = findByName(page, "deleteInstanceDialog")) != nullptr, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(deleteDialog->property("visible").toBool(), 3000);
        QVERIFY(findByName(deleteDialog, "deleteDialogText")->property("text").toString().contains("生存实例"));
        click(findByName(deleteDialog, "cancelDeleteButton"), "cancelDeleteButton");
        QTRY_VERIFY_WITH_TIMEOUT(!deleteDialog->property("visible").toBool(), 3000);
        QCOMPARE(instances.instanceCount(), 2);
        QVERIFY(QFileInfo::exists(firstDirectory));
        click(findByName(page, "deleteInstanceButton"), "deleteInstanceButton");
        QTRY_VERIFY_WITH_TIMEOUT(deleteDialog->property("visible").toBool(), 3000);
        click(findByName(deleteDialog, "confirmDeleteButton"), "confirmDeleteButton");
        QTRY_COMPARE_WITH_TIMEOUT(instances.instanceCount(), 1, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!deleteDialog->property("visible").toBool(), 3000);
        QVERIFY(!QFileInfo::exists(firstDirectory));
        // 删除当前选中实例后不擅自改选其他实例：选中为空、启动不可用；其余实例仍在列表。
        QTRY_VERIFY_WITH_TIMEOUT(instances.currentInstanceId().isEmpty(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!findByName(page, "instanceName_" + firstId), 3000);
        QVERIFY(findByName(page, "instanceName_" + secondId));
        QTRY_VERIFY_WITH_TIMEOUT(!findByName(page, "launchInstanceButton")->property("enabled").toBool(), 3000);

        // 顶部「导入」：本地游戏目录导入完成后自动刷新并选中新实例。
        click(findByName(page, "importButton"), "importButton");
        QTRY_VERIFY_WITH_TIMEOUT((dialog = findByName(page, "importDialog")) != nullptr, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(), 3000);
        importer.setTargetName("导入实例");
        importer.setSourcePath(fixture.game);
        click(findByName(dialog, "importPreviewButton"), "importPreviewButton");
        QTRY_VERIFY_WITH_TIMEOUT(findByName(dialog, "importSummary")->property("text").toString().contains("可复制"), 3000);
        QVERIFY(findByName(dialog, "importStartButton")->property("enabled").toBool());
        click(findByName(dialog, "importStartButton"), "importStartButton");
        QTRY_VERIFY_WITH_TIMEOUT(importer.imported(), 15000);
        QTRY_COMPARE_WITH_TIMEOUT(instances.currentInstanceId(), importer.importedInstanceId(), 5000);
        QCOMPARE(instances.currentInstanceName(), QString("导入实例"));
        QTRY_VERIFY_WITH_TIMEOUT(instances.instanceCount() == 2, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(findByName(dialog, "importStatusText")->property("text").toString().contains("已导入实例"), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(findByName(dialog, "importCancelButton")->property("text").toString(), QString("完成"), 3000);
        QVERIFY(QFileInfo::exists(instances.currentInstanceDirectory() + "/saves/world/level.dat"));
        // 关闭导入对话框后控制器会 reset() 清空最近导入结果，先记下新实例 ID 再做列表断言。
        const QString importedId = importer.importedInstanceId();
        QVERIFY(!importedId.isEmpty());
        click(findByName(dialog, "importCancelButton"), "importCancelButton");
        QTRY_VERIFY_WITH_TIMEOUT(!findByName(page, "importDialog"), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(findByName(page, "instanceName_" + importedId) != nullptr, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(isVisible(page, "instanceName_" + importedId), 3000);
    }

    // 实例很多（22 个）时：顶部「添加实例」与右下角「启动游戏」固定在页面两端，只有中间列表滚动；
    // 滚到首、尾两端后用真实鼠标点击添加与启动都生效，且按钮几何位置不随滚动变化。
    void instancesPageAnchorsStayClickableWithManyInstances()
    {
        Fixture fixture;
        fixture.scriptJava("printf 'Setting user: Steve\\n'\n"
                           "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                           "sleep 30\n");
        InstancesController instances({fixture.instancesFile, fixture.instancesRoot, {}, fixture.java, {}, false, true});
        ImportController importer({fixture.instancesFile, fixture.instancesRoot, fixture.java, {}, false});
        FakeApp app;
        QQmlApplicationEngine engine;
        QStringList qmlWarnings;
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [&qmlWarnings](const QList<QQmlError> &warnings) {
            for (const auto &warning : warnings)
                qmlWarnings.append(warning.toString());
        });
        engine.rootContext()->setContextProperty("instances", &instances);
        engine.rootContext()->setContextProperty("importer", &importer);
        engine.rootContext()->setContextProperty("app", &app);
        engine.load(QUrl::fromLocalFile(QFINDTESTDATA("instancesqml_harness.qml")));
        QVERIFY2(engine.rootObjects().size() > 0, "QML test harness failed to load");
        QObject *root = engine.rootObjects().first();
        auto *window = qobject_cast<QWindow *>(root);
        QVERIFY(window);
        root->setProperty("pageSource", QStringLiteral("qrc:/pages/InstancesPage.qml"));
        QTRY_VERIFY_WITH_TIMEOUT(findByName(root, "page-instances"), 5000);
        QObject *page = findByName(root, "page-instances");
        QVERIFY(page);

        instances.setGamePath(fixture.version);
        instances.setJavaPath(fixture.java);
        instances.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(instances.ready(), 5000);
        QStringList ids;
        for (int i = 0; i < 22; ++i) {
            QVERIFY2(instances.createInstance(QStringLiteral("滚动实例%1").arg(i, 2, 10, QLatin1Char('0'))), "创建实例失败");
            ids.append(instances.currentInstanceId());
        }
        QCOMPARE(ids.size(), 22);
        QTRY_COMPARE_WITH_TIMEOUT(instances.instanceCount(), 22, 5000);
        QObject *listObject = findByName(page, "instancesList");
        QVERIFY(listObject);
        auto *list = qobject_cast<QQuickItem *>(listObject);
        QVERIFY(list);
        QTRY_COMPARE_WITH_TIMEOUT(listObject->property("count").toInt(), 22, 5000);
        QVERIFY2(list->property("clip").toBool(), "实例列表必须开启 clip");
        // 列表是虚拟化 ListView：只有视口附近的委托存在，未滚动时末尾实例不应全部常驻。
        const QString firstId = ids.first();
        const QString lastId = ids.last();
        QVERIFY(firstId.length() > 0 && lastId.length() > 0 && firstId != lastId);
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(root, "instanceName_" + firstId) != nullptr, 3000);

        QQuickItem *addHomeItem = visibleItem(root, "addInstanceButton");
        QQuickItem *launchHomeItem = visibleItem(root, "launchInstanceButton");
        QVERIFY2(addHomeItem, "顶部「添加实例」应始终可见");
        QVERIFY2(launchHomeItem, "右下角「启动游戏」应始终可见");
        const QRectF addHome = sceneRect(addHomeItem);
        const QRectF launchHome = sceneRect(launchHomeItem);
        QVERIFY2(insideWindow(addHome, window), qPrintable(QStringLiteral("添加实例应在窗口内 ") + rectDescription(addHome)));
        QVERIFY2(insideWindow(launchHome, window), qPrintable(QStringLiteral("启动按钮应在窗口内 ") + rectDescription(launchHome)));
        QVERIFY2(addHome.top() < 100 && addHome.bottom() < window->height() / 3.0,
                 qPrintable(QStringLiteral("添加实例应固定在顶部 ") + rectDescription(addHome)));
        QVERIFY2(launchHome.right() >= window->width() - 72 && launchHome.bottom() >= window->height() - 72,
                 qPrintable(QStringLiteral("启动按钮应固定在右下角 ") + rectDescription(launchHome)));
        QVERIFY2(launchHome.x() > window->width() / 2.0 && launchHome.y() > window->height() * 0.6,
                 qPrintable(QStringLiteral("启动按钮应位于右下象限 ") + rectDescription(launchHome)));
        const auto verifyFixedChrome = [&](const char *where) {
            QQuickItem *add = visibleItem(root, "addInstanceButton");
            QQuickItem *launch = visibleItem(root, "launchInstanceButton");
            QVERIFY2(add && launch, where);
            const QRectF addNow = sceneRect(add);
            const QRectF launchNow = sceneRect(launch);
            QVERIFY2(sameRect(addNow, addHome), qPrintable(QStringLiteral("%1：添加实例位置随滚动变化 %2 -> %3")
                     .arg(QString::fromUtf8(where), rectDescription(addHome), rectDescription(addNow))));
            QVERIFY2(sameRect(launchNow, launchHome), qPrintable(QStringLiteral("%1：启动按钮位置随滚动变化 %2 -> %3")
                     .arg(QString::fromUtf8(where), rectDescription(launchHome), rectDescription(launchNow))));
            QVERIFY2(insideWindow(addNow, window), qPrintable(QStringLiteral("%1：添加实例滚出窗口 %2")
                     .arg(QString::fromUtf8(where), rectDescription(addNow))));
            QVERIFY2(insideWindow(launchNow, window), qPrintable(QStringLiteral("%1：启动按钮滚出窗口 %2")
                     .arg(QString::fromUtf8(where), rectDescription(launchNow))));
        };
        const QRectF listHome = sceneRect(list);
        QVERIFY2(insideWindow(listHome, window), qPrintable(QStringLiteral("实例列表应在窗口内 ") + rectDescription(listHome)));
        QVERIFY2(listHome.top() > addHome.bottom(), qPrintable(QStringLiteral("列表应在顶部操作下方 ") + rectDescription(listHome) + QStringLiteral(" / ") + rectDescription(addHome)));
        QVERIFY2(listHome.bottom() < launchHome.top(), qPrintable(QStringLiteral("列表应在底部操作上方 ") + rectDescription(listHome) + QStringLiteral(" / ") + rectDescription(launchHome)));

        // 顶部：真实鼠标点「添加实例」走新建入口，不触发任何启动。
        QSignalSpy newSpy(page, SIGNAL(newInstanceRequested()));
        QVERIFY(pressNamed(root, "addInstanceButton", false));
        QTRY_COMPARE_WITH_TIMEOUT(newSpy.count(), 1, 3000);
        QCOMPARE(instances.launchCount(), 0);
        // 顶部：先单击选中首个实例，再真实鼠标点右下角启动；再点停止。
        QVERIFY(pressNamed(root, "instanceName_" + firstId, false));
        QTRY_COMPARE_WITH_TIMEOUT(instances.currentInstanceId(), firstId, 3000);
        QVERIFY(visibleItem(root, "launchInstanceButton")->property("enabled").toBool());
        verifyFixedChrome("顶部");
        QVERIFY(pressNamed(root, "launchInstanceButton", false));
        QTRY_COMPARE_WITH_TIMEOUT(instances.launchState(), QString("running"), 8000);
        QCOMPARE(instances.launchCount(), 1);
        QCOMPARE(instances.runningInstanceId(), firstId);
        QVERIFY(pressNamed(root, "launchInstanceButton", false));
        QTRY_COMPARE_WITH_TIMEOUT(instances.launchState(), QString("idle"), 8000);

        // 滚到底部：只有中间列表滚动，顶部与底部固定操作保持在原位且可点。
        const qreal maxY = list->property("contentHeight").toReal() - list->height();
        QVERIFY2(maxY > 100, qPrintable(QStringLiteral("22 个实例应超出一屏，contentHeight=%1 height=%2")
                                        .arg(list->property("contentHeight").toReal()).arg(list->height())));
        list->setProperty("contentY", maxY);
        QTRY_VERIFY_WITH_TIMEOUT(list->property("atYEnd").toBool(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(root, "instanceName_" + lastId) != nullptr, 3000);
        QVERIFY2(list->property("contentY").toReal() > 100, qPrintable(QStringLiteral("列表应已滚动 contentY=%1")
                                                                      .arg(list->property("contentY").toReal())));
        const QRectF listAtBottom = sceneRect(list);
        QQuickItem *firstLabel = visibleItem(root, "instanceName_" + firstId);
        QVERIFY2(!firstLabel || sceneRect(firstLabel).bottom() <= listAtBottom.top() + 0.5,
                 "滚到底部后首个实例行应已离开列表视口");
        const QRectF lastLabelRect = sceneRect(visibleItem(root, "instanceName_" + lastId));
        QVERIFY2(lastLabelRect.top() >= listAtBottom.top() - 0.5 && lastLabelRect.bottom() <= listAtBottom.bottom() + 0.5,
                 qPrintable(QStringLiteral("末尾实例应在列表视口内 ") + rectDescription(lastLabelRect) + QStringLiteral(" / ") + rectDescription(listAtBottom)));
        verifyFixedChrome("底部");
        QVERIFY(pressNamed(root, "addInstanceButton", false));
        QTRY_COMPARE_WITH_TIMEOUT(newSpy.count(), 2, 3000);
        // 底部：单击选中末尾实例，再真实鼠标点右下角启动；再点停止。
        QVERIFY(pressNamed(root, "instanceName_" + lastId, false));
        QTRY_COMPARE_WITH_TIMEOUT(instances.currentInstanceId(), lastId, 3000);
        QVERIFY(visibleItem(root, "launchInstanceButton")->property("enabled").toBool());
        QVERIFY(pressNamed(root, "launchInstanceButton", false));
        QTRY_COMPARE_WITH_TIMEOUT(instances.launchState(), QString("running"), 8000);
        QCOMPARE(instances.launchCount(), 2);
        QCOMPARE(instances.runningInstanceId(), lastId);
        QVERIFY(pressNamed(root, "launchInstanceButton", false));
        QTRY_COMPARE_WITH_TIMEOUT(instances.launchState(), QString("idle"), 8000);
        // 回到顶部：按钮仍固定在原位。
        list->setProperty("contentY", 0);
        QTRY_VERIFY_WITH_TIMEOUT(list->property("atYBeginning").toBool(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(root, "instanceName_" + firstId) != nullptr, 3000);
        verifyFixedChrome("回到顶部");
        QVERIFY2(qmlWarnings.size() == 0, qPrintable(qmlWarnings.join("\n")));
        QCOMPARE(instances.launchCount(), 2);
    }

    // 只有一个实例时：列表不滚动，顶部添加在顶部，启动按钮仍固定在右下角，而不是紧跟在实例行后面。
    void instancesPageSingleInstancePinsLaunchBottomRight()
    {
        Fixture fixture;
        fixture.scriptJava("printf 'Setting user: Steve\\n'\n"
                           "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                           "sleep 30\n");
        InstancesController instances({fixture.instancesFile, fixture.instancesRoot, {}, fixture.java, {}, false, true});
        ImportController importer({fixture.instancesFile, fixture.instancesRoot, fixture.java, {}, false});
        FakeApp app;
        QQmlApplicationEngine engine;
        QStringList qmlWarnings;
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [&qmlWarnings](const QList<QQmlError> &warnings) {
            for (const auto &warning : warnings)
                qmlWarnings.append(warning.toString());
        });
        engine.rootContext()->setContextProperty("instances", &instances);
        engine.rootContext()->setContextProperty("importer", &importer);
        engine.rootContext()->setContextProperty("app", &app);
        engine.load(QUrl::fromLocalFile(QFINDTESTDATA("instancesqml_harness.qml")));
        QVERIFY2(engine.rootObjects().size() > 0, "QML test harness failed to load");
        QObject *root = engine.rootObjects().first();
        auto *window = qobject_cast<QWindow *>(root);
        QVERIFY(window);
        root->setProperty("pageSource", QStringLiteral("qrc:/pages/InstancesPage.qml"));
        QTRY_VERIFY_WITH_TIMEOUT(findByName(root, "page-instances"), 5000);
        QObject *page = findByName(root, "page-instances");
        QVERIFY(page);

        instances.setGamePath(fixture.version);
        instances.setJavaPath(fixture.java);
        instances.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(instances.ready(), 5000);
        QVERIFY(instances.createInstance(QString("唯一实例")));
        QTRY_COMPARE_WITH_TIMEOUT(instances.instanceCount(), 1, 3000);
        const QString id = instances.currentInstanceId();
        QVERIFY(id.length() > 0);
        QObject *listObject = findByName(page, "instancesList");
        QVERIFY(listObject);
        auto *list = qobject_cast<QQuickItem *>(listObject);
        QVERIFY(list);
        QTRY_COMPARE_WITH_TIMEOUT(listObject->property("count").toInt(), 1, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(visibleItem(root, "instanceName_" + id) != nullptr, 3000);
        QQuickItem *addButton = visibleItem(root, "addInstanceButton");
        QQuickItem *launchButton = visibleItem(root, "launchInstanceButton");
        QQuickItem *nameLabel = visibleItem(root, "instanceName_" + id);
        QVERIFY2(addButton, "顶部「添加实例」应可见");
        QVERIFY2(launchButton, "右下角「启动游戏」应可见");
        QVERIFY2(nameLabel, "唯一实例行应可见");
        const QRectF addRect = sceneRect(addButton);
        const QRectF launchRect = sceneRect(launchButton);
        const QRectF rowRect = sceneRect(nameLabel);
        const QRectF listRect = sceneRect(list);
        QVERIFY2(insideWindow(addRect, window), qPrintable(QStringLiteral("添加实例应在窗口内 ") + rectDescription(addRect)));
        QVERIFY2(insideWindow(launchRect, window), qPrintable(QStringLiteral("启动按钮应在窗口内 ") + rectDescription(launchRect)));
        QVERIFY2(insideWindow(listRect, window), qPrintable(QStringLiteral("实例列表应在窗口内 ") + rectDescription(listRect)));
        QVERIFY2(addRect.top() < 100 && addRect.bottom() < window->height() / 3.0,
                 qPrintable(QStringLiteral("添加实例应固定在顶部 ") + rectDescription(addRect)));
        QVERIFY2(launchRect.right() >= window->width() - 72,
                 qPrintable(QStringLiteral("启动按钮应贴近页面右边缘 ") + rectDescription(launchRect)));
        QVERIFY2(launchRect.bottom() >= window->height() - 72,
                 qPrintable(QStringLiteral("启动按钮应贴近页面底边缘 ") + rectDescription(launchRect)));
        QVERIFY2(launchRect.x() > window->width() / 2.0 && launchRect.y() > window->height() * 0.6,
                 qPrintable(QStringLiteral("单实例时启动按钮应仍在右下角 ") + rectDescription(launchRect)));
        QVERIFY2(rowRect.top() >= listRect.top() - 0.5 && rowRect.bottom() <= listRect.bottom() + 0.5,
                 qPrintable(QStringLiteral("唯一实例行应在列表视口内 ") + rectDescription(rowRect) + QStringLiteral(" / ") + rectDescription(listRect)));
        QVERIFY2(listRect.bottom() < launchRect.top(),
                 qPrintable(QStringLiteral("列表应在底部操作上方 ") + rectDescription(listRect) + QStringLiteral(" / ") + rectDescription(launchRect)));
        QVERIFY2(launchRect.top() - rowRect.bottom() > 100,
                 qPrintable(QStringLiteral("启动按钮不应紧跟在实例行后面 ") + rectDescription(launchRect) + QStringLiteral(" / ") + rectDescription(rowRect)));
        QVERIFY2(list->property("contentY").toReal() == 0,
                 qPrintable(QStringLiteral("单实例时列表不应滚动 contentY=%1").arg(list->property("contentY").toReal())));

        // 真实鼠标点右下角启动：选中项就是唯一实例，运行标记出现；再点停止。
        QVERIFY(pressNamed(root, "launchInstanceButton", false));
        QTRY_COMPARE_WITH_TIMEOUT(instances.launchState(), QString("running"), 8000);
        QCOMPARE(instances.launchCount(), 1);
        QCOMPARE(instances.runningInstanceId(), id);
        QTRY_VERIFY_WITH_TIMEOUT(isVisible(page, "instanceRunning_" + id), 3000);
        QVERIFY(pressNamed(root, "launchInstanceButton", false));
        QTRY_COMPARE_WITH_TIMEOUT(instances.launchState(), QString("idle"), 8000);
        QVERIFY2(qmlWarnings.size() == 0, qPrintable(qmlWarnings.join("\n")));
    }
};

QTEST_MAIN(InstancesQmlTests)
#include "tst_instancesqml.moc"
