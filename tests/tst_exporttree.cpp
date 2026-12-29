#include "packcontroller.h"
#include "componentjars.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

#include "packfixture.h"

namespace {

QString sha256Hex(const QByteArray &data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

struct TreeCase {
    LocalGame g;
    InstanceStore store;
    QString error;

    GameInstance makeInstance(const QString &name = QStringLiteral("导出树实例"))
    {
        InstanceRequest request;
        request.versionDirectory = g.version;
        request.name = name;
        request.javaExecutable = g.java;
        request.group = QStringLiteral("测试");
        request.icon = QStringLiteral("applications-games");
        return store.create(request, &error);
    }
};

// 默认导出树的内容：默认随包目录、默认不选目录、隐藏普通子项、嵌套 JAR 与各层敏感内容。
void populateDefault(const QString &dir)
{
    put(dir + "/config/配置.toml", "config-data");
    put(dir + "/config/.hidden", "hidden-config");
    put(dir + "/config/nested/deep.toml", "deep-config");
    put(dir + "/config/accounts.json", "must-not-export-config-account");
    put(dir + "/config/sub/logs/leak.log", "must-not-export-log");
    QVERIFY(QDir().mkpath(dir + "/config/empty"));
    put(dir + "/defaultconfigs/defaults.toml", "defaults-data");
    put(dir + "/kubejs/startup.js", "kubejs-data");
    put(dir + "/scripts/main.js", "scripts-data");
    put(dir + "/resourcepacks/pack.zip", "resourcepack-data");
    put(dir + "/shaderpacks/shader.zip", "shader-data");
    put(dir + "/saves/world/level.dat", "private-world-data");
    put(dir + "/screenshots/shot.png", "screenshot-data");
    put(dir + "/options.txt", "options-data");
    put(dir + "/custom.jar", "top-level-jar-data");
    put(dir + "/.hidden-note", "hidden-note-data");
    put(dir + "/.hidden-dir/inside.txt", "hidden-dir-data");
    QVERIFY(QDir().mkpath(dir + "/emptytop"));
    QVERIFY(QDir().mkpath(dir + "/saves/emptyworld"));
    put(dir + "/mods/sample.jar", "sample-mod-data");
    put(dir + "/mods/nested/deep.jar", "nested-mod-data");
    put(dir + "/mods/disabled.jar.disabled", "disabled-mod-data");
    put(dir + "/mods/readme.txt", "mods-readme-data");
    QVERIFY(QDir().mkpath(dir + "/mods/nested/emptydir"));

    // 敏感、内部与旧版导出排除项：任何层都不应进入导出树或压缩包。
    put(dir + "/logs/latest.log", "private-log-data");
    put(dir + "/crash-reports/crash.txt", "private-crash-data");
    put(dir + "/accounts.json", "secret-account-data");
    put(dir + "/authlib-injector.log", "secret-authlog-data");
    put(dir + "/usercache.json", "usercache-data");
    put(dir + "/launcher_profiles.json", "profiles-data");
    put(dir + "/servers.dat_old", "old-servers-data");
    put(dir + "/natives/lib.so", "natives-data");
    put(dir + "/libraries/shared.jar", "reserved-library-data");
    put(dir + "/versions/1.20.1/1.20.1.jar", "reserved-version-data");
    put(dir + "/assets/indexes/5.json", "reserved-assets-data");
}

int rowIndex(const QVariantList &rows, const QString &path)
{
    for (const auto &value : rows) {
        const auto row = value.toMap();
        if (row.value("path").toString() == path) return row.value("index").toInt();
    }
    return -1;
}

QVariantMap rowOf(const QVariantList &rows, const QString &path)
{
    for (const auto &value : rows) {
        const auto row = value.toMap();
        if (row.value("path").toString() == path) return row;
    }
    return {};
}

bool waitIdle(PackController &controller, int timeoutMs = 20000)
{
    QElapsedTimer timer;
    timer.start();
    while (controller.busy() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return !controller.busy();
}

bool prepareTree(PackController &controller, const QString &id)
{
    if (!controller.prepareExport(id)) return false;
    return waitIdle(controller) && controller.error().isEmpty();
}

struct Extracted {
    QTemporaryDir temp;
    QString root;
    packs::Manifest manifest;
    Extracted() : root(temp.filePath("pack")) {}
};

bool unpackAndParse(const QString &archive, Extracted *out, QString *error)
{
    if (!QDir().mkpath(out->root)) { *error = QStringLiteral("无法创建解压目录"); return false; }
    packs::Context ctx;
    if (!packs::unpack(archive, out->root, ctx, error)) return false;
    if (!packs::parse(out->root, &out->manifest, error)) return false;
    return true;
}

bool exportPackTo(PackController &controller, const QString &archive)
{
    if (!controller.exportPack(QUrl::fromLocalFile(archive).toString(), QStringLiteral("导出树测试"),
                               QStringLiteral("applications-games"), QStringLiteral("树形导出验证"),
                               QStringLiteral("2.0.0")))
        return false;
    return waitIdle(controller) && controller.error().isEmpty();
}

// 检查扁平先序：父项先于子项、depth 逐级 +1、纯目录子树连续。
void verifyPreorder(const QVariantList &rows)
{
    QSet<QString> seen;
    for (int i = 0; i < rows.size(); ++i) {
        const auto row = rows.at(i).toMap();
        const QString path = row.value("path").toString();
        QVERIFY2(!path.isEmpty(), "空 path");
        QVERIFY2(!seen.contains(path), qPrintable(QStringLiteral("重复 path：") + path));
        seen.insert(path);
        QCOMPARE(row.value("index").toInt(), i);
        const int depth = row.value("depth").toInt();
        QVERIFY(depth >= 0);
        if (depth == 0) continue;
        const QString parent = path.left(path.lastIndexOf(QLatin1Char('/')));
        const int parentIndex = rowIndex(rows, parent);
        QVERIFY2(parentIndex >= 0, qPrintable(QStringLiteral("缺少父行：") + path));
        QVERIFY(parentIndex < i);
        const auto parentRow = rows.at(parentIndex).toMap();
        QVERIFY2(parentRow.value("isDir").toBool(), qPrintable(QStringLiteral("父项不是目录：") + parent));
        QCOMPARE(depth, parentRow.value("depth").toInt() + 1);
    }
    for (int i = 0; i < rows.size(); ++i) {
        const auto row = rows.at(i).toMap();
        if (!row.value("isDir").toBool()) continue;
        const QString path = row.value("path").toString();
        for (int j = i + 1; j < rows.size(); ++j) {
            const auto child = rows.at(j).toMap();
            if (child.value("depth").toInt() <= row.value("depth").toInt()) break;
            QVERIFY2(child.value("path").toString().startsWith(path + QLatin1Char('/')), qPrintable(path));
        }
    }
}

} // namespace

class ExportTreeTest : public QObject {
    Q_OBJECT
private slots:
    void forExportTreeDefaultsAndPrivacy();
    void exportTreeCurrentVersionClientJarFilter();
    void exportTreeReplacementCopyRejectedOnSave();
    void controllerTreeStateAndModes();
    void archiveFilesEmptyDirsAndPrivacy();
    void nestedJarTriStateAndManifestRules();
    void jarMissingIdsChangedAndIdentifyGating();
    void componentPlanForExportAndPatchConsent();
    void controllerPatchExportAndMissingCache();
    void exportSnapshotEmptyDirsAndTypeChanges();
    void exportSnapshotRejectsSymlinkSwap();
    void recursiveWriteLqjStillWalksDirectories();
};

void ExportTreeTest::forExportTreeDefaultsAndPrivacy()
{
    TreeCase tc;
    const auto instance = tc.makeInstance();
    QVERIFY2(instance.isValid(), qPrintable(tc.error));
    populateDefault(instance.directory);
    QString error;
    auto preview = packs::forExport(instance, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(preview.root, QDir::cleanPath(instance.directory));
    const auto &entries = preview.entries;
    auto entryOf = [&entries](const QString &path) -> const packs::Selection * {
        for (const auto &entry : entries)
            if (entry.file.path == path) return &entry;
        return nullptr;
    };
    auto require = [&entryOf](const QString &path) -> const packs::Selection & {
        const auto *entry = entryOf(path);
        Q_ASSERT(entry);
        return *entry;
    };
    // 泛化：把 entries 转成 QVariantList 以复用父序校验。
    QVariantList rows;
    for (int i = 0; i < entries.size(); ++i) {
        const auto &e = entries.at(i);
        rows.append(QVariantMap{{"index", i}, {"path", e.file.path}, {"depth", e.depth},
                                {"isDir", e.isDir}, {"isPatch", e.isPatch}});
    }
    verifyPreorder(rows);

    // 默认随包的配置类目录：目录与其普通子项（含隐藏文件、空目录）全部随包。
    for (const auto *dir : {"config", "defaultconfigs", "kubejs", "scripts", "resourcepacks", "shaderpacks"})
        QVERIFY2(require(dir).isDir && require(dir).selected && require(dir).mode == "bundle", dir);
    QCOMPARE(require("config").depth, 0);
    QVERIFY(require("config").selected);
    QCOMPARE(require("config").mode, QString("bundle"));
    QVERIFY(!require("config").partial);
    QVERIFY(require("config/配置.toml").selected);
    QCOMPARE(require("config/配置.toml").mode, QString("bundle"));
    QCOMPARE(require("config/配置.toml").depth, 1);
    QVERIFY(require("config/.hidden").selected);
    QCOMPARE(require("config/nested").mode, QString("bundle"));
    QVERIFY(require("config/nested/deep.toml").selected);
    QCOMPARE(require("config/nested/deep.toml").depth, 2);
    QVERIFY(require("config/empty").isDir);
    QVERIFY(require("config/empty").selected);
    QVERIFY(require("config/sub").isDir);
    QVERIFY(require("config/sub").selected);
    QVERIFY(!require("config/sub").hasUnsupported);

    // 默认不选：存档、截图、顶层普通文件与隐藏普通子项仍出现在树里，只是不导出。
    QVERIFY(require("saves").isDir);
    QVERIFY(!require("saves").selected);
    QCOMPARE(require("saves").mode, QString("exclude"));
    QVERIFY(!require("saves/world/level.dat").selected);
    QCOMPARE(require("saves/world/level.dat").mode, QString("exclude"));
    QVERIFY(require("saves/emptyworld").isDir);
    QVERIFY(!require("saves/emptyworld").selected);
    QVERIFY(!require("screenshots/shot.png").selected);
    QVERIFY(!require("options.txt").selected);
    QVERIFY(!require(".hidden-note").selected);
    QVERIFY(require(".hidden-dir").isDir);
    QVERIFY(!require(".hidden-dir").selected);
    QVERIFY(!require(".hidden-dir/inside.txt").selected);
    QVERIFY(require("emptytop").isDir);
    QVERIFY(!require("emptytop").selected);

    // mods 子树：启用的 .jar（含嵌套）是模组，默认仅写清单；.disabled 与其他文件是普通文件，默认不选。
    QVERIFY(require("mods").isDir);
    QVERIFY(!require("mods").selected);
    QVERIFY(!require("mods").partial);
    QCOMPARE(require("mods").mode, QString("manifest"));
    QVERIFY(require("mods/sample.jar").isMod);
    QCOMPARE(require("mods/sample.jar").mode, QString("manifest"));
    QVERIFY(!require("mods/sample.jar").selected);
    QCOMPARE(require("mods/sample.jar").depth, 1);
    QVERIFY(require("mods/nested").isDir);
    QCOMPARE(require("mods/nested").mode, QString("manifest"));
    QVERIFY(require("mods/nested/deep.jar").isMod);
    QCOMPARE(require("mods/nested/deep.jar").mode, QString("manifest"));
    QCOMPARE(require("mods/nested/deep.jar").depth, 2);
    QVERIFY(!require("mods/disabled.jar.disabled").isMod);
    QCOMPARE(require("mods/disabled.jar.disabled").mode, QString("exclude"));
    QVERIFY(!require("mods/readme.txt").isMod);
    QCOMPARE(require("mods/readme.txt").mode, QString("exclude"));
    QVERIFY(require("mods/nested/emptydir").isDir);
    QVERIFY(!require("mods/nested/emptydir").selected);

    // 顶层普通 .jar 不是模组路径：按普通文件默认不选。
    QVERIFY(!require("custom.jar").isMod);
    QVERIFY(!require("custom.jar").selected);
    QCOMPARE(require("custom.jar").mode, QString("exclude"));

    // 隐私与保留内容：任何层都不出现。
    const QStringList forbidden{"logs", "logs/latest.log", "crash-reports", "crash-reports/crash.txt",
                               ".launcher", "accounts.json", "authlib-injector.log", "usercache.json",
                               "launcher_profiles.json", "servers.dat_old", "natives", "natives/lib.so",
                               "libraries", "libraries/shared.jar", "versions", "versions/1.20.1/1.20.1.jar",
                               "assets", "assets/indexes/5.json", "config/accounts.json", "config/sub/logs",
                               "config/sub/logs/leak.log"};
    for (const auto &path : forbidden) QVERIFY2(!entryOf(path), qPrintable(path));
    for (const auto &entry : entries) {
        QVERIFY2(!entry.file.path.startsWith("mods/optifine"), qPrintable(entry.file.path));
        QVERIFY(!entry.isPatch);
        QVERIFY(entry.patchIndex < 0);
    }
    QVERIFY(preview.manifest.componentPlan.isEmpty());
    // 树里没有补丁行时第一行就是顶层树项（depth 0）。
    QVERIFY(!entries.isEmpty());
    QCOMPARE(entries.first().depth, 0);
}

void ExportTreeTest::exportTreeCurrentVersionClientJarFilter()
{
    TreeCase tc;
    // a1.2.6 这类老版本号不属于固定名或通用版本号规则，只有结合当前游戏版本才能识别它的客户端 JAR；
    // 导出树扫描必须与 writeLqj/parse 使用同一规则，否则它会在树里留到保存时才被拒绝。
    const QString oldId = QStringLiteral("a1.2.6");
    const QString oldVersion = tc.g.game + "/versions/" + oldId;
    put(oldVersion + "/" + oldId + ".jar", "abc");
    put(oldVersion + "/" + oldId + ".json", R"({"id":"a1.2.6","mainClass":"example.Main","arguments":{"game":["--version","${version_name}"],"jvm":["-cp","${classpath}"]},"javaVersion":{"majorVersion":17},"downloads":{"client":{"size":3}},"libraries":[{"downloads":{"artifact":{"path":"core.jar","size":3}}}],"assetIndex":{"id":"5"}})");
    InstanceRequest request;
    request.versionDirectory = oldVersion;
    request.name = QStringLiteral("旧版客户端过滤实例");
    request.javaExecutable = tc.g.java;
    request.group = QStringLiteral("测试");
    request.icon = QStringLiteral("applications-games");
    const auto instance = tc.store.create(request, &tc.error);
    QVERIFY2(instance.isValid(), qPrintable(tc.error));

    put(instance.directory + "/a1.2.6.jar", "client-bytes");
    put(instance.directory + "/a1.2.6-client.jar", "client-bytes");
    put(instance.directory + "/a1.2.6.jar.disabled", "client-disabled-bytes");
    put(instance.directory + "/minecraft-a1.2.6.jar", "prefixed-client-bytes");
    put(instance.directory + "/mods/a1.2.6-server.jar", "nested-server-bytes");
    put(instance.directory + "/mods/OptiFabric-1.20.1.jar", "optifabric-mod");
    put(instance.directory + "/config/optifine/options.txt", "optifine-options");
    put(instance.directory + "/resourcepacks/MyPack/optifine/color.properties", "pack-optifine-config");
    put(instance.directory + "/resourcepacks/MyPack/optifine/sky/world0.png", "pack-optifine-resource");

    QString error;
    auto preview = packs::forExport(instance, &error);
    QVERIFY2(error.size() == 0, qPrintable(error));
    QCOMPARE(preview.manifest.minecraft, oldId);
    auto rowAt = [&preview](const QString &path) -> const packs::Selection * {
        for (const auto &entry : preview.entries)
            if (entry.file.path == path) return &entry;
        return nullptr;
    };
    // 当前版本对应的客户端/服务端 JAR（含前缀名与改名成 .disabled 的同一文件）不在可选择树中。
    for (const auto *path : {"a1.2.6.jar", "a1.2.6-client.jar", "a1.2.6.jar.disabled",
                             "minecraft-a1.2.6.jar", "mods/a1.2.6-server.jar"})
        QVERIFY2(!rowAt(path), path);
    // 含 optifine 的配置/资源目录与 OptiFabric 等普通模组不因名称被误过滤，可正常选择。
    const packs::Selection *options = rowAt("config/optifine/options.txt");
    QVERIFY(options != nullptr);
    QVERIFY(options->selected);
    QCOMPARE(options->mode, QString("bundle"));
    for (const auto *path : {"resourcepacks/MyPack/optifine/color.properties",
                             "resourcepacks/MyPack/optifine/sky/world0.png"}) {
        const packs::Selection *entry = rowAt(path);
        QVERIFY2(entry != nullptr, path);
        QVERIFY2(entry->selected, path);
        QCOMPARE(entry->mode, QString("bundle"));
    }
    const packs::Selection *optiFabric = rowAt("mods/OptiFabric-1.20.1.jar");
    QVERIFY(optiFabric != nullptr);
    QVERIFY(optiFabric->isMod);
    QCOMPARE(optiFabric->mode, QString("manifest"));
    // 显式勾选 OptiFabric 随包后导出：树中可选与最终归档一致，客户端 JAR 不进入 data/。
    for (auto &entry : preview.entries) {
        if (entry.file.path == "mods/OptiFabric-1.20.1.jar") {
            entry.selected = true;
            entry.mode = QStringLiteral("bundle");
        }
    }
    const QString archive = tc.g.temp.filePath("current-version-filter.7z");
    error.clear();
    QVERIFY2(packs::exportSelected(preview, archive, {}, &error), qPrintable(error));
    Extracted ex;
    QVERIFY2(unpackAndParse(archive, &ex, &error), qPrintable(error));
    QCOMPARE(ex.manifest.minecraft, oldId);
    QCOMPARE(content(ex.root + "/data/config/optifine/options.txt"), QByteArray("optifine-options"));
    QCOMPARE(content(ex.root + "/data/resourcepacks/MyPack/optifine/color.properties"),
             QByteArray("pack-optifine-config"));
    QCOMPARE(content(ex.root + "/data/resourcepacks/MyPack/optifine/sky/world0.png"),
             QByteArray("pack-optifine-resource"));
    QCOMPARE(content(ex.root + "/data/mods/OptiFabric-1.20.1.jar"), QByteArray("optifabric-mod"));
    for (const auto *path : {"data/a1.2.6.jar", "data/a1.2.6-client.jar", "data/a1.2.6.jar.disabled",
                             "data/minecraft-a1.2.6.jar", "data/mods/a1.2.6-server.jar"})
        QVERIFY2(!QFileInfo::exists(ex.root + "/" + path), path);
}

void ExportTreeTest::exportTreeReplacementCopyRejectedOnSave()
{
    TreeCase tc;
    const auto instance = tc.makeInstance();
    QVERIFY2(instance.isValid(), qPrintable(tc.error));
    const QByteArray replacementBytes("replacement-bytes");
    const QString replacementHash = sha256Hex(replacementBytes);
    components::Plan plan;
    plan.versionDirectory = tc.g.version;
    plan.javaExecutable = tc.g.java;
    plan.minecraft = "1.20.1";
    plan.loader = "none";
    plan.replacement = replacementHash;
    plan.replacementName = QStringLiteral("替换核心.jar");
    plan.replacementEnabled = true;
    GameInstance withPlan = instance;
    withPlan.components = plan;

    put(instance.directory + "/config/keep.toml", "keep");
    put(instance.directory + "/config/renamed-replacement.bin", replacementBytes);
    QString error;
    auto preview = packs::forExport(withPlan, &error);
    QVERIFY2(error.size() == 0, qPrintable(error));
    bool sawCopy = false;
    for (const auto &entry : preview.entries)
        if (entry.file.path == "config/renamed-replacement.bin") sawCopy = true;
    QVERIFY(sawCopy);
    // 与已声明替换 JAR 同内容的改名副本不能随包：树里勾选后保存会被拒绝，与导入规则一致。
    error.clear();
    QVERIFY(!packs::exportSelected(preview, tc.g.temp.filePath("replacement-copy.7z"), {}, &error));
    QVERIFY2(error.contains(QStringLiteral("替换 JAR 的同内容文件不能随包")), qPrintable(error));
    // 取消勾选副本后可正常导出，副本不进入 data/。
    for (auto &entry : preview.entries) {
        if (entry.file.path == "config/renamed-replacement.bin") {
            entry.selected = false;
            entry.mode = QStringLiteral("exclude");
        }
    }
    error.clear();
    const QString archive = tc.g.temp.filePath("replacement-copy-ok.7z");
    QVERIFY2(packs::exportSelected(preview, archive, {}, &error), qPrintable(error));
    Extracted ex;
    QVERIFY2(unpackAndParse(archive, &ex, &error), qPrintable(error));
    QCOMPARE(content(ex.root + "/data/config/keep.toml"), QByteArray("keep"));
    QVERIFY(!QFileInfo::exists(ex.root + "/data/config/renamed-replacement.bin"));
}

void ExportTreeTest::controllerTreeStateAndModes()
{
    TreeCase tc;
    const auto instance = tc.makeInstance();
    QVERIFY2(instance.isValid(), qPrintable(tc.error));
    populateDefault(instance.directory);
    PackController controller;
    QVERIFY2(prepareTree(controller, instance.id), qPrintable(controller.error()));
    auto items = [&controller]() { return controller.exportItems(); };
    verifyPreorder(items());
    // 行字段齐全且类型正确。
    for (const auto &value : items()) {
        const auto row = value.toMap();
        QVERIFY(row.contains("path") && row.contains("depth") && row.contains("isDir") && row.contains("partial"));
        QVERIFY(row.contains("mode") && row.contains("isPatch") && row.contains("isMod") && row.contains("selected"));
        const auto mode = row.value("mode").toString();
        QVERIFY2(mode == "bundle" || mode == "manifest" || mode == "exclude", qPrintable(row.value("path").toString()));
        if (row.value("isPatch").toBool() || row.value("isDir").toBool()) {
            QVERIFY(!row.value("isMod").toBool());
        }
    }
    QCOMPARE(rowOf(items(), "config").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "mods").value("mode").toString(), QString("manifest"));
    QCOMPARE(rowOf(items(), "mods").value("partial").toBool(), false);
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("mode").toString(), QString("manifest"));

    // 取消一个配置子文件：祖先目录逐级半选，未选中的兄弟不被父目录带走。
    controller.selectExport(rowIndex(items(), "config/nested/deep.toml"), false);
    QCOMPARE(rowOf(items(), "config/nested/deep.toml").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "config/nested/deep.toml").value("mode").toString(), QString("exclude"));
    // nested 的唯一子项已不选：它自己整目录不选，不算半选；半选只出现在还有兄弟已选的 config。
    QCOMPARE(rowOf(items(), "config/nested").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "config/nested").value("partial").toBool(), false);
    QCOMPARE(rowOf(items(), "config/nested").value("mode").toString(), QString("exclude"));
    QCOMPARE(rowOf(items(), "config").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "config").value("partial").toBool(), true);
    QCOMPARE(rowOf(items(), "config").value("mode").toString(), QString("manifest"));

    // 重新勾选子目录：祖先全部随包。
    controller.selectExport(rowIndex(items(), "config/nested"), true);
    QCOMPARE(rowOf(items(), "config/nested").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "config/nested").value("partial").toBool(), false);
    QCOMPARE(rowOf(items(), "config/nested/deep.toml").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "config").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "config").value("partial").toBool(), false);

    // 取消整个目录：普通文件与空目录都不导出；再勾选整个目录递归随包。
    controller.selectExport(rowIndex(items(), "config"), false);
    QCOMPARE(rowOf(items(), "config").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "config").value("partial").toBool(), false);
    QCOMPARE(rowOf(items(), "config").value("mode").toString(), QString("exclude"));
    QCOMPARE(rowOf(items(), "config/配置.toml").value("mode").toString(), QString("exclude"));
    QCOMPARE(rowOf(items(), "config/empty").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "config/nested").value("selected").toBool(), false);
    controller.selectExport(rowIndex(items(), "config"), true);
    QCOMPARE(rowOf(items(), "config").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "config/empty").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "config/.hidden").value("selected").toBool(), true);

    // mods 目录：整目录随包只包含启用的 .jar；.disabled、其他文件与 mods 内空目录仍不导出。
    controller.setExportMode(rowIndex(items(), "mods"), "bundle");
    QCOMPARE(rowOf(items(), "mods").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "mods").value("partial").toBool(), false);
    QCOMPARE(rowOf(items(), "mods").value("mode").toString(), QString("bundle"));
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("mode").toString(), QString("bundle"));
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "mods/nested/deep.jar").value("mode").toString(), QString("bundle"));
    QCOMPARE(rowOf(items(), "mods/nested").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "mods/disabled.jar.disabled").value("mode").toString(), QString("exclude"));
    QCOMPARE(rowOf(items(), "mods/disabled.jar.disabled").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "mods/readme.txt").value("mode").toString(), QString("exclude"));
    QCOMPARE(rowOf(items(), "mods/nested/emptydir").value("selected").toBool(), false);
    // 取消勾选 mods：JAR 恢复仅写清单，显式排除与普通文件保持不导出。
    controller.selectExport(rowIndex(items(), "mods"), false);
    QCOMPARE(rowOf(items(), "mods").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "mods").value("partial").toBool(), false);
    QCOMPARE(rowOf(items(), "mods").value("mode").toString(), QString("manifest"));
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("mode").toString(), QString("manifest"));
    QCOMPARE(rowOf(items(), "mods/nested/deep.jar").value("mode").toString(), QString("manifest"));
    QCOMPARE(rowOf(items(), "mods/nested").value("mode").toString(), QString("manifest"));
    QCOMPARE(rowOf(items(), "mods/disabled.jar.disabled").value("mode").toString(), QString("exclude"));

    // 单个 JAR：勾选=随包，取消=恢复清单；明确排除后保持排除。
    controller.selectExport(rowIndex(items(), "mods/sample.jar"), true);
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("mode").toString(), QString("bundle"));
    QCOMPARE(rowOf(items(), "mods").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "mods").value("partial").toBool(), true);
    QCOMPARE(rowOf(items(), "mods").value("mode").toString(), QString("manifest"));
    controller.setExportMode(rowIndex(items(), "mods/sample.jar"), "exclude");
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("mode").toString(), QString("exclude"));
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "mods").value("partial").toBool(), false);
    QCOMPARE(rowOf(items(), "mods").value("mode").toString(), QString("manifest"));
    controller.selectExport(rowIndex(items(), "mods/sample.jar"), false);
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("mode").toString(), QString("exclude"));
    controller.setExportMode(rowIndex(items(), "mods/sample.jar"), "manifest");
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("mode").toString(), QString("manifest"));
    // 嵌套目录勾选/取消。
    controller.selectExport(rowIndex(items(), "mods/nested"), true);
    QCOMPARE(rowOf(items(), "mods/nested/deep.jar").value("mode").toString(), QString("bundle"));
    QCOMPARE(rowOf(items(), "mods/nested").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "mods").value("partial").toBool(), true);
    controller.selectExport(rowIndex(items(), "mods/nested"), false);
    QCOMPARE(rowOf(items(), "mods/nested/deep.jar").value("mode").toString(), QString("manifest"));
    QCOMPARE(rowOf(items(), "mods/nested").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "mods/nested").value("partial").toBool(), false);
    QCOMPARE(rowOf(items(), "mods").value("partial").toBool(), false);
    QCOMPARE(rowOf(items(), "mods").value("mode").toString(), QString("manifest"));

    // 显式排除在「取消勾选目录」时保持排除，不悄悄改回清单。
    controller.setExportMode(rowIndex(items(), "mods/nested/deep.jar"), "exclude");
    controller.selectExport(rowIndex(items(), "mods/sample.jar"), true);
    controller.selectExport(rowIndex(items(), "mods"), false);
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("mode").toString(), QString("manifest"));
    QCOMPARE(rowOf(items(), "mods/nested/deep.jar").value("mode").toString(), QString("exclude"));
    QCOMPARE(rowOf(items(), "mods").value("mode").toString(), QString("manifest"));

    // 全选：所有可随包项（目录递归、模组减法：mods 内 .disabled 与其它文件、空目录不随全选）。
    controller.selectAllExport(true);
    QCOMPARE(rowOf(items(), "config").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "config/empty").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "saves").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "saves/emptyworld").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "saves/world/level.dat").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "emptytop").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), ".hidden-note").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "options.txt").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "custom.jar").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "mods").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "mods").value("partial").toBool(), false);
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("mode").toString(), QString("bundle"));
    QCOMPARE(rowOf(items(), "mods/nested/deep.jar").value("mode").toString(), QString("bundle"));
    QCOMPARE(rowOf(items(), "mods/disabled.jar.disabled").value("mode").toString(), QString("exclude"));
    QCOMPARE(rowOf(items(), "mods/readme.txt").value("mode").toString(), QString("exclude"));
    QCOMPARE(rowOf(items(), "mods/nested/emptydir").value("selected").toBool(), false);

    // 全不选：普通文件不导出；JAR 恢复仅写清单；目录半选清空。
    controller.selectAllExport(false);
    QCOMPARE(rowOf(items(), "config").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "config/empty").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "saves/world/level.dat").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "options.txt").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "mods").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "mods").value("partial").toBool(), false);
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("mode").toString(), QString("manifest"));
    QCOMPARE(rowOf(items(), "mods/nested/deep.jar").value("mode").toString(), QString("manifest"));
    QCOMPARE(rowOf(items(), "mods/disabled.jar.disabled").value("mode").toString(), QString("exclude"));
    // 行索引与路径在批量操作后保持稳定。
    verifyPreorder(items());
}

