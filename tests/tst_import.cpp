#include "import.h"
#include "instances.h"

#include <QComboBox>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QtTest>

// 本地导入只读写本地文件：本测试工程不链接 Qt Network。
#ifdef QT_NETWORK_LIB
#error "本地导入的测试不应链接 Qt Network"
#endif

namespace {
const QByteArray versionIndex = R"({
    "objects":{
      "a.ogg":{"hash":"a9993e364706816aba3e25717850c26c9cd0d89d","size":3},
      "b.ogg":{"hash":"ba7816bf8f01cfea414140de5dae2223b00361a3","size":3}
    }
})";

QByteArray versionJson(const QString &id)
{
    return QStringLiteral(R"({
        "id":"%1","type":"release","mainClass":"net.minecraft.client.main.Main",
        "arguments":{
          "jvm":["-cp","${classpath}"],
          "game":["--username","${auth_player_name}","--version","${version_name}",
                  "--gameDir","${game_directory}"]
        },
        "javaVersion":{"majorVersion":17},
        "downloads":{"client":{"size":3}},
        "assetIndex":{"id":"5"},
        "libraries":[{"name":"org.example:core:1.0",
                      "downloads":{"artifact":{"path":"core.jar","size":3}}}]
    })").arg(id).toUtf8();
}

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

// 目录树中每个文件的相对路径与大小，用于核对原件和未选内容没有被改动或复制。
QMap<QString, qint64> treeSizes(const QString &root)
{
    QMap<QString, qint64> sizes;
    QDirIterator it(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const auto path = it.next();
        sizes.insert(QDir(root).relativeFilePath(path), it.fileInfo().size());
    }
    return sizes;
}

QStringList writablePaths(const ImportPreview &preview)
{
    QStringList paths;
    for (const auto &item : preview.items) {
        if (item.writable) paths << item.relativePath;
    }
    return paths;
}

bool containsItem(const ImportPreview &preview, const QString &relativePath,
                  ImportItemKind kind = ImportItemKind::VersionJson)
{
    for (const auto &item : preview.items) {
        if (item.relativePath == relativePath) return item.kind == kind;
    }
    return false;
}

QTreeWidgetItem *treeItem(QTreeWidget *tree, const QString &relativePath)
{
    for (int row = 0; row < tree->topLevelItemCount(); ++row) {
        auto *group = tree->topLevelItem(row);
        if (group->data(0, Qt::UserRole).toString() == relativePath) return group;
        for (int child = 0; child < group->childCount(); ++child) {
            auto *item = group->child(child);
            if (item->data(0, Qt::UserRole).toString() == relativePath) return item;
        }
    }
    return nullptr;
}

QStringList checkedPaths(QTreeWidget *tree)
{
    QStringList paths;
    for (int row = 0; row < tree->topLevelItemCount(); ++row) {
        auto *group = tree->topLevelItem(row);
        for (int child = 0; child < group->childCount(); ++child) {
            auto *item = group->child(child);
            const bool checkable = item->flags() & Qt::ItemIsUserCheckable;
            if (checkable && item->checkState(0) == Qt::Checked)
                paths << item->data(0, Qt::UserRole).toString();
        }
    }
    return paths;
}

// 一套「旧游戏目录」：两个版本、共用的依赖库与资源、两个存档、两个模组和配置。
struct Fixture {
    QTemporaryDir temp;
    QString game = temp.filePath("旧游戏");
    QString version = game + "/versions/1.20.1";
    QString older = game + "/versions/1.19.2";
    QString java = temp.filePath("jdk/bin/java");
    QString storeFile = temp.filePath("数据/instances.json");
    QString loose = temp.filePath("散装/1.20.1");

