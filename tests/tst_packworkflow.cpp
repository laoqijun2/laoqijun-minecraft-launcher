#include "packcontroller.h"
#include <QFile>
#include <QSet>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

#include "packfixture.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>
#include <zlib.h>

namespace {

QString sha256hex(const QByteArray &data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

// 只含 stored 条目的最小合法 JAR/ZIP：供组件导入测试核对结构校验与内容寻址缓存。
QByteArray storedJar(const QString &marker)
{
    const QByteArray manifest = QByteArrayLiteral("Manifest-Version: 1.0\r\n\r\n");
    const QList<QPair<QString, QByteArray>> entries{
        {QStringLiteral("META-INF/MANIFEST.MF"), manifest},
        {QStringLiteral("patch/") + marker + QStringLiteral(".class"), marker.toUtf8()},
    };
    QByteArray out, central;
    auto u16 = [](QByteArray *b, quint16 v) {
        b->append(char(v & 0xff));
        b->append(char((v >> 8) & 0xff));
    };
    auto u32 = [](QByteArray *b, quint32 v) {
        for (int i = 0; i < 4; ++i) b->append(char((v >> (8 * i)) & 0xff));
    };
    for (const auto &entry : entries) {
        const auto name = entry.first.toUtf8();
        const auto &data = entry.second;
        const quint32 crc = quint32(crc32(quint32(crc32(0L, Z_NULL, 0)),
                                          reinterpret_cast<const Bytef *>(data.constData()),
                                          uInt(data.size())));
        const quint32 offset = quint32(out.size());
        u32(&out, 0x04034b50); u16(&out, 20); u16(&out, 0); u16(&out, 0); u16(&out, 0); u16(&out, 0);
        u32(&out, crc); u32(&out, quint32(data.size())); u32(&out, quint32(data.size()));
        u16(&out, quint16(name.size())); u16(&out, 0);
        out.append(name); out.append(data);
        u32(&central, 0x02014b50); u16(&central, 20); u16(&central, 20); u16(&central, 0); u16(&central, 0);
        u16(&central, 0); u16(&central, 0); u32(&central, crc); u32(&central, quint32(data.size()));
        u32(&central, quint32(data.size())); u16(&central, quint16(name.size())); u16(&central, 0);
        u16(&central, 0); u16(&central, 0); u16(&central, 0); u32(&central, 0); u32(&central, offset);
        central.append(name);
    }
    const quint32 cdOffset = quint32(out.size());
    out.append(central);
    u32(&out, 0x06054b50); u16(&out, 0); u16(&out, 0); u16(&out, quint16(entries.size()));
    u16(&out, quint16(entries.size())); u32(&out, quint32(central.size())); u32(&out, cdOffset); u16(&out, 0);
    return out;
}

QByteArray fixtureFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

int entryWithKind(const packs::Preview &p, const QString &kind, const QString &title)
{
    for (int i = 0; i < p.entries.size(); ++i)
        if (p.entries.at(i).file.componentKind == kind && p.entries.at(i).file.title == title)
            return i;
    return -1;
}

// 重写基础 1.20.1 版本描述：带客户端 SHA1 与大小，供 OptiFine 安装流程核对原版。
void writeVanillaForOptiFine(LocalGame &g)
{
    const QByteArray jarBytes = "abc";
    const QJsonObject client{
        {QStringLiteral("sha1"), QString::fromLatin1(QCryptographicHash::hash(jarBytes, QCryptographicHash::Sha1).toHex())},
        {QStringLiteral("size"), jarBytes.size()}};
    const QJsonObject json{
        {QStringLiteral("id"), QStringLiteral("1.20.1")},
        {QStringLiteral("type"), QStringLiteral("release")},
        {QStringLiteral("mainClass"), QStringLiteral("example.Main")},
        {QStringLiteral("downloads"), QJsonObject{{QStringLiteral("client"), client}}},
        {QStringLiteral("libraries"),
         QJsonArray{QJsonObject{{QStringLiteral("downloads"),
                                  QJsonObject{{QStringLiteral("artifact"),
                                               QJsonObject{{QStringLiteral("path"), QStringLiteral("core.jar")},
                                                           {QStringLiteral("size"), 3}}}}}}}},
        {QStringLiteral("assetIndex"), QJsonObject{{QStringLiteral("id"), QStringLiteral("5")}}},
        {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("game"), QJsonArray{}}, {QStringLiteral("jvm"), QJsonArray{}}}},
        {QStringLiteral("javaVersion"), QJsonObject{{QStringLiteral("majorVersion"), 17}}},
    };
    put(g.version + "/1.20.1.json", QJsonDocument(json).toJson(QJsonDocument::Indented));
}