void ExportTreeTest::archiveFilesEmptyDirsAndPrivacy()
{
    TreeCase tc;
    const auto instance = tc.makeInstance();
    QVERIFY2(instance.isValid(), qPrintable(tc.error));
    populateDefault(instance.directory);
    // 符号链接：不跟随、不导出；只含链接的目录不能按空目录整体随包。
    const QString outside = tc.g.temp.filePath("outside-secret.txt");
    put(outside, "outside-secret-data");
    QVERIFY(QDir().mkpath(instance.directory + "/config/linkonly"));
    const bool symlinkOk = QFile::link(outside, instance.directory + "/config/link.txt")
        && QFile::link(outside, instance.directory + "/config/linkonly/leak.txt");
    PackController controller;
    QVERIFY2(prepareTree(controller, instance.id), qPrintable(controller.error()));
    auto items = [&controller]() { return controller.exportItems(); };
    if (symlinkOk) {
        QVERIFY(rowIndex(items(), "config/link.txt") < 0);
        QVERIFY(rowIndex(items(), "config/linkonly/leak.txt") < 0);
        QCOMPARE(rowOf(items(), "config/linkonly").value("isDir").toBool(), true);
    }
    // 所有 mods 解禁项明确排除，避免缺来源 ID；并测试排除后无需 ID 即可导出。
    for (const auto &value : items()) {
        const auto row = value.toMap();
        if (row.value("isMod").toBool()) controller.setExportMode(row.value("index").toInt(), "exclude");
    }
    QCOMPARE(rowOf(items(), "mods").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "mods").value("mode").toString(), QString("exclude"));
    // 取消单个配置子文件：配置目录半选，父目录不能把未选中的文件带进包。
    controller.selectExport(rowIndex(items(), "config/配置.toml"), false);
    QCOMPARE(rowOf(items(), "config").value("partial").toBool(), true);
    // 选中空目录（顶层与 saves 内各一），未选中的空目录不导出。
    controller.selectExport(rowIndex(items(), "emptytop"), true);
    controller.selectExport(rowIndex(items(), "saves/emptyworld"), true);
    QCOMPARE(rowOf(items(), "emptytop").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "saves").value("partial").toBool(), true);
    QCOMPARE(rowOf(items(), "saves").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "saves/world/level.dat").value("selected").toBool(), false);

    const QString archive = tc.g.temp.filePath("tree-files.7z");
    QVERIFY2(exportPackTo(controller, archive), qPrintable(controller.error()));
    QVERIFY(QFileInfo(archive).isFile());
    Extracted ex;
    QString parseError;
    QVERIFY2(unpackAndParse(archive, &ex, &parseError), qPrintable(parseError));
    auto exists = [&ex](const QString &relative) { return QFileInfo::exists(ex.root + "/" + relative); };
    const QStringList present{"data/config/.hidden", "data/config/nested/deep.toml",
                              "data/defaultconfigs/defaults.toml", "data/kubejs/startup.js",
                              "data/scripts/main.js", "data/resourcepacks/pack.zip",
                              "data/shaderpacks/shader.zip", "data/emptytop", "data/saves/emptyworld"};
    for (const auto &path : present) QVERIFY2(exists(path), qPrintable(path));
    QVERIFY(QFileInfo(ex.root + "/data/config/empty").isDir());
    QVERIFY(QFileInfo(ex.root + "/data/config/sub").isDir());
    QVERIFY(QFileInfo(ex.root + "/data/emptytop").isDir());
    QVERIFY(QFileInfo(ex.root + "/data/saves/emptyworld").isDir());
    QCOMPARE(content(ex.root + "/data/config/nested/deep.toml"), QByteArray("deep-config"));
    QCOMPARE(content(ex.root + "/data/config/.hidden"), QByteArray("hidden-config"));
    QCOMPARE(content(ex.root + "/data/defaultconfigs/defaults.toml"), QByteArray("defaults-data"));
    const QStringList absent{"data/config/配置.toml", "data/saves/world/level.dat",
                             "data/saves/world", "data/config/accounts.json", "data/config/sub/logs",
                             "data/config/link.txt", "data/config/linkonly", "data/config/linkonly/leak.txt",
                             "data/logs", "data/logs/latest.log", "data/crash-reports", "data/.launcher",
                             "data/accounts.json", "data/authlib-injector.log", "data/usercache.json",
                             "data/launcher_profiles.json", "data/servers.dat_old", "data/natives",
                             "data/libraries", "data/versions", "data/assets", "data/custom.jar",
                             "data/options.txt", "data/.hidden-note", "data/.hidden-dir",
                             "data/screenshots", "data/mods", "data/mods/sample.jar",
                             "data/mods/disabled.jar.disabled", "data/mods/readme.txt",
                             "data/mods/nested/emptydir", "data/.lqj-patches"};
    for (const auto &path : absent) QVERIFY2(!exists(path), qPrintable(path));
    // 旧包兼容：没有组件时 game.txt 仍是原来的三行，不写 components=；mods.txt 为空。
    QCOMPARE(content(ex.root + "/game.txt"), QByteArray("minecraft=1.20.1\nloader=none\nloaderVersion=\n"));
    QCOMPARE(content(ex.root + "/mods.txt"), QByteArray());
    QVERIFY(ex.manifest.componentPlan.isEmpty());
    QCOMPARE(ex.manifest.minecraft, QString("1.20.1"));
    QCOMPARE(ex.manifest.loader, QString("none"));
    QCOMPARE(content(ex.root + "/version.txt"), QByteArray("2.0.0\n"));
    QVERIFY(content(ex.root + "/name.txt").contains("name=导出树测试\n"));
    // 数据记录：只有随包的普通文件；没有任何模组或组件记录。
    for (const auto &file : ex.manifest.files) {
        QVERIFY2(file.componentKind.isEmpty(), qPrintable(file.path));
        QVERIFY2(file.source.size() > 0, qPrintable(file.path));
        QVERIFY2(!file.path.startsWith("mods/"), qPrintable(file.path));
    }
}

