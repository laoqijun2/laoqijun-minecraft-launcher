#include "importcontroller.h"
#include "instancescontroller.h"
#include "instances.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QSignalSpy>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QTest>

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
    // 首页：实例/就绪/启动状态绑定、按钮可交互、问题与诊断可展开、复制诊断、导入对话框打开与预览错误。
    void homePageBindsStateAndButtons()
    {
        Fixture fixture;
        InstancesController instances({fixture.instancesFile, fixture.instancesRoot, {}, fixture.java, {}, false, true});
        ImportController importer({fixture.instancesFile, fixture.instancesRoot, fixture.java, {}, false});
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("instances", &instances);
        engine.rootContext()->setContextProperty("importer", &importer);
        engine.load(QUrl::fromLocalFile(QFINDTESTDATA("instancesqml_harness.qml")));
        QVERIFY2(!engine.rootObjects().isEmpty(), "QML test harness failed to load");
        QObject *root = engine.rootObjects().first();
        root->setProperty("pageSource", QStringLiteral("qrc:/pages/HomePage.qml"));
        QTRY_VERIFY_WITH_TIMEOUT(findByName(root, "launchButton"), 5000);
        QObject *page = findByName(root, "page-home");
        QVERIFY(page);
        QCOMPARE(page->objectName(), QString("page-home"));

        auto *badge = findByName(page, "homeBadge");
        auto *launch = findByName(page, "launchButton");
        auto *check = findByName(page, "checkButton");
        QVERIFY(badge && launch && check);
        // 空态：等待检查、启动不可用、没有实例时显示空态引导。
        QCOMPARE(badge->property("text").toString(), QString("等待检查"));
        QVERIFY(!launch->property("enabled").toBool());
        QCOMPARE(launch->property("text").toString(), QString("启动游戏"));
        QVERIFY(check->property("enabled").toBool());
        QVERIFY(isVisible(page, "homeEmptyState"));
        QVERIFY(!isVisible(page, "homeInstanceCombo"));
        QVERIFY(isVisible(page, "homeIdentity"));
        QVERIFY(findByName(page, "homeIdentity")->property("text").toString().contains("离线玩家"));

        // 路径字段绑定：控制器设置目录/Java 后界面回填。
        instances.setGamePath(fixture.version);
        instances.setJavaPath(fixture.java);
        QTRY_COMPARE_WITH_TIMEOUT(findByName(page, "gamePathField")->property("text").toString(), fixture.version, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(findByName(page, "javaPathField")->property("text").toString(), fixture.java, 3000);

        // 缺客户端：点检查按钮 -> 需要处理、问题可展开。
        QVERIFY(QFile::remove(fixture.version + "/1.20.1.jar"));
        click(check, "checkButton");
        QTRY_COMPARE_WITH_TIMEOUT(badge->property("text").toString(), QString("需要处理"), 5000);
        QVERIFY(!launch->property("enabled").toBool());
        auto *issuesToggle = findByName(page, "issuesToggleButton");
        QVERIFY(issuesToggle);
        QTRY_VERIFY_WITH_TIMEOUT(isVisible(page, "issuesToggleButton"), 3000);
        click(issuesToggle, "issuesToggleButton");
        QTRY_VERIFY_WITH_TIMEOUT(findByName(page, "issuesToggleButton")->property("text").toString().contains("收起"), 3000);
        const auto issueLabels = page->findChildren<QObject *>();
        bool foundIssue = false;
        QStringList seenTexts;
        for (QObject *child : issueLabels) {
            const auto value = child->property("text").toString();
            if (value.contains("1.20.1.jar")) foundIssue = true;
            if (!value.isEmpty() && value.contains("·")) seenTexts << value;
        }
        QVERIFY2(foundIssue, qPrintable(QString("展开后应逐条显示问题；文本：") + seenTexts.join(" | ")));

        // 诊断文本可折叠；复制诊断使用脱敏文本并给出状态。
        QString copied;
        instances.setClipboardHandler([&copied](const QString &text) { copied = text; });
        auto *diagToggle = findByName(page, "diagnosticsToggleButton");
        auto *copyButton = findByName(page, "copyDiagnosticsButton");
        QVERIFY(diagToggle && copyButton);
        click(diagToggle, "diagnosticsToggleButton");
        QTRY_VERIFY_WITH_TIMEOUT(isVisible(page, "diagnosticsText"), 3000);
        click(copyButton, "copyDiagnosticsButton");
        QTRY_VERIFY_WITH_TIMEOUT(!copied.isEmpty(), 3000);
        QCOMPARE(copied, instances.diagnosticsText());
        QVERIFY2(copied.contains("1.20.1.jar"), qPrintable(copied));
        QVERIFY(copied.contains("原因") || copied.contains("缺少") || copied.contains("无法") || copied.contains("1.20.1.jar"));
        QTRY_VERIFY_WITH_TIMEOUT(findByName(page, "diagnosticsCopyStatus")->property("text").toString().contains("已复制"), 3000);

        // 补齐客户端后重新检查：徽标变为文件检查通过，启动按钮可用。
        putFile(fixture.version + "/1.20.1.jar", "abc");
        click(check, "checkButton");
        QTRY_COMPARE_WITH_TIMEOUT(badge->property("text").toString(), QString("文件检查通过"), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(launch->property("enabled").toBool(), 3000);
        QVERIFY(findByName(page, "homeStatusText")->property("text").toString().contains("兼容性待实际验证"));
        QVERIFY(findByName(page, "homeVersionInfo")->property("text").toString().contains("1.20.1"));
        QVERIFY(findByName(page, "homeJavaInfo")->property("text").toString().contains("Java 17.0.9"));

        // 启动按钮可交互：点击进入准备/启动阶段，按钮切换为「取消启动」；再次点击取消/停止后恢复。
        fixture.scriptJava("printf 'Setting user: Steve\\n'\n"
                           "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                           "sleep 4\n");
        click(launch, "launchButton");
        QTRY_VERIFY_WITH_TIMEOUT(findByName(page, "launchButton")->property("text").toString() == QString("取消启动"), 8000);
        QTRY_COMPARE_WITH_TIMEOUT(instances.launchState(), QString("running"), 8000);
        QVERIFY(findByName(page, "launchPhaseText")->property("text").toString().contains("游戏已启动"));
        QVERIFY(launch->property("enabled").toBool());
        click(findByName(page, "launchButton"), "launchButton");
        QTRY_COMPARE_WITH_TIMEOUT(instances.launchState(), QString("idle"), 8000);
        QTRY_COMPARE_WITH_TIMEOUT(findByName(page, "launchButton")->property("text").toString(), QString("启动游戏"), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(findByName(page, "launchButton")->property("enabled").toBool(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(isVisible(page, "homeInstanceCombo"), 3000);

        // 导入对话框：从首页打开；不可读来源给出说明且开始导入不可用；关闭后状态保留。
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
        // 可用来源：预览摘要显示可复制项，开始导入可用。
        importer.setSourcePath(fixture.game);
        click(findByName(dialog, "importPreviewButton"), "importPreviewButton");
        QTRY_VERIFY_WITH_TIMEOUT(findByName(dialog, "importSummary")->property("text").toString().contains("可复制"), 3000);
        QVERIFY(findByName(dialog, "importStartButton")->property("enabled").toBool());
        click(findByName(dialog, "importCancelButton"), "importCancelButton");
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->property("visible").toBool(), 3000);
    }

    // 实例页：空态、新建、删除确认（取消/确认）、导入联动刷新并选中新实例。
    void instancesPageManagesAndImports()
    {
        Fixture fixture;
        InstancesController instances({fixture.instancesFile, fixture.instancesRoot, {}, fixture.java, {}, false, true});
        ImportController importer({fixture.instancesFile, fixture.instancesRoot, fixture.java, {}, false});
        importer.setOnImported([&instances](const QString &id) { instances.onInstanceImported(id); });
        instances.setGamePath(fixture.version);
        instances.setJavaPath(fixture.java);
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("instances", &instances);
        engine.rootContext()->setContextProperty("importer", &importer);
        engine.load(QUrl::fromLocalFile(QFINDTESTDATA("instancesqml_harness.qml")));
        QVERIFY2(!engine.rootObjects().isEmpty(), "QML test harness failed to load");
        QObject *root = engine.rootObjects().first();
        root->setProperty("pageSource", QStringLiteral("qrc:/pages/InstancesPage.qml"));
        QTRY_VERIFY_WITH_TIMEOUT(findByName(root, "page-instances"), 5000);
        QObject *page = findByName(root, "page-instances");
        QVERIFY(page);
        // 空态：引导去下载/导入；新建实例未就绪时禁用。
        QVERIFY(isVisible(page, "emptyDownloadButton"));
        QVERIFY(isVisible(page, "emptyImportButton"));
        QVERIFY(!isVisible(page, "instancesList"));
        QVERIFY(!findByName(page, "createInstanceButton")->property("enabled").toBool());

        instances.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(instances.ready(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(findByName(page, "createInstanceButton")->property("enabled").toBool(), 3000);
        QVERIFY(findByName(page, "createInstanceHint")->property("text").toString().contains("1.20.1"));

        // 新建实例：名称输入框 + 确认按钮。
        findByName(page, "newInstanceNameField")->setProperty("text", QString("生存实例"));
        click(findByName(page, "createInstanceButton"), "createInstanceButton");
        QTRY_COMPARE_WITH_TIMEOUT(instances.currentInstanceName(), QString("生存实例"), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(isVisible(page, "deleteInstanceButton"), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(isVisible(page, "instancesList"), 3000);
        QVERIFY(findByName(page, "currentInstanceTitle")->property("text").toString().contains("生存实例"));
        QVERIFY(findByName(page, "instancesCurrentJava")->property("text").toString().contains("跟随检查结果"));

        // 删除：先取消（实例保留），再确认（实例删除、目录清理）。
        click(findByName(page, "deleteInstanceButton"), "deleteInstanceButton");
        QObject *deleteDialog = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((deleteDialog = findByName(page, "deleteInstanceDialog")) != nullptr, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(deleteDialog->property("visible").toBool(), 3000);
        QVERIFY(findByName(deleteDialog, "deleteDialogText")->property("text").toString().contains("生存实例"));
        const QString firstDirectory = instances.currentInstanceDirectory();
        click(findByName(deleteDialog, "cancelDeleteButton"), "cancelDeleteButton");
        QTRY_VERIFY_WITH_TIMEOUT(!deleteDialog->property("visible").toBool(), 3000);
        QCOMPARE(instances.instanceCount(), 1);
        QVERIFY(QFileInfo::exists(firstDirectory));
        click(findByName(page, "deleteInstanceButton"), "deleteInstanceButton");
        QTRY_VERIFY_WITH_TIMEOUT(deleteDialog->property("visible").toBool(), 3000);
        click(findByName(deleteDialog, "confirmDeleteButton"), "confirmDeleteButton");
        QTRY_COMPARE_WITH_TIMEOUT(instances.instanceCount(), 0, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!deleteDialog->property("visible").toBool(), 3000);
        QVERIFY(!QFileInfo::exists(firstDirectory));
        QVERIFY(instances.statusText().contains("已删除实例"));
        QVERIFY(isVisible(page, "emptyDownloadButton"));

        // 重新新建一个实例，再从实例页导入本地游戏目录：导入完成后自动刷新并选中新实例。
        findByName(page, "newInstanceNameField")->setProperty("text", QString("导入前"));
        click(findByName(page, "createInstanceButton"), "createInstanceButton");
        QTRY_COMPARE_WITH_TIMEOUT(instances.currentInstanceName(), QString("导入前"), 3000);
        click(findByName(page, "importButton"), "importButton");
        QObject *dialog = nullptr;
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
        click(findByName(dialog, "importCancelButton"), "importCancelButton");
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->property("visible").toBool(), 3000);
    }
};

QTEST_MAIN(InstancesQmlTests)
#include "tst_instancesqml.moc"