    Fixture()
    {
        makeVersion(version, "1.20.1");
        makeVersion(older, "1.19.2");
        putFile(game + "/libraries/core.jar", "lib");
        putFile(game + "/assets/indexes/5.json", versionIndex);
        putFile(game + "/assets/objects/a9/a9993e364706816aba3e25717850c26c9cd0d89d", "abc");
        putFile(game + "/assets/objects/ba/ba7816bf8f01cfea414140de5dae2223b00361a3", "abc");
        putFile(game + "/saves/世界甲/level.dat", "level-甲");
        putFile(game + "/saves/世界甲/data/region.mca", "region");
        putFile(game + "/saves/世界乙/level.dat", "level-乙");
        putFile(game + "/mods/example.jar", "mod");
        putFile(game + "/mods/另一个.jar", "mod2");
        putFile(game + "/config/options.txt", "fov=90");
        putFile(game + "/config/键位.txt", "keys");
        putFile(java, "#!/bin/sh\nexit 0\n");
        // 只带版本描述与客户端、没有游戏根目录的散装版本文件夹。
        makeVersion(loose, "1.20.1");
    }

    static void makeVersion(const QString &directory, const QString &id)
    {
        putFile(directory + '/' + id + ".json", versionJson(id));
        putFile(directory + '/' + id + ".jar", "abc");
    }

    QMap<QString, qint64> gameSizes() const { return treeSizes(game); }

    InstanceRequest request(const QString &name = QStringLiteral("已有")) const
    {
        return {version, name, java};
    }
};

// 在勾选复选框后真实导入：复制过程中的进度回调里处理事件，让取消按钮可用。
void clickWidget(QWidget *parent, const char *name)
{
    auto *button = parent->findChild<QPushButton *>(name);
    QVERIFY2(button, name);
    QTest::mouseClick(button, Qt::LeftButton);
}
}

class ImportTests : public QObject {
    Q_OBJECT

private slots:
    void previewsBothSourceKinds()
    {
        Fixture fixture;
        ImportApp app(nullptr);
        QString error;

        // 单个版本文件夹：识别版本内容与来源游戏目录里的存档、模组和配置。
        ImportPreview folder;
        QVERIFY2(app.preview(fixture.version, &folder, &error), qPrintable(error));
        QCOMPARE(folder.kind, ImportKind::VersionFolder);
        QCOMPARE(folder.version, QStringLiteral("1.20.1"));
        QCOMPARE(folder.versionDirectory, QDir(fixture.version).absolutePath());
        QCOMPARE(folder.gameRoot, QDir(fixture.game).absolutePath());
        QCOMPARE(folder.versions.size(), 1);
        QVERIFY2(folder.problems.isEmpty(), qPrintable(folder.problems.join("；")));
        QVERIFY(containsItem(folder, "versions/1.20.1/1.20.1.json", ImportItemKind::VersionJson));
        QVERIFY(containsItem(folder, "versions/1.20.1/1.20.1.jar", ImportItemKind::VersionJar));
        QVERIFY(containsItem(folder, "libraries/core.jar", ImportItemKind::Library));
        QVERIFY(containsItem(folder, "assets/indexes/5.json", ImportItemKind::AssetIndex));
        QVERIFY(containsItem(folder, "assets/objects/a9/a9993e364706816aba3e25717850c26c9cd0d89d",
                             ImportItemKind::AssetObject));
        QVERIFY(containsItem(folder, "saves/世界甲", ImportItemKind::Save));
        QVERIFY(containsItem(folder, "saves/世界乙", ImportItemKind::Save));
        QVERIFY(containsItem(folder, "mods/example.jar", ImportItemKind::Mod));
        QVERIFY(containsItem(folder, "config/options.txt", ImportItemKind::Config));
        // 只读项不复制，可写项才复制。
        for (const auto &item : folder.items) {
            QCOMPARE(item.writable, item.relativePath.startsWith("saves/")
                                        || item.relativePath.startsWith("mods/")
                                        || item.relativePath.startsWith("config/"));
        }

        // 已有游戏目录：列出全部可选择的版本，默认预览第一个。
        ImportPreview directory;
        QVERIFY2(app.preview(fixture.game, &directory, &error), qPrintable(error));
        QCOMPARE(directory.kind, ImportKind::GameDirectory);
        QCOMPARE(directory.versions.size(), 2);
        QVERIFY(directory.versions.contains(QDir(fixture.version).absolutePath()));
        QVERIFY(directory.versions.contains(QDir(fixture.older).absolutePath()));
        QVERIFY(directory.problems.isEmpty());

        // 选择来源中的另一个版本重新预览。
        ImportPreview older;
        QVERIFY2(app.preview(fixture.game, fixture.older, &older, &error), qPrintable(error));
        QCOMPARE(older.version, QStringLiteral("1.19.2"));
        QCOMPARE(older.versionDirectory, QDir(fixture.older).absolutePath());
        QVERIFY(containsItem(older, "versions/1.19.2/1.19.2.jar", ImportItemKind::VersionJar));
        // 预览不写来源。
        QVERIFY(!QFileInfo::exists(app.stagingDirectory()));
    }