void ExportTreeTest::nestedJarTriStateAndManifestRules()
{
    TreeCase tc;
    const auto instance = tc.makeInstance();
    QVERIFY2(instance.isValid(), qPrintable(tc.error));
    put(instance.directory + "/mods/bundled/nested.jar", "bundle-mod-bytes");
    put(instance.directory + "/mods/manifest/nested.jar", "manifest-mod-bytes");
    put(instance.directory + "/mods/excluded/nested.jar", "excluded-mod-bytes");
    put(instance.directory + "/mods/disabled.jar.disabled", "disabled-bytes");
    put(instance.directory + "/mods/readme.txt", "readme-bytes");
    put(instance.directory + "/config/keep.toml", "keep");
    PackController controller;
    QVERIFY2(prepareTree(controller, instance.id), qPrintable(controller.error()));
    auto items = [&controller]() { return controller.exportItems(); };
    // 嵌套 JAR 三态：随包 / 仅清单（含来源 ID）/ 排除；.disabled 与其它文件为普通文件。
    QCOMPARE(rowOf(items(), "mods/bundled/nested.jar").value("isMod").toBool(), true);
    QCOMPARE(rowOf(items(), "mods/manifest/nested.jar").value("isMod").toBool(), true);
    QCOMPARE(rowOf(items(), "mods/excluded/nested.jar").value("isMod").toBool(), true);
    QCOMPARE(rowOf(items(), "mods/disabled.jar.disabled").value("isMod").toBool(), false);
    QCOMPARE(rowOf(items(), "mods").value("mode").toString(), QString("manifest"));
    controller.selectExport(rowIndex(items(), "mods/bundled/nested.jar"), true);
    controller.setModIds(rowIndex(items(), "mods/manifest/nested.jar"), "curseforge", "123", "456");
    controller.setExportMode(rowIndex(items(), "mods/excluded/nested.jar"), "exclude");
    QCOMPARE(rowOf(items(), "mods/bundled/nested.jar").value("mode").toString(), QString("bundle"));
    QCOMPARE(rowOf(items(), "mods/bundled").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "mods/manifest").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "mods/manifest").value("mode").toString(), QString("manifest"));
    QCOMPARE(rowOf(items(), "mods/excluded").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "mods/excluded").value("mode").toString(), QString("exclude"));
    QCOMPARE(rowOf(items(), "mods").value("selected").toBool(), false);
    QCOMPARE(rowOf(items(), "mods").value("partial").toBool(), true);
    QCOMPARE(rowOf(items(), "mods/manifest/nested.jar").value("projectId").toString(), QString("123"));
    QCOMPARE(rowOf(items(), "mods/manifest/nested.jar").value("versionId").toString(), QString("456"));

    const QString archive = tc.g.temp.filePath("nested-jars.7z");
    QVERIFY2(exportPackTo(controller, archive), qPrintable(controller.error()));
    Extracted ex;
    QString parseError;
    QVERIFY2(unpackAndParse(archive, &ex, &parseError), qPrintable(parseError));
    auto exists = [&ex](const QString &relative) { return QFileInfo::exists(ex.root + "/" + relative); };
    // 随包文件进 data/，不进 mods.txt；仅清单模组只在 mods.txt；排除项两处都没有。
    QVERIFY(exists("data/mods/bundled/nested.jar"));
    QCOMPARE(content(ex.root + "/data/mods/bundled/nested.jar"), QByteArray("bundle-mod-bytes"));
    QVERIFY(!exists("data/mods/manifest/nested.jar"));
    QVERIFY(!exists("data/mods/excluded/nested.jar"));
    QVERIFY(!exists("data/mods/disabled.jar.disabled"));
    QVERIFY(!exists("data/mods/readme.txt"));
    QVERIFY(exists("data/config/keep.toml"));
    const QByteArray modsText = content(ex.root + "/mods.txt");
    const QList<QByteArray> records = modsText.trimmed().split('\n');
    QCOMPARE(records.size(), 1);
    const QJsonObject record = QJsonDocument::fromJson(records.first()).object();
    QCOMPARE(record.value("path").toString(), QString("mods/manifest/nested.jar"));
    QCOMPARE(record.value("platform").toString(), QString("curseforge"));
    QCOMPARE(record.value("projectId").toString(), QString("123"));
    QCOMPARE(record.value("versionId").toString(), QString("456"));
    QVERIFY(!modsText.contains("bundled"));
    QVERIFY(!modsText.contains("excluded"));
    QVERIFY(!modsText.contains("disabled"));
    QVERIFY(!modsText.contains("http"));
    // 解析结果：随包模组是本地记录，仅清单模组是远程记录，互不重复，也没有组件记录。
    int localMods = 0, remoteMods = 0;
    for (const auto &file : ex.manifest.files) {
        if (file.path == "mods/bundled/nested.jar") {
            ++localMods;
            QVERIFY(!file.source.isEmpty());
            QVERIFY(file.componentKind.isEmpty());
            QVERIFY(file.source.startsWith("data/"));
        } else if (file.path == "mods/manifest/nested.jar") {
            ++remoteMods;
            QVERIFY(file.source.isEmpty());
            QCOMPARE(file.platform, QString("curseforge"));
        } else if (file.path.startsWith("mods/")) {
            QFAIL(qPrintable(QStringLiteral("不应出现模组记录：") + file.path));
        }
    }
    QCOMPARE(localMods, 1);
    QCOMPARE(remoteMods, 1);
    // 作者勾选随包优先：给随包 JAR 也填上来源 ID 后重新导出，仍然只随包、不写清单。
    controller.setModIds(rowIndex(items(), "mods/bundled/nested.jar"), "modrinth", "proj", "ver");
    const QString archive2 = tc.g.temp.filePath("nested-jars-2.7z");
    QVERIFY2(exportPackTo(controller, archive2), qPrintable(controller.error()));
    Extracted ex2;
    QVERIFY2(unpackAndParse(archive2, &ex2, &parseError), qPrintable(parseError));
    QVERIFY(QFileInfo::exists(ex2.root + "/data/mods/bundled/nested.jar"));
    const QByteArray modsText2 = content(ex2.root + "/mods.txt");
    QCOMPARE(modsText2.trimmed().split('\n').size(), 1);
    QVERIFY(!modsText2.contains("bundled/nested.jar"));
    int bundledCount = 0;
    for (const auto &file : ex2.manifest.files)
        if (file.path == "mods/bundled/nested.jar") { ++bundledCount; QVERIFY(!file.source.isEmpty()); }
    QCOMPARE(bundledCount, 1);
}