// 模拟本机已安装的独立 OptiFine 1.20.1 + HD_U_I6（官方安装器的产物形态）。
void installOptiFineProfile(LocalGame &g)
{
    const auto id = QStringLiteral("1.20.1-OptiFine_HD_U_I6");
    const QJsonObject profile{
        {QStringLiteral("id"), id}, {QStringLiteral("inheritsFrom"), QStringLiteral("1.20.1")},
        {QStringLiteral("type"), QStringLiteral("release")},
        {QStringLiteral("mainClass"), QStringLiteral("net.minecraft.launchwrapper.Launch")},
        {QStringLiteral("libraries"),
         QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("optifine:OptiFine:1.20.1_HD_U_I6")}},
                    QJsonObject{{QStringLiteral("name"), QStringLiteral("optifine:launchwrapper-of:2.3")}}}},
        {QStringLiteral("arguments"),
         QJsonObject{{QStringLiteral("game"), QJsonArray{QStringLiteral("--tweakClass"), QStringLiteral("optifine.OptiFineTweaker")}},
                     {QStringLiteral("jvm"), QJsonArray{}}}},
    };
    put(g.game + "/versions/" + id + "/" + id + ".json", QJsonDocument(profile).toJson(QJsonDocument::Indented));
    put(g.game + "/versions/" + id + "/" + id + ".jar", "abc");
    put(g.game + "/libraries/optifine/OptiFine/1.20.1_HD_U_I6/OptiFine-1.20.1_HD_U_I6.jar",
        fixtureFile(QFINDTESTDATA("fixtures/optifine/OptiFine-1.20.1_HD_U_I6.library.synthetic.jar")));
    put(g.game + "/libraries/optifine/launchwrapper-of/2.3/launchwrapper-of-2.3.jar",
        fixtureFile(QFINDTESTDATA("fixtures/optifine/launchwrapper-of-2.3.synthetic.jar")));
}

// 模拟本机已安装的 Forge 1.20.1-47.2.18（官方安装器的产物形态）。
void installForgeProfile(LocalGame &g)
{
    const QByteArray lib = "forge universal jar bytes";
    const QJsonObject artifact{
        {QStringLiteral("path"), QStringLiteral("net/minecraftforge/forge/1.20.1-47.2.18/forge-1.20.1-47.2.18-universal.jar")},
        {QStringLiteral("sha1"), QString::fromLatin1(QCryptographicHash::hash(lib, QCryptographicHash::Sha1).toHex())},
        {QStringLiteral("size"), lib.size()},
        {QStringLiteral("url"), QStringLiteral("https://maven.minecraftforge.net/net/minecraftforge/forge/1.20.1-47.2.18/forge-1.20.1-47.2.18-universal.jar")},
    };
    const QJsonObject entry{{QStringLiteral("name"), QStringLiteral("net.minecraftforge:forge:1.20.1-47.2.18")},
                            {QStringLiteral("downloads"), QJsonObject{{QStringLiteral("artifact"), artifact}}}};
    const QJsonObject profile{
        {QStringLiteral("id"), QStringLiteral("1.20.1-forge-47.2.18")},
        {QStringLiteral("inheritsFrom"), QStringLiteral("1.20.1")},
        {QStringLiteral("type"), QStringLiteral("release")},
        {QStringLiteral("mainClass"), QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher")},
        {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("game"), QJsonArray{}}, {QStringLiteral("jvm"), QJsonArray{}}}},
        {QStringLiteral("libraries"), QJsonArray{entry}},
    };
    put(g.game + "/versions/1.20.1-forge-47.2.18/1.20.1-forge-47.2.18.json",
        QJsonDocument(profile).toJson(QJsonDocument::Indented));
    put(g.game + "/libraries/net/minecraftforge/forge/1.20.1-47.2.18/forge-1.20.1-47.2.18-universal.jar", lib);
}