    void importsOnlyTheSelectedSubset()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto kept = store.create(fixture.request(), nullptr);
        QVERIFY(kept.isValid());
        const auto gameBefore = fixture.gameSizes();
        const auto keptBefore = treeSizes(kept.directory);

        ImportApp app(&store);
        ImportPreview preview;
        QString error;
        QVERIFY2(app.preview(fixture.version, &preview, &error), qPrintable(error));
        const QStringList selected{"saves/世界甲", "mods/example.jar", "config/options.txt"};
        const auto result = app.importSelected(preview, selected, "迁移实例", fixture.java);
        QVERIFY2(result.ok, qPrintable(result.error));
        QVERIFY(!result.canceled);
        QCOMPARE(result.copied, selected);

        const auto created = result.instance;
        QVERIFY(created.isValid());
        QCOMPARE(created.name, QStringLiteral("迁移实例"));
        QCOMPARE(created.gameVersion, QStringLiteral("1.20.1"));
        // 只读内容复用原件：实例记录来源版本目录与游戏根，不复制进实例。
        QCOMPARE(created.versionDirectory, QDir(fixture.version).absolutePath());
        QCOMPARE(created.gameRoot, QDir(fixture.game).absolutePath());
        QVERIFY(!QFileInfo::exists(created.directory + "/versions"));
        QVERIFY(!QFileInfo::exists(created.directory + "/assets"));
        QVERIFY(!QFileInfo::exists(created.directory + "/libraries"));

        // 只复制选定的可写内容，未选内容一项也没有。
        QVERIFY(QFileInfo(created.savesDirectory() + "/世界甲/level.dat").isFile());
        QVERIFY(QFileInfo(created.savesDirectory() + "/世界甲/data/region.mca").isFile());
        QVERIFY(QFileInfo(created.modsDirectory() + "/example.jar").isFile());
        QVERIFY(QFileInfo(created.configDirectory() + "/options.txt").isFile());
        QVERIFY(!QFileInfo::exists(created.savesDirectory() + "/世界乙"));
        QVERIFY(!QFileInfo::exists(created.modsDirectory() + "/另一个.jar"));
        QVERIFY(!QFileInfo::exists(created.configDirectory() + "/键位.txt"));
        QCOMPARE(fileContents(created.savesDirectory() + "/世界甲/level.dat"),
                 QByteArray("level-甲"));

        // 原件、已有实例和已有选择保持原样。
        QCOMPARE(fixture.gameSizes(), gameBefore);
        QCOMPARE(treeSizes(kept.directory), keptBefore);
        QCOMPARE(store.instances().size(), 2);
        QCOMPARE(created.id, store.selected().id);
        QVERIFY(!QFileInfo::exists(app.stagingDirectory()));