void ExportTreeTest::jarMissingIdsChangedAndIdentifyGating()
{
    TreeCase tc;
    const auto instance = tc.makeInstance();
    QVERIFY2(instance.isValid(), qPrintable(tc.error));
    put(instance.directory + "/mods/sample.jar", "sample-bytes");
    put(instance.directory + "/mods/other.jar", "other-bytes");
    put(instance.directory + "/config/keep.toml", "keep");
    PackController controller;
    QVERIFY2(prepareTree(controller, instance.id), qPrintable(controller.error()));
    auto items = [&controller]() { return controller.exportItems(); };
    const QString archive = tc.g.temp.filePath("missing-ids.7z");
    // 未勾选的 JAR 没有来源 ID 且未排除：必须报错，不生成压缩包。
    QVERIFY(controller.exportPack(QUrl::fromLocalFile(archive).toString(), QStringLiteral("包"), QString(),
                                  QString(), QStringLiteral("1.0.0")));
    QVERIFY(waitIdle(controller));
    QVERIFY2(controller.error().contains(QStringLiteral("未锁定来源")), qPrintable(controller.error()));
    QVERIFY2(controller.error().contains(QStringLiteral("mods/sample.jar"))
                 || controller.error().contains(QStringLiteral("mods/other.jar")),
             qPrintable(controller.error()));
    QVERIFY(!QFileInfo::exists(archive));
    // 只给一个 JAR 填 ID，另一个仍缺：仍然报错并指出缺的那个。
    controller.setModIds(rowIndex(items(), "mods/sample.jar"), "curseforge", "1", "2");
    QVERIFY(controller.exportPack(QUrl::fromLocalFile(archive).toString(), QStringLiteral("包"), QString(),
                                  QString(), QStringLiteral("1.0.0")));
    QVERIFY(waitIdle(controller));
    QVERIFY2(controller.error().contains(QStringLiteral("mods/other.jar")), qPrintable(controller.error()));
    QVERIFY(!QFileInfo::exists(archive));
    // 识别只对 manifest 模式启用：随包与排除的 JAR 即使缺 ID 也不会触发识别/报错。
    controller.setModIds(rowIndex(items(), "mods/sample.jar"), "curseforge", "1", "2");
    controller.selectExport(rowIndex(items(), "mods/other.jar"), true);
    controller.setExportMode(rowIndex(items(), "mods/sample.jar"), "exclude");
    // 现在只剩 other.jar 随包、sample.jar 排除：没有需要识别的清单模组。
    QVERIFY(controller.identifyMods());
    QVERIFY(waitIdle(controller));
    QVERIFY2(controller.error().isEmpty(), qPrintable(controller.error()));
    QVERIFY2(controller.status().contains(QStringLiteral("已识别 0 个，0 个")), qPrintable(controller.status()));
    QVERIFY(rowOf(items(), "mods/other.jar").value("error").toString().isEmpty());
    QVERIFY(rowOf(items(), "mods/sample.jar").value("error").toString().isEmpty());
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("mode").toString(), QString("exclude"));
    QCOMPARE(rowOf(items(), "mods/other.jar").value("mode").toString(), QString("bundle"));
    QVERIFY2(exportPackTo(controller, archive), qPrintable(controller.error()));
    QVERIFY(QFileInfo::exists(archive));

    // 模组在预览后被改动：清单模组哈希与记录不一致时拒绝导出。
    const QByteArray savedBytes = QByteArray("sample-bytes");
    const QString savedLine = QStringLiteral("{\"platform\":\"curseforge\",\"projectId\":\"1\",\"versionId\":\"2\",\"path\":\"mods/sample.jar\",\"sha256\":\"%1\",\"size\":%2}")
        .arg(sha256Hex(savedBytes)).arg(savedBytes.size());
    put(instance.directory + "/.launcher/pack.json", QJsonDocument(QJsonObject{
        {"version", "1.0.0"}, {"description", ""}, {"mods", QJsonObject{{"mods/sample.jar", savedLine}}}}).toJson(QJsonDocument::Compact));
    QVERIFY2(prepareTree(controller, instance.id), qPrintable(controller.error()));
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("projectId").toString(), QString("1"));
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("platform").toString(), QString("curseforge"));
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("mode").toString(), QString("manifest"));
    controller.setExportMode(rowIndex(items(), "mods/other.jar"), "exclude");
    put(instance.directory + "/mods/sample.jar", "sample-bytes-changed");
    const QString archive3 = tc.g.temp.filePath("changed-jar.7z");
    QVERIFY(controller.exportPack(QUrl::fromLocalFile(archive3).toString(), QStringLiteral("包"), QString(),
                                  QString(), QStringLiteral("1.0.0")));
    QVERIFY(waitIdle(controller));
    QVERIFY2(controller.error().contains(QStringLiteral("模组已变化")), qPrintable(controller.error()));
    QVERIFY(!QFileInfo::exists(archive3));
    QVERIFY(!QFileInfo::exists(archive3));
}