// 在文件夹里构造最小 LQJ 源（无压缩包）：返回源目录路径。
QString lqjFolder(LocalGame &g, const QString &name, const QString &loader,
                  const QString &loaderVersion, const QString &components)
{
    const auto root = g.temp.filePath(QStringLiteral("lqj-src-") + name);
    QString gameText = QStringLiteral("minecraft=1.20.1\nloader=%1\nloaderVersion=%2\n").arg(loader, loaderVersion);
    if (components.size() > 0) gameText += QStringLiteral("components=%1\n").arg(components);
    put(root + "/game.txt", gameText.toUtf8());
    put(root + "/name.txt", QStringLiteral("name=%1\nicon=\ndescription=\n").arg(name).toUtf8());
    put(root + "/version.txt", "1.0.0\n");
    put(root + "/mods.txt", QByteArray());
    put(root + "/data/config/app.toml", "hello");
    return root;
}

} // namespace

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


    // 组件导入：随包补丁写缓存、未随包补丁/替换必须手选匹配文件、禁用项保留状态、
    // 组件不当作普通文件复制；任何缺件或校验失败都不创建实例、不留半成品。
    void componentsBundledPatchManualRepairAndDisabledState()
    {
        LocalGame g;
        qputenv("XDG_DATA_HOME", g.temp.filePath("data").toUtf8());
        qputenv("XDG_CONFIG_HOME", g.temp.filePath("config").toUtf8());
        qputenv("XDG_CACHE_HOME", g.temp.filePath("cache").toUtf8());
        const auto jarAlpha = storedJar(QStringLiteral("alpha"));
        const auto jarBeta = storedJar(QStringLiteral("beta"));
        const auto jarGamma = storedJar(QStringLiteral("gamma"));
        const auto jarReplacement = storedJar(QStringLiteral("replacement"));
        const auto hAlpha = sha256hex(jarAlpha);
        const auto hBeta = sha256hex(jarBeta);
        const auto hGamma = sha256hex(jarGamma);
        const auto hReplacement = sha256hex(jarReplacement);
        QCOMPARE(QSet<QString>({hAlpha, hBeta, hGamma, hReplacement}).size(), 4);
        const QString components = QStringLiteral(
            "{\"schema\":1,\"patches\":["
            "{\"hash\":\"%1\",\"name\":\"alpha.jar\",\"enabled\":true,\"bundled\":true},"
            "{\"hash\":\"%2\",\"name\":\"beta.jar\",\"enabled\":true,\"bundled\":false},"
            "{\"hash\":\"%3\",\"name\":\"gamma.jar\",\"enabled\":false,\"bundled\":true}],"
            "\"replacement\":{\"hash\":\"%4\",\"name\":\"client-repl.jar\",\"enabled\":true}}")
            .arg(hAlpha, hBeta, hGamma, hReplacement);
        const auto root = lqjFolder(g, "组件测试包", "none", "", components);
        put(root + "/data/.lqj-patches/" + hAlpha + ".jar", jarAlpha);
        put(root + "/data/.lqj-patches/" + hGamma + ".jar", jarGamma);

        QString error;
        auto p = packs::inspectSource(root, {}, &error);
        QVERIFY2(error.size() == 0, qPrintable(error));
        QCOMPARE(p.manifest.componentPlan, components);
        const int alpha = entryWithKind(p, "patch", "alpha.jar");
        const int beta = entryWithKind(p, "patch", "beta.jar");
        const int gamma = entryWithKind(p, "patch", "gamma.jar");
        const int repl = entryWithKind(p, "replacement", "client-repl.jar");
        QVERIFY2(alpha >= 0 && beta >= 0 && gamma >= 0 && repl >= 0, "预览缺少组件条目");
        QVERIFY(p.entries.at(alpha).selected);
        QVERIFY(!p.entries.at(gamma).selected);
        QVERIFY(p.entries.at(alpha).file.source.size() > 0);
        QVERIFY(p.entries.at(beta).file.source.size() == 0);
        QVERIFY(p.entries.at(repl).file.source.size() == 0);
        QCOMPARE(p.entries.at(beta).file.sha256, hBeta);
        QVERIFY(p.entries.at(beta).file.required);
        QVERIFY(p.entries.at(repl).file.required);

        // 未随包的补丁与替换核心缺件：不提交，原因保留在条目上。
        auto failed = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY(!failed.staging);
        QVERIFY2(error.contains("2 个文件未能取得"), qPrintable(error));
        QVERIFY2(error.contains("手动补齐"), qPrintable(error));
        QVERIFY2(p.entries.at(beta).error.contains("手动选择"), qPrintable(p.entries.at(beta).error));
        QVERIFY2(p.entries.at(repl).error.contains("手动选择"), qPrintable(p.entries.at(repl).error));
        {
            InstanceStore none(g.temp.filePath("instances.json"));
            none.load();
            QCOMPARE(none.instances().size(), 0);
        }
        QVERIFY2(QDir(g.game + "/instances").entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).isEmpty(),
                 "缺件失败后不应残留暂存目录");

        // 错文件（内容不同）：SHA-256 校验失败，仍不创建实例。
        const auto wrong = g.temp.filePath("picked/wrong.jar");
        put(wrong, jarBeta + "tampered");
        p.entries[beta].replacement = wrong;
        error.clear();
        failed = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY(!failed.staging);
        QVERIFY2(p.entries.at(beta).error.contains("SHA-256 校验失败"), qPrintable(p.entries.at(beta).error));
        QVERIFY(error.contains("2 个文件未能取得"));
        {
            InstanceStore none(g.temp.filePath("instances.json"));
            none.load();
            QCOMPARE(none.instances().size(), 0);
        }

        // 正确补齐：补丁与替换按哈希缓存进实例，禁用项保留状态但不需要本地文件。
        const auto goodPatch = g.temp.filePath("picked/beta.jar");
        put(goodPatch, jarBeta);
        const auto goodRepl = g.temp.filePath("picked/client-repl.jar");
        put(goodRepl, jarReplacement);
        p.entries[beta].replacement = goodPatch;
        p.entries[repl].replacement = goodRepl;
        error.clear();
        auto ok = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY2(ok.staging, qPrintable(error));
        QCOMPARE(ok.components.patches.size(), 3);
        QCOMPARE(ok.components.patches.at(0).hash, hAlpha);
        QVERIFY(ok.components.patches.at(0).enabled);
        QCOMPARE(ok.components.patches.at(0).name, QString("alpha.jar"));
        QCOMPARE(ok.components.patches.at(1).hash, hBeta);
        QVERIFY(ok.components.patches.at(1).enabled);
        QCOMPARE(ok.components.patches.at(2).hash, hGamma);
        QVERIFY(!ok.components.patches.at(2).enabled);
        QCOMPARE(ok.components.replacement, hReplacement);
        QCOMPARE(ok.components.replacementName, QString("client-repl.jar"));
        QVERIFY(ok.components.replacementEnabled);
        QCOMPARE(ok.components.lwjgl, QString());
        QCOMPARE(ok.components.optiFine, QString());

        InstanceRequest request;
        request.versionDirectory = ok.versionDirectory;
        request.javaExecutable = ok.java;
        request.name = "组件实例";
        InstanceStore store(g.temp.filePath("instances.json"));
        const auto created = packs::commit(store, request, ok, &error);
        QVERIFY2(created.isValid(), qPrintable(error));
        QCOMPARE(created.components.minecraft, QString("1.20.1"));
        QCOMPARE(created.components.loader, QString("none"));
        QCOMPARE(created.components.patches.size(), 3);
        QCOMPARE(created.components.patches.at(1).hash, hBeta);
        QVERIFY(!created.components.patches.at(2).enabled);
        QCOMPARE(created.components.replacement, hReplacement);
        QCOMPARE(created.components.replacementName, QString("client-repl.jar"));
        QVERIFY(created.components.replacementEnabled);
        QVERIFY(QFileInfo::exists(created.directory + "/.launcher/components/blobs/" + hAlpha + ".jar"));
        QVERIFY(QFileInfo::exists(created.directory + "/.launcher/components/blobs/" + hBeta + ".jar"));
        QVERIFY(QFileInfo::exists(created.directory + "/.launcher/components/blobs/" + hGamma + ".jar"));
        QVERIFY(QFileInfo::exists(created.directory + "/.launcher/components/blobs/" + hReplacement + ".jar"));
        QCOMPARE(sha256hex(content(created.directory + "/.launcher/components/blobs/" + hBeta + ".jar")), hBeta);
        QCOMPARE(sha256hex(content(created.directory + "/.launcher/components/blobs/" + hReplacement + ".jar")), hReplacement);
        // 组件绝不能被当成普通文件复制到实例里。
        QVERIFY(!QFileInfo::exists(created.directory + "/.lqj-patches"));
        QVERIFY(!QFileInfo::exists(created.directory + "/mods/alpha.jar"));
        QVERIFY(!QFileInfo::exists(created.directory + "/mods/beta.jar"));
        QCOMPARE(content(created.directory + "/config/app.toml"), QByteArray("hello"));
        QVERIFY(QFileInfo::exists(created.directory + "/.launcher/pack.json"));
        InstanceStore reloaded(g.temp.filePath("instances.json"));
        QVERIFY(reloaded.load());
        QCOMPARE(reloaded.instance(created.id).components.patches.size(), 3);
        QCOMPARE(reloaded.instance(created.id).components.patches.at(0).hash, hAlpha);
    }

    // 独立 OptiFine 导入：必须手选匹配的官方安装包；错误文件/错误构建被拒绝；
    // 已就绪的同版同构建目录直接复用，绝不把原版版本目录当成 OptiFine 实例。
    void optiFineStandaloneImportReusesExactProfile()
    {
        LocalGame g;
        writeVanillaForOptiFine(g);
        installOptiFineProfile(g);
        const auto root = lqjFolder(g, "独立OptiFine", "none", "",
                                    "{\"schema\":1,\"optiFine\":\"HD_U_I6\"}");
        QString error;
        auto p = packs::inspectSource(root, {}, &error);
        QVERIFY2(error.size() == 0, qPrintable(error));
        const int opti = entryWithKind(p, "optifine", "OptiFine HD U I6 安装包");
        QVERIFY2(opti >= 0, "预览缺少 OptiFine 安装包条目");
        QVERIFY(p.entries.at(opti).file.required);
        QVERIFY(p.entries.at(opti).file.source.size() == 0);

        auto failed = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY(!failed.staging);
        QVERIFY2(error.contains("1 个文件未能取得"), qPrintable(error));
        QVERIFY2(p.entries.at(opti).error.contains("OptiFine 安装包"), qPrintable(p.entries.at(opti).error));

        // 构建不匹配的官方安装包（HD_U_I5）被拒绝。
        const auto i5 = QFINDTESTDATA("fixtures/optifine/OptiFine_1.20.1_HD_U_I5.synthetic.jar");
        QVERIFY2(!i5.isEmpty(), "缺少 OptiFine I5 测试夹具");
        p.entries[opti].replacement = i5;
        error.clear();
        failed = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY(!failed.staging);
        QVERIFY2(p.entries.at(opti).error.contains("不匹配"), qPrintable(p.entries.at(opti).error));
        QVERIFY(error.contains("1 个文件未能取得"));
        // 不是 OptiFine 安装包的文件（普通 JAR）同样拒绝。
        const auto notOptiFine = g.temp.filePath("picked/not-optifine.jar");
        put(notOptiFine, storedJar(QStringLiteral("plain")));
        p.entries[opti].replacement = notOptiFine;
        error.clear();
        failed = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY(!failed.staging);
        QVERIFY2(p.entries.at(opti).error.contains("OptiFine 安装包"), qPrintable(p.entries.at(opti).error));
        {
            InstanceStore none(g.temp.filePath("instances.json"));
            none.load();
            QCOMPARE(none.instances().size(), 0);
        }

        // 正确的官方安装包：按原流程核对并安装/复用，不写成普通模组。
        const auto i6 = QFINDTESTDATA("fixtures/optifine/OptiFine_1.20.1_HD_U_I6.synthetic.jar");
        QVERIFY2(!i6.isEmpty(), "缺少 OptiFine I6 测试夹具");
        p.entries[opti].replacement = i6;
        error.clear();
        auto ok = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY2(ok.staging, qPrintable(error));
        const auto expectedVersion = g.game + "/versions/1.20.1-OptiFine_HD_U_I6";
        QCOMPARE(ok.versionDirectory, expectedVersion);
        QVERIFY(ok.versionDirectory != g.version);
        QCOMPARE(ok.components.optiFine, QString("HD_U_I6"));
        QVERIFY(ok.components.optiFineMod.size() == 0);
        QVERIFY(ok.components.optiFineHash.size() == 0);
        QCOMPARE(ok.components.loader, QString("none"));
        InstanceRequest request;
        request.versionDirectory = ok.versionDirectory;
        request.javaExecutable = ok.java;
        request.name = "独立OptiFine实例";
        InstanceStore store(g.temp.filePath("instances.json"));
        const auto created = packs::commit(store, request, ok, &error);
        QVERIFY2(created.isValid(), qPrintable(error));
        QCOMPARE(created.versionDirectory, expectedVersion);
        QCOMPARE(created.components.optiFine, QString("HD_U_I6"));
        QVERIFY(created.components.optiFineMod.size() == 0);
        QVERIFY(created.components.optiFineHash.size() == 0);
        QVERIFY(QDir(created.directory + "/mods").entryList(QDir::Files).isEmpty());
        QCOMPARE(content(created.directory + "/config/app.toml"), QByteArray("hello"));
        // 原版版本目录保持不动。
        QVERIFY(QFileInfo::exists(g.version + "/1.20.1.jar"));
    }

    // Forge + OptiFine 组合导入：只接受发布方记载的精确组合，把官方安装器产出的受管
    // 组合模组缓存进实例并按哈希放入 mods/，安装包本身不放进 mods/；冲突同名文件不覆盖。
    void optiFineForgeCombinationCachesManagedMod()
    {
        LocalGame g;
        writeVanillaForOptiFine(g);
        installForgeProfile(g);
        installOptiFineProfile(g);
        const auto root = lqjFolder(g, "组合OptiFine", "forge", "47.2.18",
                                    "{\"schema\":1,\"optiFine\":\"HD_U_I6\"}");
        const auto package = QFINDTESTDATA("fixtures/optifine/OptiFine_1.20.1_HD_U_I6.synthetic.jar");
        QVERIFY2(!package.isEmpty(), "缺少 OptiFine I6 测试夹具");
        QString error;
        auto p = packs::inspectSource(root, {}, &error);
        QVERIFY2(error.size() == 0, qPrintable(error));
        const int opti = entryWithKind(p, "optifine", "OptiFine HD U I6 安装包");
        QVERIFY(opti >= 0);
        p.entries[opti].replacement = package;
        auto ok = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY2(ok.staging, qPrintable(error));
        QCOMPARE(ok.versionDirectory, g.game + "/versions/1.20.1-forge-47.2.18");
        QCOMPARE(ok.components.minecraft, QString("1.20.1"));
        QCOMPARE(ok.components.loader, QString("forge"));
        QCOMPARE(ok.components.loaderVersion, QString("47.2.18"));
        QCOMPARE(ok.components.optiFine, QString("HD_U_I6"));
        QCOMPARE(ok.components.optiFineMod, QString("OptiFine-1.20.1_HD_U_I6.jar"));
        QCOMPARE(ok.components.optiFineHash.size(), 64);
        const QByteArray modBytes = content(ok.staging->filePath("instance/mods/OptiFine-1.20.1_HD_U_I6.jar"));
        QVERIFY(modBytes.size() > 0);
        QCOMPARE(sha256hex(modBytes), ok.components.optiFineHash);
        // 放入 mods/ 的是官方安装器产出的受管组合模组，不是下载到的安装包本身。
        QVERIFY(modBytes != content(package));

        InstanceRequest request;
        request.versionDirectory = ok.versionDirectory;
        request.javaExecutable = ok.java;
        request.name = "组合实例";
        InstanceStore store(g.temp.filePath("instances.json"));
        const auto created = packs::commit(store, request, ok, &error);
        QVERIFY2(created.isValid(), qPrintable(error));
        QCOMPARE(created.components.loader, QString("forge"));
        QCOMPARE(created.components.optiFine, QString("HD_U_I6"));
        QCOMPARE(created.components.optiFineMod, QString("OptiFine-1.20.1_HD_U_I6.jar"));
        QCOMPARE(created.components.optiFineHash, ok.components.optiFineHash);
        QCOMPARE(content(created.directory + "/mods/OptiFine-1.20.1_HD_U_I6.jar"), modBytes);
        QVERIFY(QFileInfo::exists(created.directory + "/.launcher/components/blobs/"
                                  + ok.components.optiFineHash + ".jar"));
        InstanceStore reloaded(g.temp.filePath("instances.json"));
        QVERIFY(reloaded.load());
        QCOMPARE(reloaded.instance(created.id).components.optiFineMod, QString("OptiFine-1.20.1_HD_U_I6.jar"));
    }

    // OptiFine 安装包不可随包：把它放进 data/ 的整合包在读取阶段被拒绝，不会当普通模组导入。
    void optiFineBinaryCannotBeBundled()
    {
        LocalGame g;
        const auto root = lqjFolder(g, "冲突组合", "forge", "47.2.18",
                                    "{\"schema\":1,\"optiFine\":\"HD_U_I6\"}");
        put(root + "/data/mods/OptiFine-1.20.1_HD_U_I6.jar", "unrelated mod content");
        QString error;
        auto p = packs::inspectSource(root, {}, &error);
        QVERIFY2(p.entries.isEmpty(), "带 OptiFine 二进制的整合包不应被接受");
        QVERIFY2(error.contains("OptiFine"), qPrintable(error));
        InstanceStore none(g.temp.filePath("instances.json"));
        none.load();
        QCOMPARE(none.instances().size(), 0);
    }

    // 作者随包提供、默认启用的补丁：玩家在预览里取消勾选即禁用，实例仍保留该补丁的
    // 哈希/名称与缓存（便于以后重新启用），但不会生效；重新勾选后恢复启用。
    void bundledPatchUncheckKeepsDisabledStateAndCache()
    {
        LocalGame g;
        qputenv("XDG_DATA_HOME", g.temp.filePath("data").toUtf8());
        qputenv("XDG_CONFIG_HOME", g.temp.filePath("config").toUtf8());
        qputenv("XDG_CACHE_HOME", g.temp.filePath("cache").toUtf8());
        const auto jar = storedJar(QStringLiteral("toggle"));
        const auto hash = sha256hex(jar);
        const QString components = QStringLiteral(
            "{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"toggle.jar\",\"enabled\":true,\"bundled\":true}]}")
            .arg(hash);
        const auto root = lqjFolder(g, "禁用补丁包", "none", "", components);
        put(root + "/data/.lqj-patches/" + hash + ".jar", jar);
        QString error;
        auto p = packs::inspectSource(root, {}, &error);
        QVERIFY2(error.size() == 0, qPrintable(error));
        const int toggle = entryWithKind(p, "patch", "toggle.jar");
        QVERIFY(toggle >= 0);
        QVERIFY(p.entries.at(toggle).selected);

        // 取消勾选：随包补丁禁用，不生效，但状态与缓存仍保留。
        p.entries[toggle].selected = false;
        error.clear();
        auto ok = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY2(ok.staging, qPrintable(error));
        QCOMPARE(ok.components.patches.size(), 1);
        QCOMPARE(ok.components.patches.at(0).hash, hash);
        QCOMPARE(ok.components.patches.at(0).name, QString("toggle.jar"));
        QVERIFY(!ok.components.patches.at(0).enabled);
        QVERIFY(QFileInfo::exists(ok.staging->filePath("instance/.launcher/components/blobs/" + hash + ".jar")));
        InstanceRequest request;
        request.versionDirectory = ok.versionDirectory;
        request.javaExecutable = ok.java;
        request.name = "禁用补丁实例";
        InstanceStore store(g.temp.filePath("instances.json"));
        const auto created = packs::commit(store, request, ok, &error);
        QVERIFY2(created.isValid(), qPrintable(error));
        QCOMPARE(created.components.patches.size(), 1);
        QVERIFY(!created.components.patches.at(0).enabled);
        QVERIFY(QFileInfo::exists(created.directory + "/.launcher/components/blobs/" + hash + ".jar"));
        QVERIFY(!QFileInfo::exists(created.directory + "/mods/toggle.jar"));

        // 重新勾选后再次准备：启用状态恢复，缓存仍按同一哈希一份。
        p.entries[toggle].selected = true;
        error.clear();
        auto again = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY2(again.staging, qPrintable(error));
        QCOMPARE(again.components.patches.size(), 1);
        QVERIFY(again.components.patches.at(0).enabled);
        QCOMPARE(sha256hex(content(again.staging->filePath("instance/.launcher/components/blobs/" + hash + ".jar"))), hash);
    }

    // 不支持的 OptiFine/LWJGL 组合与不合法的组件声明都在准备/读取阶段明确拒绝：
    // 不静默退化成普通版本，也不执行包内脚本、命令或任意路径。
    void componentsRejectUnsupportedCombinationsAndInvalidPlans()
    {
        LocalGame g;
        QString error;
        const auto fabric = lqjFolder(g, "FabricOptiFine", "fabric", "0.16.10",
                                      "{\"schema\":1,\"optiFine\":\"HD_U_I6\"}");
        QVERIFY2(packs::inspectSource(fabric, {}, &error).entries.isEmpty(), qPrintable(error));
        QVERIFY2(error.contains("不支持的 OptiFine 组合"), qPrintable(error));
        error.clear();
        const auto badForge = lqjFolder(g, "ForgeBad", "forge", "47.1.0",
                                        "{\"schema\":1,\"optiFine\":\"HD_U_I6\"}");
        QVERIFY2(packs::inspectSource(badForge, {}, &error).entries.isEmpty(), qPrintable(error));
        QVERIFY2(error.contains("不支持的 OptiFine 组合"), qPrintable(error));
        error.clear();
        // LWJGL 请求本机没有同代兼容库：准备阶段提前说明，不创建实例。
        const auto lwjgl = lqjFolder(g, "LWJGL缺失", "none", "", "{\"schema\":1,\"lwjgl\":\"3.3.2\"}");
        auto p = packs::inspectSource(lwjgl, {}, &error);
        QVERIFY2(error.size() == 0, qPrintable(error));
        auto failed = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY(!failed.staging);
        QVERIFY2(error.contains("LWJGL"), qPrintable(error));
        {
            InstanceStore none(g.temp.filePath("instances.json"));
            none.load();
            QCOMPARE(none.instances().size(), 0);
        }
        // 组件声明里的任意路径/命令/未知组件在读取阶段拒绝。
        error.clear();
        const auto evil = lqjFolder(g, "恶意组件", "none", "", "{\"schema\":1,\"optiFine\":\"../../bin/sh\"}");
        QVERIFY(packs::inspectSource(evil, {}, &error).entries.isEmpty());
        QVERIFY2(error.contains("组件"), qPrintable(error));
        error.clear();
        const auto unknown = lqjFolder(g, "未知组件", "none", "", "{\"schema\":1,\"command\":\"rm -rf /\"}");
        QVERIFY(packs::inspectSource(unknown, {}, &error).entries.isEmpty());
        QVERIFY2(error.contains("组件"), qPrintable(error));
        error.clear();
        const auto badName = lqjFolder(g, "坏文件名", "none", "",
            "{\"schema\":1,\"patches\":[{\"hash\":\"0000000000000000000000000000000000000000000000000000000000000000\",\"name\":\"../evil.jar\",\"enabled\":true,\"bundled\":false}]}");
        QVERIFY(packs::inspectSource(badName, {}, &error).entries.isEmpty());
        QVERIFY2(error.contains("组件"), qPrintable(error));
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

    // 缺件重试的暂存缓存：显式手选的补齐文件每轮都要重新校验，上一轮正确的旧缓存不能顶替
    // 本轮换选的错误文件；没有手选文件时才复用上一轮已下载或已校验的普通暂存文件。
    void missingRetryRevalidatesManualReplacementAndReusesCache()
    {
        LocalGame g;
        qputenv("XDG_DATA_HOME", g.temp.filePath("data").toUtf8());
        qputenv("XDG_CONFIG_HOME", g.temp.filePath("config").toUtf8());
        qputenv("XDG_CACHE_HOME", g.temp.filePath("cache").toUtf8());
        const QByteArray bytesA = "mod-alpha";
        const QByteArray bytesB = "mod-bravo";
        const auto root = g.temp.filePath("lqj-retry-cache");
        put(root + "/game.txt", "minecraft=1.20.1\nloader=none\nloaderVersion=\n");
        put(root + "/name.txt", "name=重试缓存包\nicon=\ndescription=\n");
        put(root + "/version.txt", "1.0.0\n");
        // 两个待补齐模组：FTB 记录没有直链且版本号不是数字，补齐前确定性失败，不访问外网。
        packs::File modA;
        modA.path = "mods/alpha.jar";
        modA.platform = "ftb";
        modA.projectId = "101";
        modA.versionId = "alpha-v1";
        modA.title = "Alpha";
        modA.sha256 = sha256hex(bytesA);
        modA.size = bytesA.size();
        packs::File modB;
        modB.path = "mods/bravo.jar";
        modB.platform = "ftb";
        modB.projectId = "102";
        modB.versionId = "bravo-v1";
        modB.title = "Bravo";
        modB.sha256 = sha256hex(bytesB);
        modB.size = bytesB.size();
        put(root + "/mods.txt", packs::modLine(modA).toUtf8() + "\n" + packs::modLine(modB).toUtf8() + "\n");
        const auto pickedGoodA = g.temp.filePath("picked/alpha-good.jar");
        const auto pickedWrongA = g.temp.filePath("picked/alpha-wrong.jar");
        const auto pickedGoodA2 = g.temp.filePath("picked/alpha-good-2.jar");
        const auto pickedGoodB = g.temp.filePath("picked/bravo-good.jar");
        put(pickedGoodA, bytesA);
        put(pickedWrongA, "mod-omega"); // 与声明等大（9 字节）但内容不同
        QCOMPARE(QFileInfo(pickedWrongA).size(), qint64(modA.size));
        put(pickedGoodA2, bytesA);
        put(pickedGoodB, bytesB);

        QString error;
        auto p = packs::inspectSource(root, {}, &error);
        QVERIFY2(error.size() == 0, qPrintable(error));
        QCOMPARE(p.entries.size(), 2);
        int a = -1, b = -1;
        for (int i = 0; i < p.entries.size(); ++i) {
            if (p.entries.at(i).file.path == modA.path) a = i;
            if (p.entries.at(i).file.path == modB.path) b = i;
        }
        QVERIFY2(a >= 0 && b >= 0, "预览缺少两个待补齐的模组条目");

        // 第一次失败：手选 A 正确、B 缺失；A 通过校验并留在暂存缓存，不创建实例。
        p.entries[a].replacement = pickedGoodA;
        error.clear();
        auto failed = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY(!failed.staging);
        QVERIFY2(error.contains("1 个文件未能取得"), qPrintable(error));
        QVERIFY2(p.entries.at(a).error.size() == 0, qPrintable(p.entries.at(a).error));
        QVERIFY2(p.entries.at(b).error.contains("手动选择"), qPrintable(p.entries.at(b).error));
        {
            InstanceStore none(g.temp.filePath("instances.json"));
            none.load();
            QCOMPARE(none.instances().size(), 0);
        }

        // 第二次失败：把 A 换成等大但内容错误的文件，同时补齐 B。A 是显式手选，必须重新
        // 校验，不能被第一轮留下的正确 A 缓存顶替；A 校验失败且整次准备不提交。
        p.entries[a].replacement = pickedWrongA;
        p.entries[b].replacement = pickedGoodB;
        error.clear();
        failed = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY2(!failed.staging, "A 换错文件后不得准备成功或提交");
        // 首轮成功后 File 会补记 SHA-1，故这里按内容不符断言（SHA-1 或 SHA-256 任一校验失败）。
        QVERIFY2(p.entries.at(a).error.contains("校验失败，文件内容与来源不一致"), qPrintable(p.entries.at(a).error));
        QVERIFY2(p.entries.at(b).error.size() == 0, qPrintable(p.entries.at(b).error));
        QVERIFY2(error.contains("1 个文件未能取得"), qPrintable(error));
        {
            InstanceStore none(g.temp.filePath("instances.json"));
            none.load();
            QCOMPARE(none.instances().size(), 0);
        }
        QVERIFY2(QDir(g.game + "/instances").entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).size() == 0,
                 "校验失败后不应残留暂存目录");

        // 第三次：A 换回正确文件、B 保持补齐，全齐后成功；写入实例的是两份校验后的字节。
        p.entries[a].replacement = pickedGoodA2;
        error.clear();
        auto ok = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY2(ok.staging, qPrintable(error));
        QCOMPARE(content(ok.staging->filePath("instance") + "/mods/alpha.jar"), bytesA);
        QCOMPARE(content(ok.staging->filePath("instance") + "/mods/bravo.jar"), bytesB);
        InstanceRequest request;
        request.versionDirectory = ok.versionDirectory;
        request.javaExecutable = ok.java;
        request.name = "重试缓存实例";
        InstanceStore store(g.temp.filePath("instances.json"));
        const auto created = packs::commit(store, request, ok, &error);
        QVERIFY2(created.isValid(), qPrintable(error));
        QCOMPARE(content(created.directory + "/mods/alpha.jar"), bytesA);
        QCOMPARE(content(created.directory + "/mods/bravo.jar"), bytesB);
        QCOMPARE(store.instances().size(), 1);

        // 无手选文件时复用上一轮已校验的普通暂存文件：对应成功下载的模组在缺件重试时
        // 不应重新下载。清空 B 的手选后，B 直接复用暂存文件而不是再尝试联网取得。
        p.entries[b].replacement.clear();
        error.clear();
        auto reused = packs::prepare(&p, g.setup, {}, &error);
        QVERIFY2(reused.staging, qPrintable(error));
        QVERIFY2(p.entries.at(b).error.size() == 0, qPrintable(p.entries.at(b).error));
        QCOMPARE(content(reused.staging->filePath("instance") + "/mods/alpha.jar"), bytesA);
        QCOMPARE(content(reused.staging->filePath("instance") + "/mods/bravo.jar"), bytesB);
    }
};

QTEST_GUILESS_MAIN(PackFlowTest)
#include "tst_packworkflow.moc"