        // 修改新实例的世界和配置不影响原件。
        putFile(created.savesDirectory() + "/世界甲/level.dat", "changed");
        putFile(created.configDirectory() + "/options.txt", "fov=30");
        QCOMPARE(fileContents(fixture.game + "/saves/世界甲/level.dat"), QByteArray("level-甲"));
        QCOMPARE(fileContents(fixture.game + "/config/options.txt"), QByteArray("fov=90"));
        QVERIFY(containsItem(preview, "versions/1.20.1/1.20.1.jar", ImportItemKind::VersionJar));
    }

    void importsTheChosenVersionFromAGameDirectory()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto gameBefore = fixture.gameSizes();

        ImportApp app(&store);
        ImportPreview preview;
        QString error;
        QVERIFY2(app.preview(fixture.game, fixture.older, &preview, &error), qPrintable(error));
        const auto selected = writablePaths(preview);
        QVERIFY(!selected.isEmpty());
        const auto result = app.importSelected(preview, selected, {}, fixture.java);
        QVERIFY2(result.ok, qPrintable(result.error));
        QCOMPARE(result.instance.gameVersion, QStringLiteral("1.19.2"));
        QCOMPARE(result.instance.versionDirectory, QDir(fixture.older).absolutePath());
        QCOMPARE(result.copied, selected);
        QVERIFY(QFileInfo(result.instance.savesDirectory() + "/世界甲/level.dat").isFile());
        QCOMPARE(fixture.gameSizes(), gameBefore);
    }

    void cancelingDuringCopyKeepsEverythingUntouched()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto kept = store.create(fixture.request(), nullptr);
        QVERIFY(kept.isValid());
        const auto gameBefore = fixture.gameSizes();
        const auto keptBefore = treeSizes(kept.directory);

        ImportApp app(&store);
        ImportPreview preview;
        QString error;
        QVERIFY2(app.preview(fixture.game, &preview, &error), qPrintable(error));
        // 复制完第一个文件后取消。
        const auto result = app.importSelected(preview, writablePaths(preview), "半途", fixture.java,
                                               [](int copying, int) { return copying < 1; });
        QVERIFY(result.canceled);
        QVERIFY(!result.ok);
        QVERIFY2(!result.error.isEmpty(), "取消需要说明原因");
        QCOMPARE(store.instances().size(), 1);
        QCOMPARE(store.selected().id, kept.id);
        QCOMPARE(fixture.gameSizes(), gameBefore);
        QCOMPARE(treeSizes(kept.directory), keptBefore);
        QVERIFY(!QFileInfo::exists(app.stagingDirectory()));
        QVERIFY(!QFileInfo::exists(store.instancesRoot() + "/半途"));
    }

    void interruptedCopyRollsBack()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto kept = store.create(fixture.request(), nullptr);
        QVERIFY(kept.isValid());

        // 一个无法读取的条目：复制在写进临时目录的中途失败（不是校验阶段拒绝）。
        const auto unreadable = fixture.game + "/mods/损坏.jar";
        putFile(unreadable, "mod");
        QFile::setPermissions(unreadable, QFileDevice::Permissions());
        {
            QFile probe(unreadable);
            if (probe.open(QIODevice::ReadOnly)) QSKIP("当前身份可以读取无权限文件，无法制造复制中断");
        }
        ImportApp app(&store);
        ImportPreview preview;
        QString error;
        QVERIFY2(app.preview(fixture.game, &preview, &error), qPrintable(error));
        const auto selected = writablePaths(preview);
        const auto gameBefore = fixture.gameSizes();
        QVERIFY(selected.contains("mods/损坏.jar"));

        const auto result = app.importSelected(preview, selected, "中断", fixture.java);
        QVERIFY(!result.ok);
        QVERIFY(!result.canceled);
        QVERIFY2(result.error.contains("损坏") || result.error.contains("无法复制"),
                 qPrintable(result.error));
        // 没有半成品实例，临时产物清理干净，原件与已有实例保持原样。
        QCOMPARE(store.instances().size(), 1);
        QCOMPARE(store.selected().id, kept.id);
        QVERIFY(!QFileInfo::exists(app.stagingDirectory()));
        QCOMPARE(fixture.gameSizes(), gameBefore);
    }

    void unreadableOrIncompleteSourcesAreReported()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        ImportApp app(&store);
        ImportPreview preview;
        QString error;

        // 来源不可读。
        QVERIFY(!app.preview(fixture.temp.filePath("不存在"), &preview, &error));
        QVERIFY2(error.contains("无法读取"), qPrintable(error));
        QVERIFY(!app.preview(fixture.temp.path(), &preview, &error));
        QVERIFY(!preview.valid());

        // 没有游戏根目录的散装版本文件夹：能识别版本，但待处理项里说明缺什么。
        QVERIFY2(app.preview(fixture.loose, &preview, &error), qPrintable(error));
        QCOMPARE(preview.version, QStringLiteral("1.20.1"));
        QVERIFY(!preview.problems.isEmpty());
        QVERIFY2(preview.problems.join("；").contains("游戏根目录"), qPrintable(preview.problems.join("；")));
        auto result = app.importSelected(preview, {}, "散装", fixture.java);
        QVERIFY(!result.ok);
        QVERIFY2(result.error.contains("待处理"), qPrintable(result.error));
        QCOMPARE(store.instances().size(), 0);

        // 缺少资源文件：预览就列出待处理项，并且拒绝导入。
        Fixture broken;
        QFile::remove(broken.game + "/assets/objects/ba/ba7816bf8f01cfea414140de5dae2223b00361a3");
        InstanceStore brokenStore(broken.storeFile);
        ImportApp brokenApp(&brokenStore);
        ImportPreview incomplete;
        QVERIFY2(brokenApp.preview(broken.version, &incomplete, &error), qPrintable(error));
        QVERIFY(!incomplete.problems.isEmpty());
        QVERIFY2(incomplete.problems.join("；").contains("b.ogg"),
                 qPrintable(incomplete.problems.join("；")));
        QVERIFY(!brokenApp.importSelected(incomplete, writablePaths(incomplete), "缺件", broken.java).ok);
        QCOMPARE(brokenStore.instances().size(), 0);

        // 找不到 Java 运行时：说明原因，不建立实例。
        Fixture noJava;
        InstanceStore noJavaStore(noJava.storeFile);
        ImportApp noJavaApp(&noJavaStore);
        ImportPreview ready;
        QVERIFY2(noJavaApp.preview(noJava.version, &ready, &error), qPrintable(error));
        const auto missingJava = noJavaApp.importSelected(ready, writablePaths(ready), "缺Java",
                                                          noJava.temp.filePath("无/bin/java"));
        QVERIFY(!missingJava.ok);
        QVERIFY2(missingJava.error.contains("Java"), qPrintable(missingJava.error));
        QCOMPARE(noJavaStore.instances().size(), 0);
    }

    void dialogPreviewsAndImportsFromAVersionFolder()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto kept = store.create(fixture.request(), nullptr);
        QVERIFY(kept.isValid());
        const auto gameBefore = fixture.gameSizes();

        ImportDialog dialog(&store, fixture.java);
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        auto *sourceField = dialog.findChild<QLineEdit *>("importSource");
        auto *items = dialog.findChild<QTreeWidget *>("importItems");
        auto *problems = dialog.findChild<QLabel *>("importProblems");
        auto *summary = dialog.findChild<QLabel *>("importSummary");
        QVERIFY(sourceField);
        QVERIFY(items);
        QVERIFY(problems);
        QVERIFY(summary);

        sourceField->setText(fixture.version);
        clickWidget(&dialog, "importPreview");
        QCOMPARE(dialog.preview().version, QStringLiteral("1.20.1"));
        // 导入前能看清目标实例与待处理项。
        QVERIFY2(problems->text().contains("文件齐备"), qPrintable(problems->text()));
        QVERIFY2(summary->text().contains("只读复用"), qPrintable(summary->text()));
        QVERIFY(dialog.findChild<QLineEdit *>("importName"));

        // 取消勾选一个存档：只复制选定的内容。
        auto *world = treeItem(items, "saves/世界甲");
        QVERIFY(world);
        QVERIFY(world->flags() & Qt::ItemIsUserCheckable);
        world->setCheckState(0, Qt::Unchecked);
        QVERIFY(!checkedPaths(items).contains("saves/世界甲"));
        auto *versionJsonItem = treeItem(items, "versions/1.20.1/1.20.1.json");
        QVERIFY(versionJsonItem);
        QVERIFY(!(versionJsonItem->flags() & Qt::ItemIsUserCheckable));

        dialog.findChild<QLineEdit *>("importName")->setText(QStringLiteral("迁移实例"));
        QCOMPARE(dialog.selectedItems(), checkedPaths(items));
        clickWidget(&dialog, "importStart");

        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        QVERIFY(dialog.wasImported());
        const auto created = dialog.importedInstance();
        QVERIFY(created.isValid());
        QCOMPARE(created.name, QStringLiteral("迁移实例"));
        QVERIFY(QFileInfo(created.savesDirectory() + "/世界乙/level.dat").isFile());
        QVERIFY(!QFileInfo::exists(created.savesDirectory() + "/世界甲"));
        QVERIFY(QFileInfo(created.modsDirectory() + "/example.jar").isFile());
        QVERIFY(QFileInfo(created.configDirectory() + "/options.txt").isFile());
        QCOMPARE(store.instances().size(), 2);
        QCOMPARE(fixture.gameSizes(), gameBefore);
    }

    void dialogImportsFromAGameDirectory()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto gameBefore = fixture.gameSizes();

        ImportDialog dialog(&store, fixture.java);
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        auto *sourceField = dialog.findChild<QLineEdit *>("importSource");
        auto *versionBox = dialog.findChild<QComboBox *>("importVersion");
        auto *items = dialog.findChild<QTreeWidget *>("importItems");
        QVERIFY(sourceField);
        QVERIFY(versionBox);
        QVERIFY(items);

        sourceField->setText(fixture.game);
        clickWidget(&dialog, "importPreview");
        QCOMPARE(dialog.preview().kind, ImportKind::GameDirectory);
        QCOMPARE(versionBox->count(), 2);
        QCOMPARE(versionBox->isVisibleTo(&dialog), true);
        // 在来源里改选版本：预览跟着更新。
        const int index = versionBox->findData(QDir(fixture.version).absolutePath());
        QVERIFY(index >= 0);
        versionBox->setCurrentIndex(index);
        QTRY_COMPARE(dialog.preview().version, QStringLiteral("1.20.1"));
        QVERIFY(treeItem(items, "versions/1.20.1/1.20.1.jar"));

        clickWidget(&dialog, "importStart");
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        const auto created = dialog.importedInstance();
        QVERIFY(created.isValid());
        QCOMPARE(created.gameVersion, QStringLiteral("1.20.1"));
        QCOMPARE(created.versionDirectory, QDir(fixture.version).absolutePath());
        QVERIFY(QFileInfo(created.savesDirectory() + "/世界甲/level.dat").isFile());
        QVERIFY(QFileInfo(created.savesDirectory() + "/世界乙/level.dat").isFile());
        QVERIFY(QFileInfo(created.modsDirectory() + "/另一个.jar").isFile());
        QCOMPARE(fixture.gameSizes(), gameBefore);
    }

    void dialogCancelDuringCopyLeavesEverythingUntouched()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto kept = store.create(fixture.request(), nullptr);
        QVERIFY(kept.isValid());

        for (const auto &source : {fixture.version, fixture.game}) {
            const auto gameBefore = fixture.gameSizes();
            const auto keptBefore = treeSizes(kept.directory);
            ImportDialog dialog(&store, fixture.java);
            dialog.show();
            QVERIFY(QTest::qWaitForWindowExposed(&dialog));
            auto *sourceField = dialog.findChild<QLineEdit *>("importSource");
            sourceField->setText(source);
            clickWidget(&dialog, "importPreview");
            QVERIFY2(dialog.preview().valid(), qPrintable(source));

            // 复制一开始就取消：取消按钮在真实控件里可用。
            QTimer::singleShot(0, &dialog, [&dialog] {
                dialog.findChild<QPushButton *>("importCancel")->click();
            });
            clickWidget(&dialog, "importStart");

            QCOMPARE(dialog.result(), int(QDialog::Rejected));
            QVERIFY(!dialog.wasImported());
            QCOMPARE(store.instances().size(), 1);
            QCOMPARE(store.selected().id, kept.id);
            QCOMPARE(fixture.gameSizes(), gameBefore);
            QCOMPARE(treeSizes(kept.directory), keptBefore);
        }
        ImportApp probe(&store);
        QVERIFY(!QFileInfo::exists(probe.stagingDirectory()));
    }

    void dialogReportsUnreadableSource()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto kept = store.create(fixture.request(), nullptr);
        QVERIFY(kept.isValid());
        const auto gameBefore = fixture.gameSizes();

        ImportDialog dialog(&store, fixture.java);
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        dialog.findChild<QLineEdit *>("importSource")->setText(fixture.temp.filePath("不存在"));
        clickWidget(&dialog, "importPreview");

        auto *problems = dialog.findChild<QLabel *>("importProblems");
        QVERIFY(problems);
        QVERIFY2(problems->text().contains("无法读取"), qPrintable(problems->text()));
        QVERIFY(!dialog.findChild<QPushButton *>("importStart")->isEnabled());
        QVERIFY(!dialog.preview().valid());

        // 取消后原数据与已有实例保持原样。
        clickWidget(&dialog, "importCancel");
        QCOMPARE(dialog.result(), int(QDialog::Rejected));
        QCOMPARE(store.instances().size(), 1);
        QCOMPARE(store.selected().id, kept.id);
        QCOMPARE(fixture.gameSizes(), gameBefore);
    }

    void dialogReportsInterruptedCopy()
    {
        Fixture fixture;
        InstanceStore store(fixture.storeFile);
        const auto kept = store.create(fixture.request(), nullptr);
        QVERIFY(kept.isValid());

        ImportDialog dialog(&store, fixture.java);
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        // 一个无法读取的条目：复制中断，对话框说明原因。
        const auto unreadable = fixture.game + "/mods/损坏.jar";
        putFile(unreadable, "mod");
        QFile::setPermissions(unreadable, QFileDevice::Permissions());
        {
            QFile probe(unreadable);
            if (probe.open(QIODevice::ReadOnly)) QSKIP("当前身份可以读取无权限文件，无法制造复制中断");
        }
        const auto gameBefore = fixture.gameSizes();
        dialog.findChild<QLineEdit *>("importSource")->setText(fixture.version);
        clickWidget(&dialog, "importPreview");
        QVERIFY(dialog.preview().valid());
        QVERIFY(checkedPaths(dialog.findChild<QTreeWidget *>("importItems"))
                    .contains("mods/损坏.jar"));

        clickWidget(&dialog, "importStart");
        QVERIFY(!dialog.wasImported());
        QVERIFY(dialog.isVisible());
        auto *status = dialog.findChild<QLabel *>("importStatus");
        QVERIFY(status);
        QVERIFY2(status->text().contains("失败"), qPrintable(status->text()));
        QCOMPARE(store.instances().size(), 1);
        QCOMPARE(store.selected().id, kept.id);
        ImportApp probe(&store);
        QVERIFY(!QFileInfo::exists(probe.stagingDirectory()));
        QCOMPARE(fixture.gameSizes(), gameBefore);

        clickWidget(&dialog, "importCancel");
        QCOMPARE(dialog.result(), int(QDialog::Rejected));
    }
};

int main(int argc, char **argv)
{
    static QTemporaryDir userHome;
    qputenv("HOME", userHome.path().toUtf8());
    qputenv("XDG_DATA_HOME", (userHome.path() + "/share").toUtf8());
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    ImportTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_import.moc"