void ExportTreeTest::componentPlanForExportAndPatchConsent()
{
    TreeCase tc;
    const auto instance = tc.makeInstance();
    QVERIFY2(instance.isValid(), qPrintable(tc.error));
    put(instance.directory + "/mods/sample.jar", "sample-bytes");
    put(instance.directory + "/mods/combo-managed.jar", "managed-combo-bytes");
    put(instance.directory + "/mods/OptiFine_1.20.1_HD_U_I6.jar", "optifine-binary-bytes");
    put(instance.directory + "/config/keep.toml", "keep");
    const QByteArray patchBytes1 = QByteArray("patch-one-bytes");
    const QByteArray patchBytes2 = QByteArray("patch-two-bytes");
    const QByteArray patchBytes3 = QByteArray("patch-three-bytes");
    const QString h1 = sha256Hex(patchBytes1);
    const QString h2 = sha256Hex(patchBytes2);
    const QString h3 = sha256Hex(patchBytes3);
    const QString rh = sha256Hex("replacement-bytes");

    components::Plan plan;
    plan.versionDirectory = tc.g.version;
    plan.javaExecutable = tc.g.java;
    plan.minecraft = "1.20.1";
    plan.loader = "none";
    plan.lwjgl = "3.3.2";
    plan.optiFine = "HD_U_I6";
    plan.optiFineMod = "combo-managed.jar";
    plan.optiFineHash = sha256Hex("managed-combo-bytes");
    plan.patches = {components::Patch{h1, QStringLiteral("补丁一.jar"), true},
                    components::Patch{h2, QStringLiteral("补丁 二.jar"), false},
                    components::Patch{h3, QStringLiteral("补丁一.jar"), true}};
    plan.replacement = rh;
    plan.replacementName = QStringLiteral("替换核心.jar");
    plan.replacementEnabled = true;
    GameInstance withPlan = instance;
    withPlan.components = plan;

    QString error;
    auto preview = packs::forExport(withPlan, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    const auto &entries = preview.entries;
    // 补丁是扁平先序最前面的独立行：默认不选、不随包，替换与 OptiFine 不产生可打包行。
    QVERIFY(entries.size() >= 3);
    for (int i = 0; i < 3; ++i) {
        const auto &row = entries.at(i);
        QVERIFY2(row.isPatch, qPrintable(QString::number(i)));
        QCOMPARE(row.depth, 0);
        QVERIFY(!row.isDir);
        QVERIFY(!row.isMod);
        QVERIFY(!row.selected);
        QCOMPARE(row.mode, QString("exclude"));
        QCOMPARE(row.file.componentKind, QString("patch"));
        QVERIFY(!row.file.required);
        QCOMPARE(row.patchIndex, i);
        QVERIFY(row.file.source.isEmpty()); // 不泄露缓存绝对路径
    }
    QCOMPARE(entries.at(0).file.path, QString(".lqj-patches/%1.jar").arg(h1));
    QCOMPARE(entries.at(0).file.title, QString("补丁一.jar"));
    QCOMPARE(entries.at(0).file.sha256, h1);
    QCOMPARE(entries.at(1).file.title, QString("补丁 二.jar"));
    QCOMPARE(entries.at(2).file.title, QString("补丁一.jar"));
    auto rowAt = [&entries](const QString &path) -> const packs::Selection * {
        for (const auto &entry : entries)
            if (entry.file.path == path) return &entry;
        return nullptr;
    };
    // 受管组合 OptiFine 模组与 OptiFine 二进制既不是模组行，也不会被当成普通文件随包。
    QVERIFY(!rowAt("mods/combo-managed.jar"));
    QVERIFY(!rowAt("mods/OptiFine_1.20.1_HD_U_I6.jar"));
    QVERIFY(rowAt("mods/sample.jar"));
    QCOMPARE(rowAt("mods/sample.jar")->mode, QString("manifest"));
    // 组件元数据：LQJ 紧凑 JSON，字段可选；不写本机绝对路径；名字合法化且去重。
    QVERIFY(!preview.manifest.componentPlan.isEmpty());
    const QJsonObject planObject = QJsonDocument::fromJson(preview.manifest.componentPlan.toUtf8()).object();
    QCOMPARE(planObject.value("schema").toInt(), 1);
    QCOMPARE(planObject.value("lwjgl").toString(), QString("3.3.2"));
    QCOMPARE(planObject.value("optiFine").toString(), QString("HD_U_I6"));
    const QJsonArray patchArray = planObject.value("patches").toArray();
    QCOMPARE(patchArray.size(), 3);
    QCOMPARE(patchArray.at(0).toObject().value("name").toString(), QString("补丁一.jar"));
    QCOMPARE(patchArray.at(1).toObject().value("name").toString(), h2 + ".jar");
    QCOMPARE(patchArray.at(2).toObject().value("name").toString(), h3 + ".jar");
    QCOMPARE(patchArray.at(0).toObject().value("hash").toString(), h1);
    QCOMPARE(patchArray.at(0).toObject().value("enabled").toBool(), true);
    QCOMPARE(patchArray.at(1).toObject().value("enabled").toBool(), false);
    QCOMPARE(patchArray.at(0).toObject().value("bundled").toBool(), false);
    QCOMPARE(patchArray.at(1).toObject().value("bundled").toBool(), false);
    const QJsonObject replacement = planObject.value("replacement").toObject();
    QCOMPARE(replacement.value("hash").toString(), rh);
    QCOMPARE(replacement.value("name").toString(), QString("替换核心.jar"));
    QCOMPARE(replacement.value("enabled").toBool(), true);
    QVERIFY(!replacement.contains("bundled"));
    QVERIFY(!preview.manifest.componentPlan.contains(tc.g.temp.path()));
    QVERIFY(!preview.manifest.componentPlan.contains("http"));
    QVERIFY(!preview.manifest.componentPlan.contains("versionDirectory"));
    QVERIFY(!preview.manifest.componentPlan.contains("javaExecutable"));
    // 补丁默认不选：直接导出只写元数据，替换与 OptiFine 只写元数据、绝不随包。
    for (auto &row : preview.entries) {
        if (row.isMod || row.file.path == "mods/OptiFine_1.20.1_HD_U_I6.jar") {
            row.selected = false;
            row.mode = QStringLiteral("exclude");
        }
    }
    put(instance.directory + "/.launcher/components/blobs/" + h1 + ".jar", patchBytes1);
    put(instance.directory + "/.launcher/components/blobs/" + h2 + ".jar", patchBytes2);
    const QString metadataArchive = tc.g.temp.filePath("components-metadata.7z");
    QVERIFY2(packs::exportSelected(preview, metadataArchive, {}, &error), qPrintable(error));
    {
        Extracted ex;
        QVERIFY2(unpackAndParse(metadataArchive, &ex, &error), qPrintable(error));
        QVERIFY(!QFileInfo::exists(ex.root + "/data/.lqj-patches"));
        QVERIFY(!QFileInfo::exists(ex.root + "/data/mods"));
        QVERIFY(!QFileInfo::exists(ex.root + "/data/替换核心.jar"));
        QVERIFY(!QFileInfo::exists(ex.root + "/data/combo-managed.jar"));
        const QByteArray gameText = content(ex.root + "/game.txt");
        QVERIFY(gameText.startsWith("minecraft=1.20.1\nloader=none\nloaderVersion=\n"));
        const QList<QByteArray> lines = gameText.split('\n');
        QCOMPARE(lines.size(), 5); // 三行原字段 + components= + 末尾空串
        QVERIFY(lines.at(3).startsWith("components="));
        const QJsonObject parsed = QJsonDocument::fromJson(lines.at(3).mid(11)).object();
        QCOMPARE(parsed.value("lwjgl").toString(), QString("3.3.2"));
        QCOMPARE(parsed.value("optiFine").toString(), QString("HD_U_I6"));
        QCOMPARE(parsed.value("patches").toArray().size(), 3);
        QCOMPARE(parsed.value("replacement").toObject().value("hash").toString(), rh);
        QVERIFY(!gameText.contains(tc.g.temp.path().toUtf8()));
        for (const auto &file : ex.manifest.files) {
            QVERIFY2(file.componentKind != "patch", qPrintable(file.path));
            QVERIFY2(!file.path.startsWith(".lqj-patches/"), qPrintable(file.path));
        }
    }
    // 作者确认可分发：只勾选补丁 1 与 2 随包；补丁 3 不勾选，其缓存文件不存在也不影响导出。
    preview.entries[0].selected = true;
    preview.entries[0].mode = "bundle";
    preview.entries[1].selected = true;
    preview.entries[1].mode = "bundle";
    const QString bundleArchive = tc.g.temp.filePath("components-bundled.7z");
    error.clear();
    QVERIFY2(packs::exportSelected(preview, bundleArchive, {}, &error), qPrintable(error));
    {
        Extracted ex;
        QVERIFY2(unpackAndParse(bundleArchive, &ex, &error), qPrintable(error));
        QVERIFY(QFileInfo(ex.root + "/data/.lqj-patches/" + h1 + ".jar").isFile());
        QVERIFY(QFileInfo(ex.root + "/data/.lqj-patches/" + h2 + ".jar").isFile());
        QVERIFY(!QFileInfo::exists(ex.root + "/data/.lqj-patches/" + h3 + ".jar"));
        QCOMPARE(content(ex.root + "/data/.lqj-patches/" + h1 + ".jar"), patchBytes1);
        QCOMPARE(content(ex.root + "/data/.lqj-patches/" + h2 + ".jar"), patchBytes2);
        // 替换 JAR、OptiFine 二进制、原版核心与探针都不随包。
        QVERIFY(!QFileInfo::exists(ex.root + "/data/mods"));
        QVERIFY(!QFileInfo::exists(ex.root + "/data/替换核心.jar"));
        QVERIFY(!QFileInfo::exists(ex.root + "/data/OptiFine_1.20.1_HD_U_I6.jar"));
        const QJsonObject parsed = QJsonDocument::fromJson(ex.manifest.componentPlan.toUtf8()).object();
        const QJsonArray patches = parsed.value("patches").toArray();
        QCOMPARE(patches.size(), 3);
        QCOMPARE(patches.at(0).toObject().value("bundled").toBool(), true);
        QCOMPARE(patches.at(1).toObject().value("bundled").toBool(), true);
        QCOMPARE(patches.at(1).toObject().value("name").toString(), h2 + ".jar");
        QCOMPARE(patches.at(1).toObject().value("enabled").toBool(), false);
        QCOMPARE(patches.at(2).toObject().value("bundled").toBool(), false);
        // 解析后随包补丁是 source 非空的普通记录：path=.lqj-patches/<hash>.jar，且是 patch 组件。
        int patchRecords = 0;
        for (const auto &file : ex.manifest.files) {
            if (file.componentKind != "patch") continue;
            ++patchRecords;
            QVERIFY(file.path.startsWith(".lqj-patches/"));
            QVERIFY(!file.source.isEmpty());
            QCOMPARE(file.sha256, file.path.mid(13, 64));
            QVERIFY(file.source.endsWith(file.path));
        }
        QCOMPARE(patchRecords, 2);
        QVERIFY(ex.manifest.componentPlan.contains("\"bundled\":true"));
    }
    // 勾选缺少缓存文件的补丁：导出失败并说明原因，不留下压缩包。
    auto preview2 = packs::forExport(withPlan, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    for (auto &row : preview2.entries) {
        if (row.isMod) { row.selected = false; row.mode = QStringLiteral("exclude"); }
    }
    QVERIFY(preview2.entries.size() >= 3);
    preview2.entries[2].selected = true;
    preview2.entries[2].mode = "bundle";
    const QString missingArchive = tc.g.temp.filePath("components-missing.7z");
    error.clear();
    QVERIFY(!packs::exportSelected(preview2, missingArchive, {}, &error));
    QVERIFY2(error.contains(QStringLiteral("补丁缓存文件缺失")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(missingArchive));
}

void ExportTreeTest::controllerPatchExportAndMissingCache()
{
    TreeCase tc;
    const auto instance = tc.makeInstance();
    QVERIFY2(instance.isValid(), qPrintable(tc.error));
    put(instance.directory + "/mods/sample.jar", "sample-bytes");
    put(instance.directory + "/config/keep.toml", "keep");
    const QByteArray patchBytes1 = QByteArray("controller-patch-one");
    const QByteArray patchBytes2 = QByteArray("controller-patch-two");
    const QByteArray patchBytes3 = QByteArray("controller-patch-three");
    const QString h1 = sha256Hex(patchBytes1);
    const QString h2 = sha256Hex(patchBytes2);
    const QString h3 = sha256Hex(patchBytes3);
    const QString rh = sha256Hex("controller-replacement");
    components::Plan plan;
    plan.versionDirectory = tc.g.version;
    plan.javaExecutable = tc.g.java;
    plan.minecraft = "1.20.1";
    plan.loader = "none";
    plan.lwjgl = "3.3.2";
    plan.patches = {components::Patch{h1, QStringLiteral("补丁一.jar"), true},
                    components::Patch{h2, QStringLiteral("补丁二.jar"), true},
                    components::Patch{h3, QStringLiteral("补丁三.jar"), false}};
    plan.replacement = rh;
    plan.replacementName = QStringLiteral("替换核心.jar");
    plan.replacementEnabled = true;
    QString applyError;
    QVERIFY2(tc.store.applyComponents(instance.id, plan, &applyError), qPrintable(applyError));
    put(instance.directory + "/.launcher/components/blobs/" + h1 + ".jar", patchBytes1);
    put(instance.directory + "/.launcher/components/blobs/" + h2 + ".jar", patchBytes2);
    PackController controller;
    QVERIFY2(prepareTree(controller, instance.id), qPrintable(controller.error()));
    auto items = [&controller]() { return controller.exportItems(); };
    auto exportInfo = [&controller]() { return controller.exportInfo(); };
    QCOMPARE(exportInfo().value("instanceId").toString(), instance.id);
    QVERIFY(!exportInfo().value("componentPlan").toString().isEmpty());
    // 补丁行来自实例索引里的组件；默认不选，替换只出现在元数据里。
    const QVariantList list = items();
    int patchRows = 0;
    for (const auto &value : list) {
        const auto row = value.toMap();
        if (!row.value("isPatch").toBool()) continue;
        ++patchRows;
        QCOMPARE(row.value("depth").toInt(), 0);
        QCOMPARE(row.value("selected").toBool(), false);
        QCOMPARE(row.value("mode").toString(), QString("exclude"));
        QCOMPARE(row.value("isDir").toBool(), false);
        QCOMPARE(row.value("isMod").toBool(), false);
        QCOMPARE(row.value("componentKind").toString(), QString("patch"));
        QVERIFY(row.value("path").toString().startsWith(".lqj-patches/"));
        QVERIFY(!row.value("path").toString().contains(instance.directory));
        QVERIFY(row.value("replacement").toString().isEmpty());
    }
    QCOMPARE(patchRows, 3);
    verifyPreorder(list);
    // 全选不会自动打包补丁（作者必须逐项确认可分发）；普通文件与启用的 JAR 全部随包。
    controller.selectAllExport(true);
    for (const auto &value : items()) {
        const auto row = value.toMap();
        if (row.value("isPatch").toBool()) {
            QCOMPARE(row.value("selected").toBool(), false);
            QCOMPARE(row.value("mode").toString(), QString("exclude"));
        }
    }
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("mode").toString(), QString("bundle"));
    QCOMPARE(rowOf(items(), "mods").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), "config").value("selected").toBool(), true);
    // 全不选后补丁仍未选；JAR 恢复清单。
    controller.selectAllExport(false);
    for (const auto &value : items()) {
        const auto row = value.toMap();
        if (row.value("isPatch").toBool()) QCOMPARE(row.value("selected").toBool(), false);
    }
    QCOMPARE(rowOf(items(), "mods/sample.jar").value("mode").toString(), QString("manifest"));
    // 逐项勾选补丁 1 随包，补丁 2 保持不选；sample.jar 明确排除，无需来源 ID。
    controller.selectExport(rowIndex(items(), ".lqj-patches/" + h1 + ".jar"), true);
    QCOMPARE(rowOf(items(), ".lqj-patches/" + h1 + ".jar").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), ".lqj-patches/" + h1 + ".jar").value("mode").toString(), QString("bundle"));
    QCOMPARE(rowOf(items(), ".lqj-patches/" + h2 + ".jar").value("selected").toBool(), false);
    controller.setExportMode(rowIndex(items(), "mods/sample.jar"), "exclude");
    // 全选不改变已确认随包的补丁。
    controller.selectAllExport(true);
    QCOMPARE(rowOf(items(), ".lqj-patches/" + h1 + ".jar").value("selected").toBool(), true);
    QCOMPARE(rowOf(items(), ".lqj-patches/" + h2 + ".jar").value("selected").toBool(), false);
    controller.setExportMode(rowIndex(items(), "mods/sample.jar"), "exclude");
    const QString archive = tc.g.temp.filePath("controller-components.7z");
    QVERIFY2(exportPackTo(controller, archive), qPrintable(controller.error()));
    {
        Extracted ex;
        QString parseError;
        QVERIFY2(unpackAndParse(archive, &ex, &parseError), qPrintable(parseError));
        QVERIFY(QFileInfo(ex.root + "/data/.lqj-patches/" + h1 + ".jar").isFile());
        QVERIFY(!QFileInfo::exists(ex.root + "/data/.lqj-patches/" + h2 + ".jar"));
        QVERIFY(!QFileInfo::exists(ex.root + "/data/.lqj-patches/" + h3 + ".jar"));
        QCOMPARE(content(ex.root + "/data/.lqj-patches/" + h1 + ".jar"), patchBytes1);
        QVERIFY(!QFileInfo::exists(ex.root + "/data/mods"));
        const QByteArray gameText = content(ex.root + "/game.txt");
        QVERIFY(!gameText.contains(tc.g.temp.path().toUtf8()));
        const int at = gameText.indexOf("components=");
        QByteArray line = gameText.mid(at + 11);
        line = line.left(line.indexOf('\n'));
        const QJsonObject parsed = QJsonDocument::fromJson(line).object();
        QCOMPARE(parsed.value("lwjgl").toString(), QString("3.3.2"));
        QCOMPARE(parsed.value("optiFine").toString(), QString());
        const QJsonArray patches = parsed.value("patches").toArray();
        QCOMPARE(patches.size(), 3);
        QCOMPARE(patches.at(0).toObject().value("bundled").toBool(), true);
        QCOMPARE(patches.at(1).toObject().value("bundled").toBool(), false);
        QCOMPARE(patches.at(2).toObject().value("bundled").toBool(), false);
        QCOMPARE(parsed.value("replacement").toObject().value("hash").toString(), rh);
        QCOMPARE(parsed.value("replacement").toObject().value("name").toString(), QString("替换核心.jar"));
        QVERIFY(ex.manifest.componentPlan.contains("\"bundled\":true"));
        QVERIFY(ex.manifest.componentPlan.contains("\"lwjgl\":\"3.3.2\""));
    }
    // 补丁 3 缓存缺失：勾选后导出失败并指名原因，不留下压缩包；取消勾选仍可只写元数据。
    put(instance.directory + "/.launcher/components/blobs/" + h1 + ".jar", patchBytes1);
    QVERIFY2(prepareTree(controller, instance.id), qPrintable(controller.error()));
    controller.setExportMode(rowIndex(items(), "mods/sample.jar"), "exclude");
    controller.selectExport(rowIndex(items(), ".lqj-patches/" + h3 + ".jar"), true);
    const QString missingArchive = tc.g.temp.filePath("controller-missing.7z");
    QVERIFY(controller.exportPack(QUrl::fromLocalFile(missingArchive).toString(), QStringLiteral("包"), QString(),
                                  QString(), QStringLiteral("1.0.0")));
    QVERIFY(waitIdle(controller));
    QVERIFY2(controller.error().contains(QStringLiteral("补丁缓存文件缺失")), qPrintable(controller.error()));
    QVERIFY2(controller.error().contains(QStringLiteral("补丁三.jar")), qPrintable(controller.error()));
    QVERIFY(!QFileInfo::exists(missingArchive));
    controller.selectExport(rowIndex(items(), ".lqj-patches/" + h3 + ".jar"), false);
    const QString metadataOnly = tc.g.temp.filePath("controller-meta.7z");
    QVERIFY2(exportPackTo(controller, metadataOnly), qPrintable(controller.error()));
    {
        Extracted ex;
        QString parseError;
        QVERIFY2(unpackAndParse(metadataOnly, &ex, &parseError), qPrintable(parseError));
        QVERIFY(!QFileInfo::exists(ex.root + "/data/.lqj-patches"));
        QVERIFY(ex.manifest.componentPlan.contains("\"bundled\":false"));
    }
}

