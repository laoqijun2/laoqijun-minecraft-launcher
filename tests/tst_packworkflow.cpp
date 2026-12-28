#include "packcontroller.h"
#include <QFile>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

#include "packfixture.h"

class PackFlowTest : public QObject {
    Q_OBJECT
private slots:
    void lqjRoundTripAndManualRecovery()
    {
        LocalGame g;
        InstanceStore store(g.temp.filePath("instances.json"));
        QString error;
        InstanceRequest request;
        request.versionDirectory = g.version;
        request.name = "游乐场";
        request.javaExecutable = g.java;
        request.group = "测试";
        request.icon = "applications-games";
        const auto original = store.create(request, &error);
        QVERIFY2(original.isValid(), qPrintable(error));
        put(original.directory + "/mods/sample.jar", "abc");
        put(original.directory + "/config/配置.txt", "hello");
        put(original.directory + "/saves/world/level.dat", "private");
        put(original.directory + "/logs/latest.log", "private");
        auto out = packs::forExport(original, &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        out.manifest.version = "2.1.0";
        out.manifest.description = "第一行\n第二行";
        const auto archive = g.temp.filePath("测试.7z");
        QVERIFY(!packs::exportSelected(out, archive, {}, &error));
        QVERIFY(!QFileInfo::exists(archive));
        error.clear();
        for (auto &row : out.entries) {
            if (row.isMod) {
                row.file.platform = "curseforge";
                row.file.projectId = "123";
                row.file.versionId = "456";
            }
        }
        QVERIFY2(packs::exportSelected(out, archive, {}, &error), qPrintable(error));
        QVERIFY(content(archive).startsWith(QByteArray::fromHex("377abcaf271c")));
        auto p = packs::inspectSource(QUrl::fromLocalFile(archive).toString(), {}, &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        for (const auto *key : {"game.txt", "name.txt", "mods.txt", "version.txt", "data/config/配置.txt"})
            QVERIFY2(QFileInfo::exists(p.root + "/" + key), key);
        // 四个文本清单的内容必须与导出时的选择一致：版本/加载器、名称/图标/描述、版本号、模组来源。
        QCOMPARE(content(p.root + "/game.txt"), QByteArray("minecraft=1.20.1\nloader=none\nloaderVersion=\n"));
        QCOMPARE(content(p.root + "/version.txt"), QByteArray("2.1.0\n"));
        const QByteArray nameText = content(p.root + "/name.txt");
        QVERIFY2(nameText.contains("name=游乐场\n"), nameText.constData());
        QVERIFY2(nameText.contains("icon=applications-games\n"), nameText.constData());
        QVERIFY2(nameText.contains("description=第一行\\n第二行\n"), nameText.constData());
        const QByteArray modsText = content(p.root + "/mods.txt");
        const QList<QByteArray> modRecords = modsText.trimmed().split('\n');
        QCOMPARE(modRecords.size(), 1);
        QVERIFY2(modRecords.first().contains("\"platform\":\"curseforge\""), modRecords.first().constData());
        QVERIFY2(modRecords.first().contains("\"projectId\":\"123\""), modRecords.first().constData());
        QVERIFY2(modRecords.first().contains("\"versionId\":\"456\""), modRecords.first().constData());
        QVERIFY2(modRecords.first().contains("\"path\":\"mods/sample.jar\""), modRecords.first().constData());
        // LQJ 只保存可复现的来源标识，不保存下载地址。
        QVERIFY(!modsText.contains("url"));
        QVERIFY(!modsText.contains("http"));
        QVERIFY(!QFileInfo::exists(p.root + "/data/saves/world/level.dat"));
        QVERIFY(!QFileInfo::exists(p.root + "/data/logs/latest.log"));
        QVERIFY(!QFileInfo::exists(p.root + "/data/mods/sample.jar"));
        QCOMPARE(p.manifest.minecraft, QString("1.20.1"));
        QCOMPARE(p.manifest.version, out.manifest.version);
        QCOMPARE(p.manifest.name, original.name);
        QCOMPARE(p.manifest.icon, original.icon);
        QCOMPARE(p.manifest.description, out.manifest.description);
        auto failed = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY(!failed.staging);
        QVERIFY(!error.isEmpty());
        QCOMPARE(store.instances().size(), 1);
        const auto bad = g.temp.filePath("wrong.jar");
        put(bad, "xyz");
        int missing = -1;
        for (int i = 0; i < p.entries.size(); ++i) {
            if (p.entries.at(i).error.isEmpty()) continue;
            missing = i;
            p.entries[i].replacement = bad;
        }
        QVERIFY(missing >= 0);
        error.clear();
        QVERIFY(!packs::prepare(&p, g.setup, {}, &error).staging);
        QVERIFY(!p.entries.at(missing).error.isEmpty());
        p.entries[missing].replacement = original.directory + "/mods/sample.jar";
        error.clear();
        auto ok = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY2(ok.staging, qPrintable(error));
        const auto copy = packs::commit(store, request, ok, &error);
        QVERIFY2(copy.isValid(), qPrintable(error));
        QVERIFY(copy.directory != original.directory);
        QVERIFY(copy.name != original.name);
        QCOMPARE(copy.versionDirectory, original.versionDirectory);
        QCOMPARE(content(copy.directory + "/config/配置.txt"), QByteArray("hello"));
        QCOMPARE(content(copy.directory + "/mods/sample.jar"), QByteArray("abc"));
        QVERIFY(!QFileInfo::exists(copy.directory + "/saves/world/level.dat"));
        auto copyExport = packs::forExport(copy, &error);
        bool reused = false;
        for (const auto &row : std::as_const(copyExport.entries))
            if (row.isMod && row.file.versionId == "456") reused = true;
        QVERIFY(reused);
        put(copy.directory + "/mods/sample.jar", "xyz");
        QCOMPARE(content(original.directory + "/mods/sample.jar"), QByteArray("abc"));
        for (const auto &row : packs::forExport(copy, &error).entries)
            if (row.isMod) QVERIFY(row.file.versionId.isEmpty());
        QVERIFY(store.load());
        QCOMPARE(store.instances().size(), 2);
        QCOMPARE(store.selected().group, request.group);
    }

    void multiMcPreviewSelectionAndCancel()
    {
        LocalGame g;
        const auto root = g.temp.filePath("fixture");
        put(root + "/mmc-pack.json", R"({"formatVersion":1,"components":[{"uid":"net.minecraft","version":"1.20.1"}]})");
        put(root + "/instance.cfg", "name=Alpha\nInstanceType=OneSix\n");
        put(root + "/.minecraft/config/test.toml", "abc");
        put(root + "/.minecraft/saves/secret/level.dat", "def");
        // 隔离应用数据目录：取消后检查没有留下半成品实例或暂存目录。
        qputenv("XDG_DATA_HOME", g.temp.filePath("data").toUtf8());
        qputenv("XDG_CONFIG_HOME", g.temp.filePath("config").toUtf8());
        qputenv("XDG_CACHE_HOME", g.temp.filePath("cache").toUtf8());
        PackController c;
        c.setSetup(g.setup);
        QSignalSpy imported(&c, &PackController::imported);
        QVERIFY(c.inspectSource(root));
        QTRY_VERIFY_WITH_TIMEOUT(!c.busy(), 5000);
        QVERIFY2(c.error().isEmpty(), qPrintable(c.error()));
        QCOMPARE(c.preview().value("name").toString(), QString("Alpha"));
        QCOMPARE(c.entries().size(), 2);
        c.setSelected(0, false);
        QVERIFY(!c.entries().first().toMap().value("selected").toBool());
        QVERIFY(c.importPack("new", "", ""));
        c.cancel();
        QTRY_VERIFY_WITH_TIMEOUT(!c.busy(), 5000);
        QCOMPARE(imported.size(), 0);
        QCOMPARE(content(root + "/.minecraft/saves/secret/level.dat"), QByteArray("def"));
        // 取消不产生半成品：实例索引没有新条目，实例根目录下也没有遗留的暂存目录。
        InstanceStore after;
        after.load();
        QCOMPARE(after.instances().size(), 0);
        const auto leftovers = QDir(g.game + "/instances").entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        QVERIFY2(leftovers.isEmpty(), qPrintable(leftovers.join(QStringLiteral(","))));
        c.reset();
        QVERIFY(c.entries().isEmpty());
    }

    // 缺件导入：先保留缺件原因且不提交；错误文件被校验拒绝；补齐正确文件后才创建实例。
    void missingFileKeepsErrorAndRecoversWithCorrectFile()
    {
        LocalGame g;
        qputenv("XDG_DATA_HOME", g.temp.filePath("data").toUtf8());
        qputenv("XDG_CONFIG_HOME", g.temp.filePath("config").toUtf8());
        qputenv("XDG_CACHE_HOME", g.temp.filePath("cache").toUtf8());
        const auto root = g.temp.filePath("lqj-missing");
        put(root + "/game.txt", "minecraft=1.20.1\nloader=none\nloaderVersion=\n");
        put(root + "/name.txt", "name=缺件包\nicon=\ndescription=\n");
        put(root + "/version.txt", "1.0.0\n");
        packs::File remote;
        remote.path = "mods/demo.jar";
        remote.platform = "curseforge";
        remote.projectId = "123";
        remote.versionId = "456";
        remote.sha256 = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"; // "abc"
        remote.size = 3;
        const auto record = packs::modLine(remote);
        QVERIFY(!record.isEmpty());
        put(root + "/mods.txt", record.toUtf8() + "\n");
        PackController c;
        c.setSetup(g.setup);
        QSignalSpy imported(&c, &PackController::imported);
        QVERIFY(c.inspectSource(root));
        QTRY_VERIFY_WITH_TIMEOUT(!c.busy(), 5000);
        QVERIFY2(c.error().isEmpty(), qPrintable(c.error()));
        QCOMPARE(c.entries().size(), 1);
        QVERIFY2(!c.entries().first().toMap().value("missing").toBool(), "读取阶段尚未尝试补齐，不应提前标记缺件");
        // 缺件：不提交实例，错误必须保留「补齐」原因，而不是被 commit 覆盖成找不到版本目录。
        QVERIFY(c.importPack("缺件实例", "", ""));
        QTRY_VERIFY_WITH_TIMEOUT(!c.busy(), 5000);
        QCOMPARE(imported.size(), 0);
        QVERIFY2(c.error().contains("补齐"), qPrintable(c.error()));
        QVERIFY2(!c.error().contains("找不到游戏版本目录"), qPrintable(c.error()));
        QVERIFY2(c.entries().first().toMap().value("missing").toBool(), "缺件条目应标记为需要补齐");
        QVERIFY2(!c.entries().first().toMap().value("error").toString().isEmpty(), "缺件条目应带具体原因");
        InstanceStore afterMissing;
        afterMissing.load();
        QCOMPARE(afterMissing.instances().size(), 0);
        // 选错文件（大小相同、校验不符）：被拒绝并说明原因，仍不创建实例。
        const auto bad = g.temp.filePath("wrong.jar");
        put(bad, "xyz");
        c.replaceFile(0, QUrl::fromLocalFile(bad).toString());
        QVERIFY(c.importPack("缺件实例", "", ""));
        QTRY_VERIFY_WITH_TIMEOUT(!c.busy(), 5000);
        QCOMPARE(imported.size(), 0);
        QVERIFY2(c.error().contains("补齐"), qPrintable(c.error()));
        QVERIFY2(!c.entries().first().toMap().value("error").toString().isEmpty(), qPrintable(c.entries().first().toMap().value("error").toString()));
        // 补齐正确文件后成功创建独立实例，且模组记录写回实例元数据。
        const auto good = g.temp.filePath("good.jar");
        put(good, "abc");
        c.replaceFile(0, QUrl::fromLocalFile(good).toString());
        QVERIFY(c.importPack("缺件实例", "", ""));
        QTRY_VERIFY_WITH_TIMEOUT(!c.busy(), 5000);
        QVERIFY2(c.error().isEmpty(), qPrintable(c.error()));
        QCOMPARE(imported.size(), 1);
        InstanceStore store;
        QVERIFY(store.load());
        QCOMPARE(store.instances().size(), 1);
        const auto created = store.instances().first();
        QCOMPARE(created.name, QString("缺件实例"));
        QCOMPARE(content(created.directory + "/mods/demo.jar"), QByteArray("abc"));
        QString exportError;
        const auto again = packs::forExport(created, &exportError);
        QVERIFY2(exportError.isEmpty(), qPrintable(exportError));
        bool reused = false;
        for (const auto &row : again.entries)
            if (row.isMod && row.file.projectId == "123" && row.file.versionId == "456") reused = true;
        QVERIFY2(reused, "导入后实例应保留模组来源记录，便于再次导出");
    }

    // 自定义安装：失败转达下载控制器的具体原因；取消不创建实例、不残留 busy；之后可以重新开始。
    void creationFailureAndCancelStayControlled()
    {
        LocalGame g;
        PackController c;
        c.setSetup(g.setup);
        QSignalSpy created(&c, &PackController::created);
        c.setCreator([] { return false; }, [] {}, [] { return QStringLiteral("所选版本尚未准备好"); });
        QVERIFY(!c.createInstance("测试实例", "", ""));
        QVERIFY(!c.busy());
        QCOMPARE(c.error(), QStringLiteral("所选版本尚未准备好"));
        QCOMPARE(created.size(), 0);
        // 安装开始后取消：不创建实例，不报成安装失败，原始文件保留断点。
        c.setCreator([] { return true; }, [] {}, [] { return QString(); });
        QVERIFY(c.createInstance("测试实例", "", ""));
        QVERIFY(c.busy());
        InstallResult cancelled;
        cancelled.ok = false;
        cancelled.cancelled = true;
        c.finishCreation(cancelled, QString());
        QVERIFY(!c.busy());
        QCOMPARE(c.error(), QStringLiteral("已取消，原始文件未改变。"));
        QCOMPARE(created.size(), 0);
        // 取消后重新开始：清理掉创建状态，不残留 busy。
        c.setCreator([] { return false; }, [] {}, [] { return QString(); });
        QVERIFY(!c.createInstance("测试实例", "", ""));
        QVERIFY(!c.busy());
        QVERIFY2(!c.error().isEmpty(), qPrintable(c.error()));
        QCOMPARE(created.size(), 0);
    }
};

QTEST_GUILESS_MAIN(PackFlowTest)
#include "tst_packworkflow.moc"