void ExportTreeTest::exportSnapshotEmptyDirsAndTypeChanges()
{
    // 预览之后往选中的空目录写入内容：导出只写空目录项，不扫描/递归，未勾选、隐藏与
    // .disabled 内容都不暴露，原本空目录保留为空目录。
    {
        TreeCase tc;
        const auto instance = tc.makeInstance();
        QVERIFY2(instance.isValid(), qPrintable(tc.error));
        populateDefault(instance.directory);
        PackController controller;
        QVERIFY2(prepareTree(controller, instance.id), qPrintable(controller.error()));
        auto items = [&controller]() { return controller.exportItems(); };
        // 排除 mods，避免缺来源 ID 干扰；显式选中顶层空目录 emptytop。
        for (const auto &value : items()) {
            const auto row = value.toMap();
            if (row.value("isMod").toBool()) controller.setExportMode(row.value("index").toInt(), "exclude");
        }
        const int emptyTopIndex = rowIndex(items(), "emptytop");
        QVERIFY(emptyTopIndex >= 0);
        controller.selectExport(emptyTopIndex, true);
        QCOMPARE(rowOf(items(), "emptytop").value("selected").toBool(), true);
        QCOMPARE(rowOf(items(), "config/empty").value("selected").toBool(), true);

        // 预览之后：空目录里出现普通/隐藏/.disabled 文件与指向外部机密的符号链接；
        // 另加入一个未勾选的新文件。
        put(instance.directory + "/config/empty/after-preview.txt", "after-preview-data");
        put(instance.directory + "/config/empty/.after-preview-hidden", "after-hidden-data");
        put(instance.directory + "/config/empty/late.jar.disabled", "after-disabled-data");
        put(instance.directory + "/emptytop/after-preview.txt", "emptytop-after-data");
        const QString outside = tc.g.temp.filePath("outside-secret.txt");
        put(outside, "outside-secret-data");
        QFile::link(outside, instance.directory + "/emptytop/leak-link.txt");
        put(instance.directory + "/config/new-unchecked.txt", "new-unchecked-data");

        const QString archive = tc.g.temp.filePath("snapshot-empty-dir.7z");
        QVERIFY2(exportPackTo(controller, archive), qPrintable(controller.error()));
        Extracted ex;
        QString parseError;
        QVERIFY2(unpackAndParse(archive, &ex, &parseError), qPrintable(parseError));
        auto exists = [&ex](const QString &relative) { return QFileInfo::exists(ex.root + "/" + relative); };
        auto inside = [&ex](const QString &relative) {
            return QDir(ex.root + "/" + relative)
                .entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        };
        // 空目录仍写成空目录项：预览后进入的内容一个都不在包里。
        QVERIFY(QFileInfo(ex.root + "/data/config/empty").isDir());
        QVERIFY(QFileInfo(ex.root + "/data/emptytop").isDir());
        QVERIFY2(inside("data/config/empty").size() == 0, qPrintable(inside("data/config/empty").join(",")));
        QVERIFY2(inside("data/emptytop").size() == 0, qPrintable(inside("data/emptytop").join(",")));
        QVERIFY(!exists("data/config/empty/after-preview.txt"));
        QVERIFY(!exists("data/config/empty/.after-preview-hidden"));
        QVERIFY(!exists("data/config/empty/late.jar.disabled"));
        QVERIFY(!exists("data/emptytop/after-preview.txt"));
        QVERIFY(!exists("data/emptytop/leak-link.txt"));
        QVERIFY(!exists("data/config/new-unchecked.txt"));
        QVERIFY(!exists("data/mods"));
        // 预览前已展示并随包的隐藏文件照常导出；始终未选的普通文件不导出。
        QCOMPARE(content(ex.root + "/data/config/.hidden"), QByteArray("hidden-config"));
        QCOMPARE(content(ex.root + "/data/config/配置.toml"), QByteArray("config-data"));
        QVERIFY(!exists("data/options.txt"));
        QVERIFY(!exists("data/custom.jar"));
    }
    // 预览选中的普通文件被换成目录（内含未授权文件）：拒绝导出，不递归、不产生压缩包。
    {
        TreeCase tc;
        const auto instance = tc.makeInstance();
        QVERIFY2(instance.isValid(), qPrintable(tc.error));
        put(instance.directory + "/config/keep.toml", "keep");
        put(instance.directory + "/options.txt", "options");
        PackController controller;
        QVERIFY2(prepareTree(controller, instance.id), qPrintable(controller.error()));
        auto items = [&controller]() { return controller.exportItems(); };
        const int optionIndex = rowIndex(items(), "options.txt");
        QVERIFY(optionIndex >= 0);
        controller.selectExport(optionIndex, true);
        QCOMPARE(rowOf(items(), "options.txt").value("selected").toBool(), true);
        QVERIFY(QFile::remove(instance.directory + "/options.txt"));
        QVERIFY(QDir().mkpath(instance.directory + "/options.txt"));
        put(instance.directory + "/options.txt/unauthorized.txt", "unauthorized-data");
        const QString archive = tc.g.temp.filePath("snapshot-file-to-dir.7z");
        QVERIFY2(!exportPackTo(controller, archive), "选中的普通文件被换成目录后必须拒绝导出");
        QVERIFY2(controller.error().contains("变化") || controller.error().contains("重新读取"),
                 qPrintable(controller.error()));
        QVERIFY(!QFileInfo::exists(archive));
    }
    // 预览选中的空目录被换成普通文件：拒绝导出，不把它当普通文件收编。
    {
        TreeCase tc;
        const auto instance = tc.makeInstance();
        QVERIFY2(instance.isValid(), qPrintable(tc.error));
        put(instance.directory + "/config/keep.toml", "keep");
        QVERIFY(QDir().mkpath(instance.directory + "/emptytop"));
        PackController controller;
        QVERIFY2(prepareTree(controller, instance.id), qPrintable(controller.error()));
        auto items = [&controller]() { return controller.exportItems(); };
        const int emptyTopIndex = rowIndex(items(), "emptytop");
        QVERIFY(emptyTopIndex >= 0);
        controller.selectExport(emptyTopIndex, true);
        QCOMPARE(rowOf(items(), "emptytop").value("selected").toBool(), true);
        QVERIFY(QDir(instance.directory).rmdir(QStringLiteral("emptytop")));
        put(instance.directory + "/emptytop", "not-a-directory-anymore");
        const QString archive = tc.g.temp.filePath("snapshot-dir-to-file.7z");
        QVERIFY2(!exportPackTo(controller, archive), "选中的空目录被换成文件后必须拒绝导出");
        QVERIFY2(controller.error().contains("变化") || controller.error().contains("重新读取"),
                 qPrintable(controller.error()));
        QVERIFY(!QFileInfo::exists(archive));
    }
}

void ExportTreeTest::exportSnapshotRejectsSymlinkSwap()
{
    // 预览后的符号链接替换：不跟随、不越界，直接拒绝导出且不产生压缩包。
    {
        TreeCase tc;
        const auto instance = tc.makeInstance();
        QVERIFY2(instance.isValid(), qPrintable(tc.error));
        put(instance.directory + "/config/keep.toml", "keep");
        put(instance.directory + "/options.txt", "options");
        PackController controller;
        QVERIFY2(prepareTree(controller, instance.id), qPrintable(controller.error()));
        auto items = [&controller]() { return controller.exportItems(); };
        const int optionIndex = rowIndex(items(), "options.txt");
        QVERIFY(optionIndex >= 0);
        controller.selectExport(optionIndex, true);
        QCOMPARE(rowOf(items(), "options.txt").value("selected").toBool(), true);
        const QString outside = tc.g.temp.filePath("outside-secret.txt");
        put(outside, "outside-secret-data");
        QVERIFY(QFile::remove(instance.directory + "/options.txt"));
        if (!QFile::link(outside, instance.directory + "/options.txt"))
            QSKIP("当前文件系统不支持创建符号链接");
        const QString archive = tc.g.temp.filePath("snapshot-file-to-link.7z");
        QVERIFY2(!exportPackTo(controller, archive), "选中的普通文件被换成符号链接后必须拒绝导出");
        QVERIFY2(controller.error().contains("符号链接"), qPrintable(controller.error()));
        QVERIFY(!QFileInfo::exists(archive));
    }
    {
        TreeCase tc;
        const auto instance = tc.makeInstance();
        QVERIFY2(instance.isValid(), qPrintable(tc.error));
        put(instance.directory + "/config/keep.toml", "keep");
        QVERIFY(QDir().mkpath(instance.directory + "/emptytop"));
        PackController controller;
        QVERIFY2(prepareTree(controller, instance.id), qPrintable(controller.error()));
        auto items = [&controller]() { return controller.exportItems(); };
        const int emptyTopIndex = rowIndex(items(), "emptytop");
        QVERIFY(emptyTopIndex >= 0);
        controller.selectExport(emptyTopIndex, true);
        QCOMPARE(rowOf(items(), "emptytop").value("selected").toBool(), true);
        const QString outsideDir = tc.g.temp.filePath("outside-dir");
        put(outsideDir + "/leak.txt", "outside-dir-secret");
        QVERIFY(QDir(instance.directory).rmdir(QStringLiteral("emptytop")));
        if (!QFile::link(outsideDir, instance.directory + "/emptytop"))
            QSKIP("当前文件系统不支持创建符号链接");
        const QString archive = tc.g.temp.filePath("snapshot-dir-to-link.7z");
        QVERIFY2(!exportPackTo(controller, archive), "选中的空目录被换成符号链接后必须拒绝导出");
        QVERIFY2(controller.error().contains("符号链接"), qPrintable(controller.error()));
        QVERIFY(!QFileInfo::exists(archive));
    }
    // 祖先目录被换成指向实例内另一目录的符号链接：不跟随、不按新位置收编未预览内容。
    {
        TreeCase tc;
        const auto instance = tc.makeInstance();
        QVERIFY2(instance.isValid(), qPrintable(tc.error));
        put(instance.directory + "/config/keep.toml", "keep");
        QVERIFY(QDir().mkpath(instance.directory + "/config/empty"));
        PackController controller;
        QVERIFY2(prepareTree(controller, instance.id), qPrintable(controller.error()));
        auto items = [&controller]() { return controller.exportItems(); };
        QCOMPARE(rowOf(items(), "config/empty").value("selected").toBool(), true);
        // config 被替换为指向 moved-config 的符号链接；moved-config 里有同名文件与空目录。
        put(instance.directory + "/moved-config/keep.toml", "moved-secret-data");
        put(instance.directory + "/moved-config/.hidden", "moved-hidden-data");
        QVERIFY(QDir().mkpath(instance.directory + "/moved-config/empty"));
        QVERIFY(QDir(instance.directory + "/config").removeRecursively());
        if (!QFile::link(instance.directory + "/moved-config", instance.directory + "/config"))
            QSKIP("当前文件系统不支持创建符号链接");
        const QString archive = tc.g.temp.filePath("snapshot-ancestor-link.7z");
        QVERIFY2(!exportPackTo(controller, archive), "祖先目录被换成符号链接后必须拒绝导出");
        QVERIFY2(controller.error().contains("符号链接"), qPrintable(controller.error()));
        QVERIFY(!QFileInfo::exists(archive));
    }
}

void ExportTreeTest::recursiveWriteLqjStillWalksDirectories()
{
    // 底层普通 writeLqj 传目录仍保留原有递归收集；只有树形导出走精确快照。
    TreeCase tc;
    const auto instance = tc.makeInstance();
    QVERIFY2(instance.isValid(), qPrintable(tc.error));
    put(instance.directory + "/config/a.toml", "a-data");
    put(instance.directory + "/config/.hidden", "hidden-data");
    put(instance.directory + "/config/nested/b.toml", "b-data");
    packs::Manifest m;
    m.name = QStringLiteral("递归兼容");
    m.version = QStringLiteral("1.0.0");
    m.minecraft = QStringLiteral("1.20.1");
    m.loader = QStringLiteral("none");
    const QString archive = tc.g.temp.filePath("recursive-writeLqj.7z");
    QString error;
    packs::Context ctx;
    QVERIFY2(packs::writeLqj(instance.directory, m, {QStringLiteral("config")}, archive, ctx, &error),
             qPrintable(error));
    Extracted ex;
    QVERIFY2(unpackAndParse(archive, &ex, &error), qPrintable(error));
    QCOMPARE(content(ex.root + "/data/config/a.toml"), QByteArray("a-data"));
    QCOMPARE(content(ex.root + "/data/config/.hidden"), QByteArray("hidden-data"));
    QCOMPARE(content(ex.root + "/data/config/nested/b.toml"), QByteArray("b-data"));
}

int main(int argc, char **argv)
{
    // 在任何 QStandardPaths / QDir::home() 之前隔离 HOME 与 XDG，避免接触真实实例与账号。
    QTemporaryDir home;
    if (!home.isValid()) {
        fprintf(stderr, "tst_exporttree: 无法创建临时 HOME\n");
        return 2;
    }
    const QString homePath = home.path();
    QDir().mkpath(homePath + QStringLiteral("/share"));
    QDir().mkpath(homePath + QStringLiteral("/config"));
    QDir().mkpath(homePath + QStringLiteral("/cache"));
    qputenv("HOME", homePath.toUtf8());
    qputenv("XDG_DATA_HOME", (homePath + QStringLiteral("/share")).toUtf8());
    qputenv("XDG_CONFIG_HOME", (homePath + QStringLiteral("/config")).toUtf8());
    qputenv("XDG_CACHE_HOME", (homePath + QStringLiteral("/cache")).toUtf8());
    qputenv("XDG_STATE_HOME", (homePath + QStringLiteral("/state")).toUtf8());
    qunsetenv("CURSEFORGE_API_KEY");
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("exporttree"));
    QCoreApplication::setApplicationName(QStringLiteral("exporttree-test"));
    ExportTreeTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_exporttree.moc"
