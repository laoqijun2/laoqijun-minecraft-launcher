#include "packtypes.h"
#include "packarchive.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <functional>

using namespace packs;

namespace {

bool put(const QString &path, const QByteArray &data)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return file.write(data) == data.size();
}

QString hexOf(const QByteArray &data, QCryptographicHash::Algorithm algorithm)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, algorithm).toHex());
}
QString sha1hex(const QByteArray &data) { return hexOf(data, QCryptographicHash::Sha1); }
QString sha256hex(const QByteArray &data) { return hexOf(data, QCryptographicHash::Sha256); }
QString sha512hex(const QByteArray &data) { return hexOf(data, QCryptographicHash::Sha512); }

QByteArray readAll(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QStringList pathList(const Manifest &manifest)
{
    QStringList result;
    for (const File &file : manifest.files)
        result << (file.path.isEmpty() ? QStringLiteral("<empty>") : file.path);
    return result;
}

const File *entryAt(const Manifest &manifest, const QString &path)
{
    for (const File &file : manifest.files)
        if (file.path == path) return &file;
    return nullptr;
}

bool makeLqj(const QString &root,
             const QByteArray &game = QByteArray("minecraft=1.20.1\nloader=none\nloaderVersion=\n"),
             const QByteArray &name = QByteArray("name=Test Pack\nicon=grass\ndescription=desc\n"),
             const QByteArray &version = QByteArray("1.0.0\n"))
{
    return put(root + "/game.txt", game) && put(root + "/name.txt", name)
        && put(root + "/version.txt", version) && QDir().mkpath(root + "/data");
}

} // namespace

class PackFormatTest : public QObject {
    Q_OBJECT
private slots:
    void lqjRoundTripThroughArchive();
    void lqjWrapperAndModsPriority();
    void lqjRejectsUnsafeAndMalformed();
    void lqjComponentPlanRoundTrip();
    void lqjBundledPatchAndReservedArea();
    void lqjRejectsInvalidComponents();
    void multiMcPrism();
    void multiMcVariantsAndErrors();
    void hmclFormats();
    void hmclErrors();
    void curseForge();
    void curseForgeVariantsAndErrors();
    void modrinth();
    void modrinthErrors();
    void ftbApp();
    void ftbVariantsAndErrors();
    void ftbModernManifestPaths();
    void ftbAppDirectory();
    void ftbRealSamples();
    void mcbbs();
    void mcbbsVariantsAndErrors();
    void genericManifest();
    void genericManifestErrors();
    void wrapperAndRootErrors();
    void symlinksRejected();
    void modLineAndParseModLine();
    void parseModLineErrors();
    void modLineRejectsInvalidRecords();
};

void PackFormatTest::lqjRoundTripThroughArchive()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QByteArray remoteData("remote-content");
    const QByteArray localMod("local-mod");
    const QString instance = temp.filePath("inst");
    QVERIFY(put(instance + "/mods/local.jar", localMod));
    QVERIFY(put(instance + "/config/配置.txt", QByteArray("hello")));

    Manifest manifest;
    manifest.name = QString::fromUtf8("游乐场");
    manifest.version = QStringLiteral("2.1.0");
    manifest.icon = QStringLiteral("applications-games");
    manifest.minecraft = QStringLiteral("1.20.1");
    manifest.loader = QStringLiteral("fabric");
    manifest.loaderVersion = QStringLiteral("0.15.0");
    manifest.description = QString::fromUtf8("第一行\n第二行 \\ 结束");
    File remote;
    remote.path = QStringLiteral("mods/remote.jar");
    remote.platform = QStringLiteral("curseforge");
    remote.projectId = QStringLiteral("123");
    remote.versionId = QStringLiteral("456");
    remote.title = QStringLiteral("remote.jar");
    remote.sha1 = sha1hex(remoteData);
    remote.sha256 = sha256hex(remoteData);
    remote.size = remoteData.size();
    remote.alternatePlatform = QStringLiteral("modrinth");
    remote.alternateProjectId = QStringLiteral("proj");
    remote.alternateVersionId = QStringLiteral("ver");
    manifest.files << remote;

    const QString archive = temp.filePath("测试.7z");
    QString error;
    QVERIFY2(writeLqj(instance, manifest, {QStringLiteral("mods/local.jar"), QStringLiteral("config/配置.txt")},
                      archive, Context{}, &error), qPrintable(error));
    QVERIFY(readAll(archive).startsWith(QByteArray::fromHex("377abcaf271c")));
    const QString unpacked = temp.filePath("unpacked");
    QVERIFY(QDir().mkpath(unpacked));
    QVERIFY2(unpack(archive, unpacked, Context{}, &error), qPrintable(error));

    Manifest parsed;
    error = QStringLiteral("stale");
    QVERIFY2(parse(unpacked, &parsed, &error), qPrintable(error));
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(parsed.format, QStringLiteral("LQJ"));
    QCOMPARE(parsed.name, manifest.name);
    QCOMPARE(parsed.version, manifest.version);
    QCOMPARE(parsed.icon, manifest.icon);
    QCOMPARE(parsed.description, manifest.description);
    QCOMPARE(parsed.minecraft, QStringLiteral("1.20.1"));
    QCOMPARE(parsed.loader, QStringLiteral("fabric"));
    QCOMPARE(parsed.loaderVersion, QStringLiteral("0.15.0"));
    QCOMPARE(pathList(parsed).join(QStringLiteral("|")), QStringLiteral("config/配置.txt|mods/local.jar|mods/remote.jar"));

    const File *config = entryAt(parsed, QStringLiteral("config/配置.txt"));
    QVERIFY(config);
    QCOMPARE(config->source, QStringLiteral("data/config/配置.txt"));
    QVERIFY(config->urls.isEmpty());
    QVERIFY(config->platform.isEmpty());
    QCOMPARE(config->required, true);
    const File *local = entryAt(parsed, QStringLiteral("mods/local.jar"));
    QVERIFY(local);
    QCOMPARE(local->source, QStringLiteral("data/mods/local.jar"));
    const File *remoteOut = entryAt(parsed, QStringLiteral("mods/remote.jar"));
    QVERIFY(remoteOut);
    QVERIFY(remoteOut->source.isEmpty());
    QCOMPARE(remoteOut->platform, QStringLiteral("curseforge"));
    QCOMPARE(remoteOut->projectId, QStringLiteral("123"));
    QCOMPARE(remoteOut->versionId, QStringLiteral("456"));
    QCOMPARE(remoteOut->title, QStringLiteral("remote.jar"));
    QCOMPARE(remoteOut->sha1, sha1hex(remoteData));
    QCOMPARE(remoteOut->sha256, sha256hex(remoteData));
    QCOMPARE(remoteOut->size, qint64(remoteData.size()));
    QCOMPARE(remoteOut->alternatePlatform, QStringLiteral("modrinth"));
    QCOMPARE(remoteOut->alternateProjectId, QStringLiteral("proj"));
    QCOMPARE(remoteOut->alternateVersionId, QStringLiteral("ver"));
    QCOMPARE(remoteOut->required, true);
    QVERIFY(remoteOut->urls.isEmpty());
    QVERIFY(!QFileInfo::exists(unpacked + "/data/mods/remote.jar"));
}

void PackFormatTest::lqjWrapperAndModsPriority()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath("root");
    const QString pack = root + "/packdir";
    const QByteArray remote("remote-mod");
    const QByteArray modsText = QStringLiteral(
        R"({"platform":"modrinth","projectId":"A","versionId":"B","path":"mods/remote.jar","sha512":"%1","size":6,"title":"Remote Mod"})"
        "\n"
        R"({"platform":"curseforge","projectId":"123","versionId":"456","path":"mods/cf.jar"})"
        "\n").arg(sha512hex(remote)).toUtf8();
    QVERIFY(makeLqj(pack,
                    QByteArray("minecraft=1.20.1\nloader=none\nloaderVersion=\n"),
                    QByteArray("name=Wrapper Pack\nicon=icon-id\ndescription=第一行\\n第二行\\\\结束\n"),
                    QByteArray("1.2.0\n")));
    QVERIFY(put(pack + "/mods.txt", modsText));
    QVERIFY(put(pack + "/data/config/a.toml", "toml"));
    QVERIFY(put(pack + "/data/mods/local.jar", "local"));
    QVERIFY(put(pack + "/data/mods/remote.jar", "conflict"));
    QVERIFY(put(root + "/README.txt", "junk"));
    QVERIFY(put(root + "/.DS_Store", "junk"));
    QVERIFY(put(root + "/__MACOSX/._junk", "junk"));

    QString error;
    Manifest manifest;
    QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
    QCOMPARE(manifest.format, QStringLiteral("LQJ"));
    QCOMPARE(manifest.name, QStringLiteral("Wrapper Pack"));
    QCOMPARE(manifest.icon, QStringLiteral("icon-id"));
    QCOMPARE(manifest.version, QStringLiteral("1.2.0"));
    QCOMPARE(manifest.description, QString::fromUtf8("第一行\n第二行\\结束"));
    QCOMPARE(manifest.loader, QStringLiteral("none"));
    QCOMPARE(manifest.loaderVersion, QString());
    QCOMPARE(pathList(manifest).join(QStringLiteral("|")), QStringLiteral("config/a.toml|mods/cf.jar|mods/local.jar|mods/remote.jar"));
    const File *config = entryAt(manifest, QStringLiteral("config/a.toml"));
    QVERIFY(config);
    QCOMPARE(config->source, QStringLiteral("packdir/data/config/a.toml"));
    const File *local = entryAt(manifest, QStringLiteral("mods/local.jar"));
    QVERIFY(local);
    QCOMPARE(local->source, QStringLiteral("packdir/data/mods/local.jar"));
    const File *remoteEntry = entryAt(manifest, QStringLiteral("mods/remote.jar"));
    QVERIFY(remoteEntry);
    QVERIFY(remoteEntry->source.isEmpty());
    QCOMPARE(remoteEntry->platform, QStringLiteral("modrinth"));
    QCOMPARE(remoteEntry->projectId, QStringLiteral("A"));
    QCOMPARE(remoteEntry->versionId, QStringLiteral("B"));
    QCOMPARE(remoteEntry->title, QStringLiteral("Remote Mod"));
    QCOMPARE(remoteEntry->sha512, sha512hex(remote));
    QCOMPARE(remoteEntry->size, qint64(6));
    QVERIFY(remoteEntry->sha1.isEmpty());
    QCOMPARE(remoteEntry->required, true);
    const File *cf = entryAt(manifest, QStringLiteral("mods/cf.jar"));
    QVERIFY(cf);
    QCOMPARE(cf->platform, QStringLiteral("curseforge"));
    QCOMPARE(cf->projectId, QStringLiteral("123"));
    QCOMPARE(cf->versionId, QStringLiteral("456"));
    QVERIFY(cf->source.isEmpty());
    bool warned = false;
    for (const QString &warning : manifest.warnings)
        if (warning.contains(QStringLiteral("data/")) && warning.contains(QStringLiteral("mods/remote.jar"))) warned = true;
    QVERIFY(warned);

    // 目录模式：直接选包装文件夹，结果一致，只是 source 不再带包装前缀。
    Manifest direct;
    QVERIFY2(parse(pack, &direct, &error), qPrintable(error));
    QCOMPARE(pathList(direct), pathList(manifest));
    QCOMPARE(manifest.name, direct.name);
    const File *directConfig = entryAt(direct, QStringLiteral("config/a.toml"));
    QVERIFY(directConfig);
    QCOMPARE(directConfig->source, QStringLiteral("data/config/a.toml"));
    const File *directMod = entryAt(direct, QStringLiteral("mods/local.jar"));
    QVERIFY(directMod);
    QCOMPARE(directMod->source, QStringLiteral("data/mods/local.jar"));
}

void PackFormatTest::lqjRejectsUnsafeAndMalformed()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    int index = 0;
    auto expectFail = [&](const QString &label, const std::function<void(const QString &)> &mutate) {
        const QString root = temp.filePath(QStringLiteral("case-%1-%2").arg(++index).arg(label));
        QVERIFY2(makeLqj(root), qPrintable(label));
        mutate(root);
        Manifest manifest;
        QString error;
        QVERIFY2(!parse(root, &manifest, &error), qPrintable(label));
        QVERIFY2(!error.isEmpty(), qPrintable(label));
        QVERIFY2(manifest.minecraft.isEmpty(), qPrintable(label));
    };
    auto mods = [](const char *line) {
        return [line](const QString &root) { QVERIFY(put(root + "/mods.txt", QByteArray(line) + "\n")); };
    };
    expectFail(QStringLiteral("traversal"), mods(R"({"platform":"modrinth","projectId":"A","versionId":"B","path":"../evil.jar"})"));
    expectFail(QStringLiteral("middle-traversal"), mods(R"({"platform":"modrinth","projectId":"A","versionId":"B","path":"mods/../evil.jar"})"));
    expectFail(QStringLiteral("absolute"), mods(R"({"platform":"modrinth","projectId":"A","versionId":"B","path":"/mods/x.jar"})"));
    expectFail(QStringLiteral("backslash"), mods(R"({"platform":"modrinth","projectId":"A","versionId":"B","path":"mods/a\\b.jar"})"));
    expectFail(QStringLiteral("colon"), mods(R"({"platform":"modrinth","projectId":"A","versionId":"B","path":"mods/a:b.jar"})"));
    expectFail(QStringLiteral("question"), mods(R"({"platform":"modrinth","projectId":"A","versionId":"B","path":"mods/a?.jar"})"));
    expectFail(QStringLiteral("reserved-name"), mods(R"({"platform":"modrinth","projectId":"A","versionId":"B","path":"mods/CON"})"));
    expectFail(QStringLiteral("trailing-dot"), mods(R"({"platform":"modrinth","projectId":"A","versionId":"B","path":"mods/a."})"));
    expectFail(QStringLiteral("outside-mods"), mods(R"({"platform":"modrinth","projectId":"A","versionId":"B","path":"config/x.jar"})"));
    expectFail(QStringLiteral("urls"), mods(R"({"platform":"modrinth","projectId":"A","versionId":"B","path":"mods/x.jar","urls":["https://example.com/x.jar"]})"));
    expectFail(QStringLiteral("missing-platform"), mods(R"({"projectId":"A","versionId":"B","path":"mods/x.jar"})"));
    expectFail(QStringLiteral("bad-sha512"), mods(R"({"platform":"modrinth","projectId":"A","versionId":"B","path":"mods/x.jar","sha512":"abcd"})"));
    expectFail(QStringLiteral("duplicate-mods"), [](const QString &root) {
        QVERIFY(put(root + "/mods.txt", QByteArray(
            R"({"platform":"modrinth","projectId":"A","versionId":"B","path":"mods/x.jar"})" "\n"
            R"({"platform":"curseforge","projectId":"1","versionId":"2","path":"mods/X.jar"})" "\n")));
    });
    expectFail(QStringLiteral("loader-no-version"), [](const QString &root) {
        QVERIFY(put(root + "/game.txt", "minecraft=1.20.1\nloader=fabric\nloaderVersion=\n"));
    });
    expectFail(QStringLiteral("loader-optifine"), [](const QString &root) {
        QVERIFY(put(root + "/game.txt", "minecraft=1.20.1\nloader=optifine\nloaderVersion=1.0\n"));
    });
    expectFail(QStringLiteral("vanilla-with-version"), [](const QString &root) {
        QVERIFY(put(root + "/game.txt", "minecraft=1.20.1\nloader=none\nloaderVersion=1.0\n"));
    });
    expectFail(QStringLiteral("empty-minecraft"), [](const QString &root) {
        QVERIFY(put(root + "/game.txt", "minecraft=\nloader=none\nloaderVersion=\n"));
    });
    expectFail(QStringLiteral("bad-minecraft"), [](const QString &root) {
        QVERIFY(put(root + "/game.txt", "minecraft=../1.20.1\nloader=none\nloaderVersion=\n"));
    });
    expectFail(QStringLiteral("two-versions"), [](const QString &root) {
        QVERIFY(put(root + "/version.txt", "1.0\n2.0\n"));
    });
    expectFail(QStringLiteral("empty-version"), [](const QString &root) {
        QVERIFY(put(root + "/version.txt", "\n"));
    });
    expectFail(QStringLiteral("missing-version"), [](const QString &root) {
        QVERIFY(QFile::remove(root + "/version.txt"));
    });
    expectFail(QStringLiteral("missing-name"), [](const QString &root) {
        QVERIFY(put(root + "/name.txt", "icon=grass\ndescription=desc\n"));
    });
    expectFail(QStringLiteral("missing-name-txt"), [](const QString &root) {
        QVERIFY(QFile::remove(root + "/name.txt"));
    });
    expectFail(QStringLiteral("malformed-line"), [](const QString &root) {
        QVERIFY(put(root + "/game.txt", "minecraft=1.20.1\nthis is not key value\n"));
    });
    expectFail(QStringLiteral("reserved-dir"), [](const QString &root) {
        QVERIFY(put(root + "/data/libraries/x.jar", "x"));
    });
    expectFail(QStringLiteral("launcher-dir"), [](const QString &root) {
        QVERIFY(put(root + "/data/.launcher/pack.json", "x"));
    });
    expectFail(QStringLiteral("symlink-file"), [](const QString &root) {
        QVERIFY(put(root + "/data/mods/keep.txt", "x"));
        const QString outside = QFileInfo(root).absolutePath() + "/outside-" + QFileInfo(root).fileName() + ".jar";
        QVERIFY(put(outside, "evil"));
        QVERIFY(QFile::link(outside, root + "/data/mods/link.jar"));
    });
    expectFail(QStringLiteral("mods-txt-link"), [](const QString &root) {
        const QString outside = QFileInfo(root).absolutePath() + "/outside-mods-" + QFileInfo(root).fileName() + ".txt";
        QVERIFY(put(outside, "x"));
        QVERIFY(QFile::link(outside, root + "/mods.txt"));
    });
}

void PackFormatTest::multiMcPrism()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath("mmc");
    const QByteArray packMeta = R"JSON({
      "formatVersion": 1,
      "components": [
        {"uid": "net.minecraft", "version": "1.20.1"},
        {"uid": "net.fabricmc.fabric-loader", "version": "0.15.0"},
        {"uid": "org.lwjgl3", "version": "3.3.3"},
        {"uid": "com.example.custom", "version": "1.0"}
      ]
    })JSON";
    QVERIFY(put(root + "/mmc-pack.json", packMeta));
    QVERIFY(put(root + "/instance.cfg",
               QByteArray("InstanceType=OneSix\nname=Alpha Pack\niconKey=grass\nnotes=line1\\nline2\nManagedPackVersionName=3.2.1\n")));
    QVERIFY(put(root + "/.minecraft/config/test.toml", "abc"));
    QVERIFY(put(root + "/.minecraft/mods/a.jar", "jar"));
    QVERIFY(put(root + "/.minecraft/saves/world/level.dat", "def"));
    QVERIFY(put(root + "/.minecraft/options.txt", "opt"));
    QVERIFY(put(root + "/patches/ignored.json", "{}"));

    QString error;
    Manifest manifest;
    QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
    QCOMPARE(manifest.format, QStringLiteral("MultiMC/Prism"));
    QCOMPARE(manifest.name, QStringLiteral("Alpha Pack"));
    QCOMPARE(manifest.icon, QStringLiteral("grass"));
    QCOMPARE(manifest.description, QStringLiteral("line1\nline2"));
    QCOMPARE(manifest.version, QStringLiteral("3.2.1"));
    QCOMPARE(manifest.minecraft, QStringLiteral("1.20.1"));
    QCOMPARE(manifest.loader, QStringLiteral("fabric"));
    QCOMPARE(manifest.loaderVersion, QStringLiteral("0.15.0"));
    QCOMPARE(pathList(manifest).join(QStringLiteral("|")), QStringLiteral("config/test.toml|mods/a.jar|options.txt|saves/world/level.dat"));
    const File *config = entryAt(manifest, QStringLiteral("config/test.toml"));
    QVERIFY(config);
    QCOMPARE(config->source, QStringLiteral(".minecraft/config/test.toml"));
    bool warned = false;
    for (const QString &warning : manifest.warnings)
        if (warning.contains(QStringLiteral("com.example.custom"))) warned = true;
    QVERIFY(warned);

    // 一层包装文件夹。
    const QString wrapperRoot = temp.filePath("wrapper");
    const QString inner = wrapperRoot + "/MyPack";
    QVERIFY(put(inner + "/mmc-pack.json", packMeta));
    QVERIFY(put(inner + "/instance.cfg", QByteArray("InstanceType=OneSix\nname=Wrapped\n")));
    QVERIFY(put(inner + "/.minecraft/mods/a.jar", "jar"));
    Manifest wrapped;
    QVERIFY2(parse(wrapperRoot, &wrapped, &error), qPrintable(error));
    QCOMPARE(wrapped.name, QStringLiteral("Wrapped"));
    const File *wrappedMod = entryAt(wrapped, QStringLiteral("mods/a.jar"));
    QVERIFY(wrappedMod);
    QCOMPARE(wrappedMod->source, QStringLiteral("MyPack/.minecraft/mods/a.jar"));
}

void PackFormatTest::multiMcVariantsAndErrors()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QString error;

    // Forge 组件版本去掉游戏版本前缀。
    {
        const QString root = temp.filePath("forge");
        QVERIFY(put(root + "/mmc-pack.json", R"({"formatVersion":1,"components":[{"uid":"net.minecraft","version":"1.20.1"},{"uid":"net.minecraftforge","version":"1.20.1-47.2.0"}]})"));
        QVERIFY(put(root + "/instance.cfg", "InstanceType=OneSix\nname=ForgePack\n"));
        QVERIFY(put(root + "/.minecraft/mods/x.jar", "x"));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.loader, QStringLiteral("forge"));
        QCOMPARE(manifest.loaderVersion, QStringLiteral("47.2.0"));
    }
    // NeoForge，游戏目录用 minecraft/。
    {
        const QString root = temp.filePath("neo");
        QVERIFY(put(root + "/mmc-pack.json", R"({"formatVersion":1,"components":[{"uid":"net.minecraft","version":"1.20.4"},{"uid":"net.neoforged","version":"20.4.237"}]})"));
        QVERIFY(put(root + "/instance.cfg", "InstanceType=OneSix\nname=NeoPack\n"));
        QVERIFY(put(root + "/minecraft/config/neo.toml", "neo"));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.loader, QStringLiteral("neoforge"));
        QCOMPARE(manifest.loaderVersion, QStringLiteral("20.4.237"));
        QCOMPARE(pathList(manifest).join(QStringLiteral("|")), QStringLiteral("config/neo.toml"));
        const File *file = entryAt(manifest, QStringLiteral("config/neo.toml"));
        QVERIFY(file);
        QCOMPARE(file->source, QStringLiteral("minecraft/config/neo.toml"));
    }
    // 旧式 MultiMC：无 mmc-pack.json，用 IntendedVersion，无加载器。
    {
        const QString root = temp.filePath("legacy");
        QVERIFY(put(root + "/instance.cfg", "InstanceType=OneSix\nname=LegacyPack\nIntendedVersion=1.12.2\n"));
        QVERIFY(put(root + "/.minecraft/mods/old.jar", "old"));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.minecraft, QStringLiteral("1.12.2"));
        QCOMPARE(manifest.loader, QStringLiteral("none"));
        QCOMPARE(manifest.loaderVersion, QString());
        QCOMPARE(pathList(manifest).join(QStringLiteral("|")), QStringLiteral("mods/old.jar"));
    }
    // 同时存在 .minecraft 与 minecraft 时优先 .minecraft 并提示。
    {
        const QString root = temp.filePath("both");
        QVERIFY(put(root + "/mmc-pack.json", R"({"formatVersion":1,"components":[{"uid":"net.minecraft","version":"1.20.1"}]})"));
        QVERIFY(put(root + "/instance.cfg", "InstanceType=OneSix\nname=Both\n"));
        QVERIFY(put(root + "/.minecraft/config/a.toml", "a"));
        QVERIFY(put(root + "/minecraft/config/b.toml", "b"));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(pathList(manifest).join(QStringLiteral("|")), QStringLiteral("config/a.toml"));
        QVERIFY(!manifest.warnings.isEmpty());
    }
    // 无游戏目录：仅清单，仍可导入。
    {
        const QString root = temp.filePath("nodir");
        QVERIFY(put(root + "/mmc-pack.json", R"({"formatVersion":1,"components":[{"uid":"net.minecraft","version":"1.20.1"}]})"));
        QVERIFY(put(root + "/instance.cfg", "InstanceType=OneSix\nname=NoDir\n"));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QVERIFY(manifest.files.isEmpty());
    }
    // 实例脚本、未知实例类型、多加载器、缺版本、缺游戏版本。
    QString lastError;
    auto expectFail = [&](const QString &label, const QByteArray &mmc, const QByteArray &cfg) {
        lastError.clear();
        const QString root = temp.filePath("bad-" + label);
        if (!mmc.isEmpty()) QVERIFY(put(root + "/mmc-pack.json", mmc));
        QVERIFY(put(root + "/instance.cfg", cfg));
        QVERIFY(put(root + "/.minecraft/mods/x.jar", "x"));
        Manifest manifest;
        QVERIFY2(!parse(root, &manifest, &lastError), qPrintable(label));
        QVERIFY2(!lastError.isEmpty(), qPrintable(label));
    };
    const QByteArray one = R"({"formatVersion":1,"components":[{"uid":"net.minecraft","version":"1.20.1"}]})";
    expectFail(QStringLiteral("prelaunch"), one, "name=X\nPreLaunchCommand=/bin/sh evil.sh\n");
    QVERIFY2(lastError.contains(QStringLiteral("脚本")), qPrintable(lastError));
    expectFail(QStringLiteral("postexit"), one, "name=X\nPostExitCommand=evil\n");
    QVERIFY2(lastError.contains(QStringLiteral("脚本")), qPrintable(lastError));
    expectFail(QStringLiteral("wrapper"), one, "name=X\nWrapperCommand=evil\n");
    QVERIFY2(lastError.contains(QStringLiteral("脚本")), qPrintable(lastError));
    expectFail(QStringLiteral("type"), one, "InstanceType=Legacy\nname=X\n");
    expectFail(QStringLiteral("multi-loader"),
               R"({"formatVersion":1,"components":[{"uid":"net.minecraft","version":"1.20.1"},{"uid":"net.minecraftforge","version":"47.2.0"},{"uid":"net.fabricmc.fabric-loader","version":"0.15.0"}]})",
               "name=X\n");
    expectFail(QStringLiteral("loader-no-version"),
               R"({"formatVersion":1,"components":[{"uid":"net.minecraft","version":"1.20.1"},{"uid":"net.fabricmc.fabric-loader"}]})",
               "name=X\n");
    expectFail(QStringLiteral("no-minecraft"),
               R"({"formatVersion":1,"components":[{"uid":"net.fabricmc.fabric-loader","version":"0.15.0"}]})",
               "name=X\n");
    expectFail(QStringLiteral("no-intended"), QByteArray(), "InstanceType=OneSix\nname=X\n");
    expectFail(QStringLiteral("bad-line"), one, "name=X\nbroken-line\n");
    // 空脚本字段允许。
    {
        const QString root = temp.filePath("empty-script");
        QVERIFY(put(root + "/mmc-pack.json", one));
        QVERIFY(put(root + "/instance.cfg", "InstanceType=OneSix\nname=Ok\nPreLaunchCommand=\nWrapperCommand=\n"));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.name, QStringLiteral("Ok"));
    }
}

void PackFormatTest::hmclFormats()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QString error;

    // 新版 HMCL：modpack.json + minecraft/pack.json + minecraft/ 覆盖文件。
    {
        const QString root = temp.filePath("hmcl-new");
        QVERIFY(put(root + "/modpack.json", R"JSON({"name":"HMCL 新包","author":"me","version":"1.0.0","gameVersion":"1.20.1","description":"描述\n第二行"})JSON"));
        QVERIFY(put(root + "/minecraft/pack.json", R"JSON({"id":"1.20.1","jar":"1.20.1","libraries":[{"name":"net.fabricmc:fabric-loader:0.15.0"},{"name":"net.fabricmc:intermediary:1.20.1"}]})JSON"));
        QVERIFY(put(root + "/minecraft/config/foo.toml", "foo"));
        QVERIFY(put(root + "/minecraft/mods/x.jar", "x"));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.format, QStringLiteral("HMCL"));
        QCOMPARE(manifest.name, QString::fromUtf8("HMCL 新包"));
        QCOMPARE(manifest.version, QStringLiteral("1.0.0"));
        QCOMPARE(manifest.description, QString::fromUtf8("描述\n第二行"));
        QCOMPARE(manifest.icon, QString());
        QCOMPARE(manifest.minecraft, QStringLiteral("1.20.1"));
        QCOMPARE(manifest.loader, QStringLiteral("fabric"));
        QCOMPARE(manifest.loaderVersion, QStringLiteral("0.15.0"));
        QCOMPARE(pathList(manifest).join(QStringLiteral("|")), QStringLiteral("config/foo.toml|mods/x.jar"));
        const File *config = entryAt(manifest, QStringLiteral("config/foo.toml"));
        QVERIFY(config);
        QCOMPARE(config->source, QStringLiteral("minecraft/config/foo.toml"));
    }
    // HMCL 2.x：modpack.json 为平表，游戏版本与 Forge 在 minecraft/pack.json 中。
    {
        const QString root = temp.filePath("hmcl-old");
        QVERIFY(put(root + "/modpack.json", R"JSON({"name":"旧包","description":"旧描述"})JSON"));
        QVERIFY(put(root + "/minecraft/pack.json", R"JSON({"id":"1.12.2-forge-14.23.5.2847","jar":"1.12.2","libraries":[{"name":"net.minecraftforge:forge:1.12.2-14.23.5.2847"}]})JSON"));
        QVERIFY(put(root + "/minecraft/mods/old.jar", "old"));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.name, QString::fromUtf8("旧包"));
        QCOMPARE(manifest.version, QString());
        QCOMPARE(manifest.description, QString::fromUtf8("旧描述"));
        QCOMPARE(manifest.minecraft, QStringLiteral("1.12.2"));
        QCOMPARE(manifest.loader, QStringLiteral("forge"));
        QCOMPARE(manifest.loaderVersion, QStringLiteral("14.23.5.2847"));
        QCOMPARE(pathList(manifest).join(QStringLiteral("|")), QStringLiteral("mods/old.jar"));
        const File *mod = entryAt(manifest, QStringLiteral("mods/old.jar"));
        QVERIFY(mod);
        QCOMPARE(mod->source, QStringLiteral("minecraft/mods/old.jar"));
    }
    // 根目录 pack.json 变体：显式加载器字段，minecraft/ 作为覆盖目录。
    {
        const QString root = temp.filePath("hmcl-rootpack");
        QVERIFY(put(root + "/pack.json", R"JSON({"name":"Root Pack","version":"2.0","gameVersion":"1.16.5","modLoader":"forge","modLoaderVersion":"36.2.34"})JSON"));
        QVERIFY(put(root + "/minecraft/mods/r.jar", "r"));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.format, QStringLiteral("HMCL"));
        QCOMPARE(manifest.name, QStringLiteral("Root Pack"));
        QCOMPARE(manifest.version, QStringLiteral("2.0"));
        QCOMPARE(manifest.minecraft, QStringLiteral("1.16.5"));
        QCOMPARE(manifest.loader, QStringLiteral("forge"));
        QCOMPARE(manifest.loaderVersion, QStringLiteral("36.2.34"));
        QCOMPARE(pathList(manifest).join(QStringLiteral("|")), QStringLiteral("mods/r.jar"));
    }
    // pack.json 的 patches 识别加载器；.minecraft 覆盖目录。
    {
        const QString root = temp.filePath("hmcl-patches");
        QVERIFY(put(root + "/modpack.json", R"JSON({"name":"Patch Pack","version":"1.0","gameVersion":"1.20.1"})JSON"));
        QVERIFY(put(root + "/minecraft/pack.json", R"JSON({"id":"1.20.1","jar":"1.20.1","patches":[{"id":"net.minecraftforge","version":"47.2.0"}]})JSON"));
        QVERIFY(put(root + "/minecraft/config/dot.toml", "dot"));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.loader, QStringLiteral("forge"));
        QCOMPARE(manifest.loaderVersion, QStringLiteral("47.2.0"));
        QCOMPARE(pathList(manifest).join(QStringLiteral("|")), QStringLiteral("config/dot.toml"));
        const File *file = entryAt(manifest, QStringLiteral("config/dot.toml"));
        QVERIFY(file);
        QCOMPARE(file->source, QStringLiteral("minecraft/config/dot.toml"));
    }
    // 没有 minecraft/ 时回退到 .minecraft/ 覆盖目录。
    {
        const QString root = temp.filePath("hmcl-dotmc");
        QVERIFY(put(root + "/pack.json", R"JSON({"name":"Dot Pack","gameVersion":"1.20.1"})JSON"));
        QVERIFY(put(root + "/.minecraft/config/dot.toml", "dot"));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.name, QStringLiteral("Dot Pack"));
        QCOMPARE(manifest.loader, QStringLiteral("none"));
        QCOMPARE(pathList(manifest).join(QStringLiteral("|")), QStringLiteral("config/dot.toml"));
        const File *file = entryAt(manifest, QStringLiteral("config/dot.toml"));
        QVERIFY(file);
        QCOMPARE(file->source, QStringLiteral(".minecraft/config/dot.toml"));
    }
    // 包装文件夹 + Quilt。
    {
        const QString root = temp.filePath("hmcl-wrapper");
        const QString inner = root + "/HMCLPack";
        QVERIFY(put(inner + "/modpack.json", R"JSON({"name":"Quilt Pack","version":"1.0","gameVersion":"1.20.1"})JSON"));
        QVERIFY(put(inner + "/minecraft/pack.json", R"JSON({"id":"1.20.1","jar":"1.20.1","libraries":[{"name":"org.quiltmc:quilt-loader:0.20.0"}]})JSON"));
        QVERIFY(put(inner + "/minecraft/mods/q.jar", "q"));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.loader, QStringLiteral("quilt"));
        QCOMPARE(manifest.loaderVersion, QStringLiteral("0.20.0"));
        const File *file = entryAt(manifest, QStringLiteral("mods/q.jar"));
        QVERIFY(file);
        QCOMPARE(file->source, QStringLiteral("HMCLPack/minecraft/mods/q.jar"));
    }
}

void PackFormatTest::hmclErrors()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QString error;
    QString lastError;
    auto expectFail = [&](const QString &label, const std::function<void(const QString &)> &setup) {
        lastError.clear();
        const QString root = temp.filePath("hmcl-bad-" + label);
        QVERIFY(QDir().mkpath(root + "/minecraft"));
        setup(root);
        Manifest manifest;
        QVERIFY2(!parse(root, &manifest, &lastError), qPrintable(label));
        QVERIFY2(!lastError.isEmpty(), qPrintable(label));
    };
    // 没有游戏版本。
    expectFail(QStringLiteral("no-game"), [](const QString &root) {
        QVERIFY(put(root + "/modpack.json", R"({"name":"x","version":"1.0"})"));
        QVERIFY(put(root + "/minecraft/config/a.toml", "a"));
    });
    QVERIFY2(lastError.contains(QStringLiteral("游戏版本")), qPrintable(lastError));
    expectFail(QStringLiteral("invalid-modpack-json"), [](const QString &root) {
        QVERIFY(put(root + "/modpack.json", "{not json"));
    });
    expectFail(QStringLiteral("multi-loader"), [](const QString &root) {
        QVERIFY(put(root + "/modpack.json", R"({"name":"x","gameVersion":"1.20.1"})"));
        QVERIFY(put(root + "/minecraft/pack.json", R"({"jar":"1.20.1","libraries":[{"name":"net.fabricmc:fabric-loader:0.15.0"},{"name":"net.minecraftforge:forge:47.2.0"}]})"));
    });
    expectFail(QStringLiteral("unknown-loader"), [](const QString &root) {
        QVERIFY(put(root + "/modpack.json", R"({"name":"x","gameVersion":"1.20.1","modLoader":"rift","modLoaderVersion":"1.0"})"));
    });
    expectFail(QStringLiteral("loader-no-version"), [](const QString &root) {
        QVERIFY(put(root + "/modpack.json", R"({"name":"x","gameVersion":"1.20.1","modLoader":"forge"})"));
    });
    expectFail(QStringLiteral("pack-json-link"), [](const QString &root) {
        QVERIFY(put(root + "/modpack.json", R"({"name":"x","gameVersion":"1.20.1"})"));
        const QString outside = QFileInfo(root).absolutePath() + "/outside-pack.json";
        QVERIFY(put(outside, R"({"jar":"1.20.1"})"));
        QVERIFY(QFile::link(outside, root + "/minecraft/pack.json"));
    });
}

void PackFormatTest::curseForge()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath("cf");
    const QByteArray optData("opt-mod-data");
    const QString manifest = QString::fromUtf8(R"JSON({
      "manifestType": "minecraftModpack",
      "manifestVersion": 1,
      "name": "CF Pack",
      "version": "1.2.3",
      "author": "me",
      "minecraft": {"version": "1.20.1", "modLoaders": [
        {"id": "forge-1.20.1-47.2.0", "primary": true},
        {"id": "fabric-0.15.0", "primary": false}
      ]},
      "overrides": "overrides",
      "files": [
        {"projectID": 111, "fileID": 222, "required": true},
        {"projectID": 333, "fileID": 444, "required": false, "fileName": "opt.jar", "url": "https://edge.forgecdn.net/files/333/444/opt.jar", "hashes": {"sha1": "%1"}, "fileSize": 12},
        {"projectID": 334, "fileID": 445, "required": false, "fileName": "opt2.jar"},
        {"projectId": 555, "fileId": 666, "required": true, "fileName": "same.jar"}
      ]
    })JSON").arg(sha1hex(optData));
    QVERIFY(put(root + "/manifest.json", manifest.toUtf8()));
    QVERIFY(put(root + "/overrides/config/a.toml", "a"));
    QVERIFY(put(root + "/overrides/mods/opt.jar", optData));
    QVERIFY(put(root + "/overrides/mods/same.jar", "same-local"));
    QVERIFY(put(root + "/overrides/mods/local-only.jar", "local"));

    QString error;
    Manifest parsed;
    QVERIFY2(parse(root, &parsed, &error), qPrintable(error));
    QCOMPARE(parsed.format, QStringLiteral("CurseForge"));
    QCOMPARE(parsed.name, QStringLiteral("CF Pack"));
    QCOMPARE(parsed.version, QStringLiteral("1.2.3"));
    QCOMPARE(parsed.minecraft, QStringLiteral("1.20.1"));
    QCOMPARE(parsed.loader, QStringLiteral("forge"));
    QCOMPARE(parsed.loaderVersion, QStringLiteral("47.2.0"));
    QCOMPARE(pathList(parsed).join(QStringLiteral("|")), QStringLiteral("config/a.toml|mods/local-only.jar|mods/opt.jar|mods/opt2.jar|mods/same.jar|<empty>"));
    const File *opt = entryAt(parsed, QStringLiteral("mods/opt.jar"));
    QVERIFY(opt);
    QCOMPARE(opt->source, QStringLiteral("overrides/mods/opt.jar"));
    QCOMPARE(opt->platform, QString());
    QCOMPARE(opt->required, true);
    QCOMPARE(opt->source, QStringLiteral("overrides/mods/opt.jar"));
    const File *opt2 = entryAt(parsed, QStringLiteral("mods/opt2.jar"));
    QVERIFY(opt2);
    QCOMPARE(opt2->required, false);
    QVERIFY(opt2->source.isEmpty());
    QVERIFY(opt2->urls.isEmpty());
    QCOMPARE(opt2->platform, QStringLiteral("curseforge"));
    const File *same = entryAt(parsed, QStringLiteral("mods/same.jar"));
    QVERIFY(same);
    QCOMPARE(same->source, QStringLiteral("overrides/mods/same.jar"));
    bool remote333 = false;
    for (const File &file : parsed.files)
        if (file.platform == QStringLiteral("curseforge") && (file.projectId == QStringLiteral("333") || file.projectId == QStringLiteral("555")))
            remote333 = true;
    QVERIFY(!remote333);
    const File *remote = nullptr;
    for (const File &file : parsed.files)
        if (file.platform == QStringLiteral("curseforge")) remote = &file;
    QVERIFY(remote);
    QCOMPARE(remote->path, QString());
    QCOMPARE(remote->projectId, QStringLiteral("111"));
    QCOMPARE(remote->versionId, QStringLiteral("222"));
    QCOMPARE(remote->required, true);
    QVERIFY(remote->source.isEmpty());
    QVERIFY(remote->urls.isEmpty());
    QVERIFY(remote->title.isEmpty());
    bool multiWarned = false;
    for (const QString &warning : parsed.warnings)
        if (warning.contains(QStringLiteral("多个模组加载器"))) multiWarned = true;
    QVERIFY(multiWarned);
}

void PackFormatTest::curseForgeVariantsAndErrors()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QString error;
    // 无 primary：取第一个可识别加载器；自定义 overrides；直链 + fileName。
    {
        const QString root = temp.filePath("cf-variant");
        {
        const QByteArray jsonData = R"JSON({
          "manifestType":"minecraftModpack","manifestVersion":1,"name":"Variant","version":"2.0",
          "minecraft":{"version":"1.20.1","modLoaders":[{"id":"neoforge-21.1.0"},{"id":"forge-47.2.0"}]},
          "overrides":"custom-overrides",
          "files":[
            {"projectID":7,"fileID":8,"required":true,"fileName":"direct.jar","url":"https://edge.forgecdn.net/files/7/8/direct.jar"},
            {"projectID":9,"fileID":10,"required":true,"fileName":"insecure.jar","url":"http://insecure.example/x.jar"}
          ]
        })JSON";
        QVERIFY(put(root + "/manifest.json", jsonData));
    }
        QVERIFY(put(root + "/custom-overrides/config/c.toml", "c"));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.loader, QStringLiteral("neoforge"));
        QCOMPARE(manifest.loaderVersion, QStringLiteral("21.1.0"));
        QCOMPARE(pathList(manifest).join(QStringLiteral("|")), QStringLiteral("config/c.toml|mods/direct.jar|mods/insecure.jar"));
        const File *direct = entryAt(manifest, QStringLiteral("mods/direct.jar"));
        QVERIFY(direct);
        QCOMPARE(direct->platform, QStringLiteral("curseforge"));
        QCOMPARE(direct->projectId, QStringLiteral("7"));
        QCOMPARE(direct->versionId, QStringLiteral("8"));
        QCOMPARE(direct->urls.join(QStringLiteral("|")), QStringLiteral("https://edge.forgecdn.net/files/7/8/direct.jar"));
        QVERIFY(direct->source.isEmpty());
        const File *insecure = entryAt(manifest, QStringLiteral("mods/insecure.jar"));
        QVERIFY(insecure);
        QVERIFY(insecure->urls.isEmpty());
        const File *local = entryAt(manifest, QStringLiteral("config/c.toml"));
        QVERIFY(local);
        QCOMPARE(local->source, QStringLiteral("custom-overrides/config/c.toml"));
    }
    // 无 modLoaders → 原版；overrides 缺省为 overrides。
    {
        const QString root = temp.filePath("cf-vanilla");
        QVERIFY(put(root + "/manifest.json", R"JSON({"manifestType":"minecraftModpack","manifestVersion":1,"name":"Vanilla","version":"1","minecraft":{"version":"1.20.1"},"files":[]})JSON"));
        QVERIFY(put(root + "/overrides/options.txt", "opt"));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.loader, QStringLiteral("none"));
        QCOMPARE(manifest.loaderVersion, QString());
        QCOMPARE(pathList(manifest).join(QStringLiteral("|")), QStringLiteral("options.txt"));
    }

    auto expectFail = [&](const QString &label, const QByteArray &json) {
        const QString root = temp.filePath("cf-bad-" + label);
        QVERIFY(put(root + "/manifest.json", json));
        Manifest manifest;
        QString failure;
        QVERIFY2(!parse(root, &manifest, &failure), qPrintable(label));
        QVERIFY2(!failure.isEmpty(), qPrintable(label));
    };
    expectFail(QStringLiteral("traversal-file"), R"({"manifestType":"minecraftModpack","name":"x","version":"1","minecraft":{"version":"1.20.1"},"files":[{"projectID":1,"fileID":2,"fileName":"../../evil.jar"}]})");
    expectFail(QStringLiteral("traversal-overrides"), R"({"manifestType":"minecraftModpack","name":"x","version":"1","minecraft":{"version":"1.20.1"},"overrides":"../evil","files":[]})");
    expectFail(QStringLiteral("unsupported-loader"), R"({"manifestType":"minecraftModpack","name":"x","version":"1","minecraft":{"version":"1.20.1","modLoaders":[{"id":"optifine-1.0","primary":true}]},"files":[]})");
    expectFail(QStringLiteral("loader-no-version"), R"({"manifestType":"minecraftModpack","name":"x","version":"1","minecraft":{"version":"1.20.1","modLoaders":[{"id":"forge-","primary":true}]},"files":[]})");
    expectFail(QStringLiteral("zero-project"), R"({"manifestType":"minecraftModpack","name":"x","version":"1","minecraft":{"version":"1.20.1"},"files":[{"projectID":0,"fileID":2}]})");
    expectFail(QStringLiteral("missing-fileid"), R"({"manifestType":"minecraftModpack","name":"x","version":"1","minecraft":{"version":"1.20.1"},"files":[{"projectID":123}]})");
    expectFail(QStringLiteral("files-not-array"), R"({"manifestType":"minecraftModpack","name":"x","version":"1","minecraft":{"version":"1.20.1"},"files":{}})");
    expectFail(QStringLiteral("bad-type"), R"({"manifestType":"somethingElse","name":"x","version":"1","minecraft":{"version":"1.20.1"},"files":[]})");
    expectFail(QStringLiteral("bad-version"), R"({"manifestType":"minecraftModpack","manifestVersion":2,"name":"x","version":"1","minecraft":{"version":"1.20.1"},"files":[]})");
    expectFail(QStringLiteral("bad-game"), R"({"manifestType":"minecraftModpack","name":"x","version":"1","minecraft":{"version":"../1.20.1"},"files":[]})");
    expectFail(QStringLiteral("bad-hash"), R"({"manifestType":"minecraftModpack","name":"x","version":"1","minecraft":{"version":"1.20.1"},"files":[{"projectID":1,"fileID":2,"hashes":{"sha1":"xyz"}}]})");
    expectFail(QStringLiteral("duplicate-remote"), R"({"manifestType":"minecraftModpack","name":"x","version":"1","minecraft":{"version":"1.20.1"},"files":[{"projectID":1,"fileID":2,"fileName":"a.jar"},{"projectID":3,"fileID":4,"fileName":"A.jar"}]})");
}

void PackFormatTest::modrinth()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath("mr");
    const QByteArray aData("mod-a-data"), optData("mod-opt-data"), serverData("mod-server-data"), overrideData("mod-override-data");
    const QString index = QString::fromUtf8(R"JSON({
      "formatVersion": 1,
      "game": "minecraft",
      "versionId": "v1.0",
      "name": "MR Pack",
      "summary": "mr desc",
      "files": [
        {"path": "mods/a.jar", "hashes": {"sha1": "%1", "sha512": "%2"}, "env": {"client": "required", "server": "required"}, "downloads": ["https://cdn.modrinth.com/data/A/versions/B/a.jar"], "fileSize": 10},
        {"path": "mods/opt.jar", "hashes": {"sha1": "%3", "sha512": "%4"}, "env": {"client": "%5", "server": "required"}, "downloads": ["https://cdn.modrinth.com/opt.jar"], "fileSize": 12},
        {"path": "mods/server.jar", "hashes": {"sha1": "%6", "sha512": "%7"}, "env": {"client": "unsupported", "server": "required"}, "downloads": ["https://cdn.modrinth.com/server.jar"], "fileSize": 16},
        {"path": "mods/override.jar", "hashes": {"sha1": "%8", "sha512": "%9"}, "downloads": ["https://cdn.modrinth.com/override.jar"], "fileSize": 20},
        {"path": "config/c.toml", "hashes": {"sha1": "%10", "sha512": "%11"}, "env": {"client": "required"}, "downloads": ["https://cdn.modrinth.com/c.toml"], "fileSize": 15}
      ],
      "dependencies": {"minecraft": "1.20.1", "fabric-loader": "0.15.0"}
    })JSON")
        .arg(sha1hex(aData), sha512hex(aData), sha1hex(optData), sha512hex(optData), QStringLiteral("optional"),
             sha1hex(serverData), sha512hex(serverData), sha1hex(overrideData), sha512hex(overrideData), sha1hex("c"), sha512hex("c"));
    QVERIFY(put(root + "/modrinth.index.json", index.toUtf8()));
    QVERIFY(put(root + "/overrides/config/both.toml", "low"));
    QVERIFY(put(root + "/client-overrides/config/both.toml", "high"));
    QVERIFY(put(root + "/overrides/config/local.toml", "local"));
    QVERIFY(put(root + "/overrides/mods/override.jar", "local-jar"));
    QVERIFY(put(root + "/client-overrides/config/c.toml", "client-c"));
    QVERIFY(put(root + "/client-overrides/config/client.toml", "client"));
    QVERIFY(put(root + "/server-overrides/config/server-only.toml", "server"));

    QString error;
    Manifest parsed;
    QVERIFY2(parse(root, &parsed, &error), qPrintable(error));
    QCOMPARE(parsed.format, QStringLiteral("Modrinth"));
    QCOMPARE(parsed.name, QStringLiteral("MR Pack"));
    QCOMPARE(parsed.version, QStringLiteral("v1.0"));
    QCOMPARE(parsed.description, QStringLiteral("mr desc"));
    QCOMPARE(parsed.minecraft, QStringLiteral("1.20.1"));
    QCOMPARE(parsed.loader, QStringLiteral("fabric"));
    QCOMPARE(parsed.loaderVersion, QStringLiteral("0.15.0"));
    QCOMPARE(pathList(parsed).join(QStringLiteral("|")), QStringLiteral("config/both.toml|config/c.toml|config/client.toml|config/local.toml|mods/a.jar|mods/opt.jar|mods/override.jar"));
    const File *both = entryAt(parsed, QStringLiteral("config/both.toml"));
    QVERIFY(both);
    QCOMPARE(both->source, QStringLiteral("client-overrides/config/both.toml"));
    const File *c = entryAt(parsed, QStringLiteral("config/c.toml"));
    QVERIFY(c);
    QCOMPARE(c->source, QStringLiteral("client-overrides/config/c.toml"));
    const File *client = entryAt(parsed, QStringLiteral("config/client.toml"));
    QVERIFY(client);
    QCOMPARE(client->source, QStringLiteral("client-overrides/config/client.toml"));
    const File *local = entryAt(parsed, QStringLiteral("config/local.toml"));
    QVERIFY(local);
    QCOMPARE(local->source, QStringLiteral("overrides/config/local.toml"));
    const File *overrideJar = entryAt(parsed, QStringLiteral("mods/override.jar"));
    QVERIFY(overrideJar);
    QCOMPARE(overrideJar->source, QStringLiteral("overrides/mods/override.jar"));
    QVERIFY(overrideJar->urls.isEmpty());
    QVERIFY(!entryAt(parsed, QStringLiteral("config/server-only.toml")));

    const File *a = entryAt(parsed, QStringLiteral("mods/a.jar"));
    QVERIFY(a);
    QVERIFY(a->source.isEmpty());
    QCOMPARE(a->platform, QStringLiteral("modrinth"));
    QVERIFY(a->projectId.isEmpty());
    QVERIFY(a->versionId.isEmpty());
    QCOMPARE(a->title, QStringLiteral("a.jar"));
    QCOMPARE(a->sha1, sha1hex(aData));
    QCOMPARE(a->sha512, sha512hex(aData));
    QCOMPARE(a->size, qint64(10));
    QCOMPARE(a->urls.join(QStringLiteral("|")), QStringLiteral("https://cdn.modrinth.com/data/A/versions/B/a.jar"));
    QCOMPARE(a->required, true);
    const File *opt = entryAt(parsed, QStringLiteral("mods/opt.jar"));
    QVERIFY(opt);
    QCOMPARE(opt->required, false);
    QVERIFY(!entryAt(parsed, QStringLiteral("mods/server.jar")));
}

void PackFormatTest::modrinthErrors()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QString error;
    auto expectFail = [&](const QString &label, const QByteArray &index) {
        const QString root = temp.filePath("mr-bad-" + label);
        QVERIFY(put(root + "/modrinth.index.json", index));
        Manifest manifest;
        QString failure;
        QVERIFY2(!parse(root, &manifest, &failure), qPrintable(label));
        QVERIFY2(!failure.isEmpty(), qPrintable(label));
    };
    const QByteArray sha1 = sha1hex("x").toUtf8();
    const QByteArray sha512 = sha512hex("x").toUtf8();
    auto file = [&](const char *path, const char *extra = "", const char *downloads = R"(["https://cdn.modrinth.com/x.jar"])") {
        QByteArray out = QByteArray(R"({"path":")") + path + R"(","hashes":{"sha1":")" + sha1 + R"(","sha512":")" + sha512 + R"("},"downloads":)" + downloads;
        out += extra;
        out += "}";
        return out;
    };
    auto manifest = [](const QByteArray &files, const char *deps = R"({"minecraft":"1.20.1","fabric-loader":"0.15.0"})") {
        return QByteArray(R"({"formatVersion":1,"game":"minecraft","versionId":"v","name":"n","files":[)") + files
            + R"(],"dependencies":)" + deps + "}";
    };
    expectFail(QStringLiteral("traversal"), manifest(file("../x.jar")));
    expectFail(QStringLiteral("absolute"), manifest(file("/mods/x.jar")));
    expectFail(QStringLiteral("reserved"), manifest(file("libraries/x.jar")));
    expectFail(QStringLiteral("bad-hash"), manifest(R"({"path":"mods/x.jar","hashes":{"sha1":"abc","sha512":"abc"},"downloads":["https://cdn.modrinth.com/x.jar"]})"));
    expectFail(QStringLiteral("missing-sha512"), manifest(R"({"path":"mods/x.jar","hashes":{"sha1":")" + sha1 + R"("},"downloads":["https://cdn.modrinth.com/x.jar"]})"));
    expectFail(QStringLiteral("missing-downloads"), manifest(R"({"path":"mods/x.jar","hashes":{"sha1":")" + sha1 + R"(","sha512":")" + sha512 + R"("}})"));
    expectFail(QStringLiteral("http-only"), manifest(R"({"path":"mods/x.jar","hashes":{"sha1":")" + sha1 + R"(","sha512":")" + sha512 + R"("},"downloads":["http://insecure.example/x.jar"]})"));
    expectFail(QStringLiteral("duplicate"), manifest(file("mods/x.jar") + "," + file("mods/X.jar")));
    expectFail(QStringLiteral("multi-loader"), manifest(file("mods/x.jar"), R"({"minecraft":"1.20.1","forge":"47.2.0","fabric-loader":"0.15.0"})"));
    expectFail(QStringLiteral("bad-env"), manifest(file("mods/x.jar", R"(,"env":{"client":"sometimes"})")));
    expectFail(QStringLiteral("format-version"), R"({"formatVersion":2,"game":"minecraft","versionId":"v","name":"n","files":[],"dependencies":{"minecraft":"1.20.1"}})");
    expectFail(QStringLiteral("bad-game"), R"({"formatVersion":1,"game":"terraria","versionId":"v","name":"n","files":[],"dependencies":{"minecraft":"1.20.1"}})");
    expectFail(QStringLiteral("no-minecraft"), R"({"formatVersion":1,"game":"minecraft","versionId":"v","name":"n","files":[],"dependencies":{"fabric-loader":"0.15.0"}})");
    expectFail(QStringLiteral("no-deps"), R"({"formatVersion":1,"game":"minecraft","versionId":"v","name":"n","files":[]})");
    expectFail(QStringLiteral("negative-size"), manifest(file("mods/x.jar", R"(,"fileSize":-5)")));
    expectFail(QStringLiteral("fraction-size"), manifest(file("mods/x.jar", R"(,"fileSize":1.5)")));
    expectFail(QStringLiteral("unsafe-mixed-but-valid"), manifest(file("mods/x.jar", "", R"(["http://insecure.example/x.jar"])")));
    // 混合地址时保留 HTTPS 地址；无加载器依赖时原版。
    {
        const QString root = temp.filePath("mr-mixed");
        const QByteArray mixed = QByteArray(R"({"formatVersion":1,"game":"minecraft","versionId":"v","name":"Mixed","files":[{"path":"mods/x.jar","hashes":{"sha1":")")
            + sha1 + R"(","sha512":")" + sha512 + R"("},"downloads":["http://insecure.example/x.jar","https://cdn.modrinth.com/ok.jar"]}],"dependencies":{"minecraft":"1.20.1"}})";
        QVERIFY(put(root + "/modrinth.index.json", mixed));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.loader, QStringLiteral("none"));
        const File *entry = entryAt(manifest, QStringLiteral("mods/x.jar"));
        QVERIFY(entry);
        QCOMPARE(entry->urls.join(QStringLiteral("|")), QStringLiteral("https://cdn.modrinth.com/ok.jar"));
        QCOMPARE(entry->required, true);
    }
    // Forge 依赖去掉游戏版本前缀。
    {
        const QString root = temp.filePath("mr-forge");
        const QByteArray index = QByteArray(R"({"formatVersion":1,"game":"minecraft","versionId":"v","name":"Forge","files":[],"dependencies":{"minecraft":"1.20.1","forge":"1.20.1-47.2.0"}})");
        QVERIFY(put(root + "/modrinth.index.json", index));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.loader, QStringLiteral("forge"));
        QCOMPARE(manifest.loaderVersion, QStringLiteral("47.2.0"));
    }
}

void PackFormatTest::ftbApp()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath("ftb-dir");
    const QByteArray aData("mod-a"), optData("mod-opt"), cfData("mod-cf"), xData("cfg-x"), localData("cfg-local");
    const QString manifest = QString::fromUtf8(R"JSON({
      "name": "1.2.0",
      "type": "release",
      "targets": [
        {"id": 1, "name": "1.20.1", "version": "1.20.1", "type": "game"},
        {"id": 2, "name": "NeoForge", "version": "20.4.237", "type": "modloader"},
        {"id": 3, "name": "Optifine", "version": "1.0", "type": "modloader"}
      ],
      "files": [
        {"id": 10, "path": "mods/a.jar", "name": "a.jar", "url": "https://api.modpacks.ch/a.jar", "mirror": ["https://mirror.example/a.jar"], "sha1": "%1", "size": 5, "clientonly": false, "serveronly": false, "optional": false, "type": "mod"},
        {"id": 11, "path": "mods/server.jar", "name": "server.jar", "url": "https://api.modpacks.ch/s.jar", "sha1": "%2", "size": 7, "serveronly": true, "type": "mod"},
        {"id": 12, "path": "mods/opt.jar", "name": "opt.jar", "url": "https://api.modpacks.ch/o.jar", "sha1": "%3", "size": 7, "optional": true, "type": "mod"},
        {"id": 13, "path": "config/x.cfg", "name": "x.cfg", "url": "https://api.modpacks.ch/x.cfg", "sha1": "%4", "size": 5, "type": "config"},
        {"id": 14, "path": "config/local.cfg", "name": "local.cfg", "url": "https://api.modpacks.ch/l.cfg", "sha1": "%5", "size": 9, "type": "config"},
        {"id": 15, "path": "mods/cf.jar", "name": "cf.jar", "url": "", "sha1": "%6", "size": 6, "curseforge": {"project": 123, "file": 456}, "type": "mod"}
      ]
    })JSON").arg(sha1hex(aData), sha1hex("s"), sha1hex(optData), sha1hex(xData), sha1hex(localData), sha1hex(cfData));
    QVERIFY(put(root + "/manifest.json", manifest.toUtf8()));
    QVERIFY(put(root + "/overrides/config/local.cfg", "local-override"));
    QVERIFY(put(root + "/overrides/config/fromlocal.cfg", "from-local"));

    QString error;
    Manifest parsed;
    QVERIFY2(parse(root, &parsed, &error), qPrintable(error));
    QCOMPARE(parsed.format, QStringLiteral("FTB App"));
    QCOMPARE(parsed.name, QStringLiteral("ftb-dir"));
    QCOMPARE(parsed.version, QStringLiteral("1.2.0"));
    QCOMPARE(parsed.minecraft, QStringLiteral("1.20.1"));
    QCOMPARE(parsed.loader, QStringLiteral("neoforge"));
    QCOMPARE(parsed.loaderVersion, QStringLiteral("20.4.237"));
    QCOMPARE(pathList(parsed).join(QStringLiteral("|")), QStringLiteral("config/fromlocal.cfg|config/local.cfg|config/x.cfg|mods/a.jar|mods/cf.jar|mods/opt.jar"));
    QVERIFY(!entryAt(parsed, QStringLiteral("mods/server.jar")));
    const File *local = entryAt(parsed, QStringLiteral("config/local.cfg"));
    QVERIFY(local);
    QCOMPARE(local->source, QStringLiteral("overrides/config/local.cfg"));
    QVERIFY(local->urls.isEmpty());
    const File *fromlocal = entryAt(parsed, QStringLiteral("config/fromlocal.cfg"));
    QVERIFY(fromlocal);
    QCOMPARE(fromlocal->source, QStringLiteral("overrides/config/fromlocal.cfg"));
    const File *a = entryAt(parsed, QStringLiteral("mods/a.jar"));
    QVERIFY(a);
    QCOMPARE(a->platform, QStringLiteral("ftb"));
    QCOMPARE(a->urls.join(QStringLiteral("|")), QStringLiteral("https://api.modpacks.ch/a.jar|https://mirror.example/a.jar"));
    QCOMPARE(a->sha1, sha1hex(aData));
    QCOMPARE(a->size, qint64(5));
    QCOMPARE(a->required, true);
    QCOMPARE(a->title, QStringLiteral("a.jar"));
    QVERIFY(a->source.isEmpty());
    const File *opt = entryAt(parsed, QStringLiteral("mods/opt.jar"));
    QVERIFY(opt);
    QCOMPARE(opt->required, false);
    const File *cf = entryAt(parsed, QStringLiteral("mods/cf.jar"));
    QVERIFY(cf);
    QCOMPARE(cf->projectId, QStringLiteral("123"));
    QCOMPARE(cf->versionId, QStringLiteral("456"));
    QVERIFY(cf->urls.isEmpty());
    const File *x = entryAt(parsed, QStringLiteral("config/x.cfg"));
    QVERIFY(x);
    QCOMPARE(x->platform, QStringLiteral("ftb"));
    QCOMPARE(x->title, QStringLiteral("x.cfg"));
    bool optifineWarned = false;
    for (const QString &warning : parsed.warnings)
        if (warning.contains(QStringLiteral("OptiFine"))) optifineWarned = true;
    QVERIFY(optifineWarned);
}

void PackFormatTest::ftbVariantsAndErrors()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QString error;
    // 普通名称 + version 字段；Fabric；文件名为路径回退。
    {
        const QString root = temp.filePath("ftb-named");
        {
        const QByteArray jsonData = R"JSON({
          "name": "My FTB Pack", "version": "1.0",
          "targets": [{"type": "game", "name": "1.20.1", "version": "1.20.1"}, {"type": "modloader", "name": "Fabric", "version": "fabric-0.15.0"}],
          "files": [{"path": "config/f.cfg", "url": "https://api.modpacks.ch/f.cfg", "sha1": "0123456789abcdef0123456789abcdef01234567", "size": 3}]
        })JSON";
        QVERIFY(put(root + "/manifest.json", jsonData));
    }
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.name, QStringLiteral("My FTB Pack"));
        QCOMPARE(manifest.version, QStringLiteral("1.0"));
        QCOMPARE(manifest.loader, QStringLiteral("fabric"));
        QCOMPARE(manifest.loaderVersion, QStringLiteral("0.15.0"));
        QCOMPARE(pathList(manifest).join(QStringLiteral("|")), QStringLiteral("config/f.cfg"));
    }
    // ftb-manifest.json 优先；serveronly 跳过；按名称带路径的文件。
    {
        const QString root = temp.filePath("ftb-file");
        {
        const QByteArray jsonData = R"JSON({
          "name": "1.0", "version": "1.0",
          "targets": [{"type": "game", "name": "1.20.1", "version": "1.20.1"}],
          "files": [{"name": "mods/named.jar", "url": "https://api.modpacks.ch/n.jar", "sha1": "0123456789abcdef0123456789abcdef01234567", "size": 3}]
        })JSON";
        QVERIFY(put(root + "/ftb-manifest.json", jsonData));
    }
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.format, QStringLiteral("FTB App"));
        QCOMPARE(manifest.name, QStringLiteral("ftb-file"));
        QCOMPARE(manifest.version, QStringLiteral("1.0"));
        QCOMPARE(manifest.loader, QStringLiteral("none"));
        QCOMPARE(pathList(manifest).join(QStringLiteral("|")), QStringLiteral("mods/named.jar"));
    }
    auto expectFail = [&](const QString &label, const QByteArray &json) {
        const QString root = temp.filePath("ftb-bad-" + label);
        QVERIFY(put(root + "/manifest.json", json));
        Manifest manifest;
        QString failure;
        QVERIFY2(!parse(root, &manifest, &failure), qPrintable(label));
        QVERIFY2(!failure.isEmpty(), qPrintable(label));
    };
    const QByteArray base = R"("name":"x","targets":[{"type":"game","name":"1.20.1","version":"1.20.1"}])";
    expectFail(QStringLiteral("no-game"), R"({"name":"x","targets":[{"type":"modloader","name":"Forge","version":"47.2.0"}],"files":[]})");
    expectFail(QStringLiteral("unknown-loader"), R"({"name":"x","targets":[{"type":"game","name":"1.20.1","version":"1.20.1"},{"type":"modloader","name":"Rift","version":"1.0"}],"files":[]})");
    expectFail(QStringLiteral("multi-loader"), R"({"name":"x","targets":[{"type":"game","name":"1.20.1","version":"1.20.1"},{"type":"modloader","name":"Forge","version":"47.2.0"},{"type":"modloader","name":"Fabric","version":"0.15.0"}],"files":[]})");
    expectFail(QStringLiteral("loader-no-version"), R"({"name":"x","targets":[{"type":"game","name":"1.20.1","version":"1.20.1"},{"type":"modloader","name":"Forge","version":""}],"files":[]})");
    expectFail(QStringLiteral("traversal"), QByteArray(R"({)") + base + R"(,"files":[{"path":"../mods/x.jar","url":"https://api.modpacks.ch/x.jar"}]})");
    expectFail(QStringLiteral("no-path"), QByteArray(R"({)") + base + R"(,"files":[{"name":"x.jar","url":"https://api.modpacks.ch/x.jar"}]})");
    expectFail(QStringLiteral("bad-sha1"), QByteArray(R"({)") + base + R"(,"files":[{"path":"mods/x.jar","url":"https://api.modpacks.ch/x.jar","sha1":"abc"}]})");
    expectFail(QStringLiteral("bad-size"), QByteArray(R"({)") + base + R"(,"files":[{"path":"mods/x.jar","url":"https://api.modpacks.ch/x.jar","size":-1}]})");
    expectFail(QStringLiteral("files-missing"), QByteArray(R"({)") + base + "}");
}

void PackFormatTest::ftbModernManifestPaths()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QString error;
    // 现代 FTB App 写法：path 是目录、name 是文件名；同时覆盖 ./、结尾 /、mirrors 复数、旧 full path。
    {
        const QString root = temp.filePath("modern");
        const QString json = QString::fromUtf8(R"JSON({
          "name": "1.4.0",
          "targets": [
            {"id": 24, "name": "forge", "version": "14.23.5.2847", "type": "modloader"},
            {"id": 2, "name": "minecraft", "version": "1.12.2", "type": "game"},
            {"id": -1, "name": "java", "version": "8.0.312+7", "type": "runtime"}
          ],
          "files": [
            {"path": "./mods", "name": "Bookshelf-1.12.2-2.3.590.jar", "url": "https://dist.example/a.jar", "mirrors": ["https://mirror.example/a.jar", {"url": "https://mirror2.example/a.jar"}], "sha1": "%1", "size": 9, "clientonly": false, "serveronly": false, "optional": false, "type": "mod"},
            {"path": "./config/CoroUtil", "name": "General.toml", "url": "https://dist.example/g.toml", "sha1": "%2", "size": 7, "mirrors": [], "type": "config"},
            {"path": "./", "name": "options.txt", "url": "https://dist.example/o.txt", "sha1": "%3", "size": 8, "type": "config"},
            {"path": "mods/", "name": "slash.jar", "url": "https://dist.example/s.jar", "sha1": "%4", "size": 5, "type": "mod"},
            {"path": "mods", "name": "plain.jar", "url": "https://dist.example/p.jar", "sha1": "%5", "size": 4, "type": "mod"},
            {"path": "./config/almostunified", "name": ".gitignore", "url": "https://dist.example/i.txt", "sha1": "%6", "size": 3, "type": "config"},
            {"path": "./mods/client.jar", "name": "client.jar", "url": "https://dist.example/c.jar", "sha1": "%7", "size": 6, "clientonly": true, "type": "mod"},
            {"path": "./mods/server.jar", "name": "server.jar", "url": "https://dist.example/srv.jar", "sha1": "%8", "size": 6, "serveronly": true, "type": "mod"},
            {"path": "./config/old.toml", "url": "https://dist.example/FTB Academy/old.toml", "sha1": "%9", "size": 3, "type": "config"},
            {"path": "./config/old2.toml", "name": "Old Display", "url": "https://dist.example/old2.toml", "sha1": "%10", "size": 4, "type": "config"},
            {"name": "mods/named.jar", "url": "https://dist.example/named.jar", "sha1": "%11", "size": 3, "type": "mod"},
            {"path": "./mods", "name": "opt.jar", "url": "https://dist.example/opt.jar", "sha1": "%12", "size": 4, "optional": true, "type": "mod"},
            {"path": "./mods/dotfull.jar", "name": "dotfull.jar", "url": "https://dist.example/dotfull.jar", "sha1": "%13", "size": 5, "type": "mod"}
          ]
        })JSON")
            .arg(sha1hex("bookshelf"))
            .arg(sha1hex("general"))
            .arg(sha1hex("rootfile"))
            .arg(sha1hex("slash"))
            .arg(sha1hex("plain"))
            .arg(sha1hex("git"))
            .arg(sha1hex("client"))
            .arg(sha1hex("server"))
            .arg(sha1hex("old"))
            .arg(sha1hex("old2"))
            .arg(sha1hex("named"))
            .arg(sha1hex("opt"))
            .arg(sha1hex("dotfull"));
        QVERIFY(put(root + "/manifest.json", json.toUtf8()));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.format, QStringLiteral("FTB App"));
        QCOMPARE(manifest.name, QStringLiteral("modern")); // 版本号样式的 name 回退到目录名
        QCOMPARE(manifest.version, QStringLiteral("1.4.0"));
        QCOMPARE(manifest.minecraft, QStringLiteral("1.12.2"));
        QCOMPARE(manifest.loader, QStringLiteral("forge"));
        QCOMPARE(manifest.loaderVersion, QStringLiteral("14.23.5.2847"));
        QStringList paths = pathList(manifest);
        paths.sort();
        QCOMPARE(paths.join(QStringLiteral("|")),
                 QStringLiteral("config/CoroUtil/General.toml|config/almostunified/.gitignore|config/old.toml|config/old2.toml|"
                                "mods/Bookshelf-1.12.2-2.3.590.jar|mods/client.jar|mods/dotfull.jar|mods/named.jar|mods/opt.jar|"
                                "mods/plain.jar|mods/slash.jar|options.txt"));
        QVERIFY(!entryAt(manifest, QStringLiteral("mods/server.jar")));
        const File *bookshelf = entryAt(manifest, QStringLiteral("mods/Bookshelf-1.12.2-2.3.590.jar"));
        QVERIFY(bookshelf);
        QCOMPARE(bookshelf->platform, QStringLiteral("ftb"));
        QCOMPARE(bookshelf->required, true);
        QVERIFY(bookshelf->source.isEmpty());
        QCOMPARE(bookshelf->title, QStringLiteral("Bookshelf-1.12.2-2.3.590.jar"));
        QCOMPARE(bookshelf->urls.join(QStringLiteral("|")),
                 QStringLiteral("https://dist.example/a.jar|https://mirror.example/a.jar|https://mirror2.example/a.jar"));
        const File *general = entryAt(manifest, QStringLiteral("config/CoroUtil/General.toml"));
        QVERIFY(general);
        QCOMPARE(general->platform, QStringLiteral("ftb"));
        QVERIFY(general->urls.join(QStringLiteral("|")).startsWith(QStringLiteral("https://dist.example/g.toml")));
        const File *rootFile = entryAt(manifest, QStringLiteral("options.txt"));
        QVERIFY(rootFile);
        QCOMPARE(rootFile->platform, QStringLiteral("ftb"));
        const File *gitignore = entryAt(manifest, QStringLiteral("config/almostunified/.gitignore"));
        QVERIFY(gitignore); // 真实样本里有 .gitignore，不能把点号文件名一律拒绝
        const File *client = entryAt(manifest, QStringLiteral("mods/client.jar"));
        QVERIFY(client);
        QCOMPARE(client->required, true);
        const File *old = entryAt(manifest, QStringLiteral("config/old.toml"));
        QVERIFY(old);
        QCOMPARE(old->urls.join(QStringLiteral("|")), QStringLiteral("https://dist.example/FTB Academy/old.toml")); // 含空格 URL 原样保留
        const File *dotfull = entryAt(manifest, QStringLiteral("mods/dotfull.jar"));
        QVERIFY(dotfull); // "./mods/dotfull.jar" + name "dotfull.jar" 是旧 full path
        const File *old2 = entryAt(manifest, QStringLiteral("config/old2.toml"));
        QVERIFY(old2);
        QCOMPARE(old2->title, QStringLiteral("Old Display"));
        const File *named = entryAt(manifest, QStringLiteral("mods/named.jar"));
        QVERIFY(named);
        const File *opt = entryAt(manifest, QStringLiteral("mods/opt.jar"));
        QVERIFY(opt);
        QCOMPARE(opt->required, false);
    }

    // 只拒绝越界、点号段、反斜杠、绝对路径、恶意 name 和 .ftbapp 内部路径。
    auto badEntry = [&](const QString &label, const QString &path, const QString &name, bool withPath, bool serveronly) {
        QJsonObject entry;
        if (withPath) entry.insert(QStringLiteral("path"), path);
        if (!name.isNull()) entry.insert(QStringLiteral("name"), name);
        entry.insert(QStringLiteral("url"), QStringLiteral("https://dist.example/x.jar"));
        entry.insert(QStringLiteral("sha1"), QStringLiteral("0123456789abcdef0123456789abcdef01234567"));
        entry.insert(QStringLiteral("size"), 3);
        if (serveronly) entry.insert(QStringLiteral("serveronly"), true);
        QJsonArray files;
        files.append(entry);
        QJsonObject target;
        target.insert(QStringLiteral("type"), QStringLiteral("game"));
        target.insert(QStringLiteral("name"), QStringLiteral("1.20.1"));
        target.insert(QStringLiteral("version"), QStringLiteral("1.20.1"));
        QJsonArray targets;
        targets.append(target);
        QJsonObject payload;
        payload.insert(QStringLiteral("name"), QStringLiteral("x"));
        payload.insert(QStringLiteral("targets"), targets);
        payload.insert(QStringLiteral("files"), files);
        const QString root = temp.filePath(QStringLiteral("ftb-modern-bad-") + label);
        QVERIFY2(put(root + QStringLiteral("/manifest.json"), QJsonDocument(payload).toJson(QJsonDocument::Compact)), qPrintable(label));
        Manifest parsed;
        QString failure;
        const bool ok = parse(root, &parsed, &failure);
        QVERIFY2(!ok, qPrintable(label));
        QVERIFY2(!failure.isEmpty(), qPrintable(label));
    };
    auto badPath = [&](const QString &label, const QString &path, const QString &name) {
        badEntry(label, path, name, true, false);
    };
    auto badName = [&](const QString &label, const QString &path, const QString &name) {
        badEntry(label, path, name, true, false);
    };
    badPath(QStringLiteral("dotdot-relative"), QStringLiteral("../mods"), QStringLiteral("x.jar"));
    badPath(QStringLiteral("dotdot-leading"), QStringLiteral("./../mods"), QStringLiteral("x.jar"));
    badPath(QStringLiteral("dotdot-inner"), QStringLiteral("./mods/../x"), QStringLiteral("y.jar"));
    badPath(QStringLiteral("dot-segment"), QStringLiteral("./mods/./x"), QStringLiteral("y.jar"));
    badPath(QStringLiteral("double-slash"), QStringLiteral("mods//x"), QStringLiteral("y.jar"));
    badPath(QStringLiteral("double-leading-dot"), QStringLiteral("././mods"), QStringLiteral("y.jar"));
    badPath(QStringLiteral("double-trailing-slash"), QStringLiteral("mods//"), QStringLiteral("y.jar"));
    badPath(QStringLiteral("dot-only"), QStringLiteral("."), QStringLiteral("x.jar"));
    badPath(QStringLiteral("abs-path"), QStringLiteral("/mods"), QStringLiteral("x.jar"));
    badPath(QStringLiteral("backslash-path"), QStringLiteral("mods\\x"), QStringLiteral("y.jar"));
    badPath(QStringLiteral("drive-path"), QStringLiteral("C:/mods"), QStringLiteral("x.jar"));
    badPath(QStringLiteral("dotdot-prefix-segment"), QStringLiteral("mods/..evil"), QStringLiteral("x.jar"));
    badPath(QStringLiteral("ftbapp-dir"), QStringLiteral("./.ftbapp"), QStringLiteral("version.json"));
    badPath(QStringLiteral("ftbapp-root"), QStringLiteral(".ftbapp"), QStringLiteral("version.json"));
    badName(QStringLiteral("name-dotdot"), QStringLiteral("./mods"), QStringLiteral("../x.jar"));
    badName(QStringLiteral("name-dotdot-inner"), QStringLiteral("./mods"), QStringLiteral("a/../x.jar"));
    badName(QStringLiteral("name-slash"), QStringLiteral("./mods"), QStringLiteral("a/b.jar"));
    badName(QStringLiteral("name-abs"), QStringLiteral("./mods"), QStringLiteral("/x.jar"));
    badName(QStringLiteral("name-backslash"), QStringLiteral("./mods"), QStringLiteral("a\\b.jar"));
    badName(QStringLiteral("name-drive"), QStringLiteral("./mods"), QStringLiteral("C:x.jar"));
    badName(QStringLiteral("name-dotdot-prefix"), QStringLiteral("./mods"), QStringLiteral("..evil.jar"));
    badName(QStringLiteral("name-dot"), QStringLiteral("./mods"), QStringLiteral("."));
    badName(QStringLiteral("name-dotdot"), QStringLiteral("./mods"), QStringLiteral(".."));
    badName(QStringLiteral("name-trailing-dot"), QStringLiteral("./mods"), QStringLiteral("x."));
    badName(QStringLiteral("name-con"), QStringLiteral("./mods"), QStringLiteral("CON"));
    badName(QStringLiteral("name-empty-dir"), QStringLiteral("./mods/"), QStringLiteral(""));
    badName(QStringLiteral("name-old-bad"), QStringLiteral("mods/a.jar"), QStringLiteral("..\\evil.jar"));
    badName(QStringLiteral("name-ftbapp"), QStringLiteral("./"), QStringLiteral(".ftbapp"));
    badEntry(QStringLiteral("path-no-name-trailing"), QStringLiteral("./mods/"), QString(), true, false);
    badEntry(QStringLiteral("no-path-simple"), QString(), QStringLiteral("x.jar"), false, false);
    badEntry(QStringLiteral("no-path-traversal-name"), QString(), QStringLiteral("../mods/x.jar"), false, false);
    badEntry(QStringLiteral("no-path-inner-dotdot"), QString(), QStringLiteral("mods/../x.jar"), false, false);
    badEntry(QStringLiteral("serveronly-dotdot"), QStringLiteral("../mods"), QStringLiteral("x.jar"), true, true);
    badEntry(QStringLiteral("serveronly-bad-name"), QStringLiteral("./mods"), QStringLiteral("../x.jar"), true, true);
}

void PackFormatTest::ftbAppDirectory()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QString error;
    const QString root = temp.filePath(QStringLiteral("My FTB Instance"));
    const QByteArray modData("mod-bytes");
    const QByteArray cfgData("cfg-bytes");
    const QString versionJson = QString::fromUtf8(R"JSON({
      "id": 158, "name": "1.4.0", "parent": 1, "status": "success", "type": "release",
      "targets": [
        {"id": 24, "name": "forge", "version": "14.23.5.2847", "type": "modloader"},
        {"id": 2, "name": "minecraft", "version": "1.12.2", "type": "game"},
        {"id": -1, "name": "java", "version": "8.0.312+7", "type": "runtime"}
      ],
      "files": [
        {"id": 1, "path": "./mods", "name": "mod1.jar", "url": "https://dist.example/mod1.jar", "sha1": "%1", "size": 9, "type": "mod"},
        {"id": 2, "path": "./mods", "name": "missing.jar", "url": "https://dist.example/missing.jar", "sha1": "%2", "size": 4, "type": "mod"},
        {"id": 3, "path": "./mods", "name": "mismatch.jar", "url": "https://dist.example/mismatch.jar", "sha1": "%3", "size": 8, "type": "mod"},
        {"id": 4, "path": "./config/CoroUtil", "name": "General.toml", "url": "https://dist.example/General.toml", "sha1": "%4", "size": 9, "type": "config"},
        {"id": 5, "path": "./config", "name": "uefi.toml", "url": "https://dist.example/uefi.toml", "sha1": "%5", "size": 5, "optional": true, "type": "config"},
        {"id": 6, "path": "./config", "name": "server.toml", "url": "https://dist.example/server.toml", "sha1": "%6", "size": 5, "serveronly": true, "type": "config"},
        {"id": 7, "path": "./config", "name": "opt.toml", "url": "https://dist.example/opt.toml", "sha1": "%7", "size": 3, "type": "config"}
      ]
    })JSON")
        .arg(sha1hex(modData))
        .arg(sha1hex("miss"))
        .arg(sha1hex("expected"))
        .arg(sha1hex(cfgData))
        .arg(sha1hex("uefi!"))
        .arg(sha1hex("srv!!"))
        .arg(sha1hex("opt"));
    // 真实 FTB App 实例根：.ftbapp/version.json 是清单，根 version.json 只是标记文件。
    QVERIFY(put(root + "/.ftbapp/version.json", versionJson.toUtf8()));
    QVERIFY(put(root + "/version.json", R"({"__comment":"This file is not used by the app anymore."})"));
    QVERIFY(put(root + "/instance.json",
                R"({"uuid":"00000000-0000-0000-0000-000000000000","name":"我的 FTB 实例","version":"1.4.0","mcVersion":"1.12.2","modLoader":"forge","installComplete":true,"programArgs":"--demo","shellArgs":"--x","accounts":["secret"]})"));
    // 实际目录里已有的游戏文件：相符的复用、不一致的按清单重取、清单外的存档/配置作为本地条目。
    QVERIFY(put(root + "/mods/mod1.jar", modData));
    QVERIFY(put(root + "/mods/mismatch.jar", "wrong"));
    QVERIFY(put(root + "/mods/extra.jar", "extra-mod"));
    QVERIFY(put(root + "/config/CoroUtil/General.toml", cfgData));
    QVERIFY(put(root + "/config/server.toml", "server-only"));
    QVERIFY(put(root + "/config/user.toml", "user-config"));
    QVERIFY(put(root + "/config/almostunified/.gitignore", "ignore-me"));
    QVERIFY(put(root + "/saves/world/level.dat", "world-data"));
    QVERIFY(put(root + "/options.txt", "options"));
    QVERIFY(put(root + "/overrides/config/override.toml", "override"));
    // 帐号、内部启动脚本与内部元数据不应成为导入条目。
    QVERIFY(put(root + "/accounts.json", "{}"));
    QVERIFY(put(root + "/launcher_profiles.json", "{}"));
    QVERIFY(put(root + "/usercache.json", "[]"));
    QVERIFY(put(root + "/instance.json.bak", "{}"));
    QVERIFY(put(root + "/instance.json__tmp", "{}"));
    QVERIFY(put(root + "/modifications.json", "{}"));
    QVERIFY(put(root + "/version_mods.json", "{}"));
    QVERIFY(put(root + "/start.sh", "#!/bin/sh\njava -jar server.jar\n"));
    QVERIFY(put(root + "/start.bat", "@echo off\n"));
    QVERIFY(put(root + "/run.sh", "#!/bin/sh\n"));
    QVERIFY(put(root + "/launch.command", "#!/bin/sh\n"));
    QVERIFY(put(root + "/logs/latest.log", "log-data"));
    QVERIFY(put(root + "/.hidden/secret.txt", "secret"));

    Manifest manifest;
    QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
    QCOMPARE(manifest.format, QStringLiteral("FTB App"));
    QCOMPARE(manifest.name, QStringLiteral("我的 FTB 实例"));
    QCOMPARE(manifest.version, QStringLiteral("1.4.0"));
    QCOMPARE(manifest.minecraft, QStringLiteral("1.12.2"));
    QCOMPARE(manifest.loader, QStringLiteral("forge"));
    QCOMPARE(manifest.loaderVersion, QStringLiteral("14.23.5.2847"));
    QStringList paths = pathList(manifest);
    paths.sort();
    QCOMPARE(paths.join(QStringLiteral("|")),
             QStringLiteral("config/CoroUtil/General.toml|config/almostunified/.gitignore|config/opt.toml|config/override.toml|"
                            "config/uefi.toml|config/user.toml|mods/extra.jar|mods/mismatch.jar|mods/missing.jar|mods/mod1.jar|"
                            "options.txt|saves/world/level.dat"));
    // 相符的实际文件复用为本地条目。
    const File *mod1 = entryAt(manifest, QStringLiteral("mods/mod1.jar"));
    QVERIFY(mod1);
    QCOMPARE(mod1->source, QStringLiteral("mods/mod1.jar"));
    QCOMPARE(mod1->title, QStringLiteral("mod1.jar"));
    QVERIFY(mod1->urls.isEmpty());
    QVERIFY(mod1->platform.isEmpty());
    QCOMPARE(mod1->required, true);
    const File *general = entryAt(manifest, QStringLiteral("config/CoroUtil/General.toml"));
    QVERIFY(general);
    QCOMPARE(general->source, QStringLiteral("config/CoroUtil/General.toml"));
    QVERIFY(general->urls.isEmpty());
    // 清单未列出的实际存档、配置与覆盖文件都保留为可取消勾选的本地条目。
    const File *save = entryAt(manifest, QStringLiteral("saves/world/level.dat"));
    QVERIFY(save);
    QCOMPARE(save->source, QStringLiteral("saves/world/level.dat"));
    QCOMPARE(save->required, true);
    const File *user = entryAt(manifest, QStringLiteral("config/user.toml"));
    QVERIFY(user);
    QCOMPARE(user->source, QStringLiteral("config/user.toml"));
    const File *nestedIgnore = entryAt(manifest, QStringLiteral("config/almostunified/.gitignore"));
    QVERIFY(nestedIgnore); // 子目录里的点号文件名正常保留，顶层点号条目不导入
    QCOMPARE(nestedIgnore->source, QStringLiteral("config/almostunified/.gitignore"));
    const File *override = entryAt(manifest, QStringLiteral("config/override.toml"));
    QVERIFY(override);
    QCOMPARE(override->source, QStringLiteral("overrides/config/override.toml"));
    const File *extra = entryAt(manifest, QStringLiteral("mods/extra.jar"));
    QVERIFY(extra);
    QCOMPARE(extra->source, QStringLiteral("mods/extra.jar"));
    const File *options = entryAt(manifest, QStringLiteral("options.txt"));
    QVERIFY(options);
    QCOMPARE(options->source, QStringLiteral("options.txt"));
    // 缺失的文件仍走远程；不一致的实际文件不覆盖清单版本，并给出告警。
    const File *missing = entryAt(manifest, QStringLiteral("mods/missing.jar"));
    QVERIFY(missing);
    QVERIFY(missing->source.isEmpty());
    QVERIFY(!missing->urls.isEmpty());
    const File *mismatch = entryAt(manifest, QStringLiteral("mods/mismatch.jar"));
    QVERIFY(mismatch);
    QVERIFY(mismatch->source.isEmpty());
    QVERIFY(mismatch->urls.join(QStringLiteral("|")).contains(QStringLiteral("mismatch.jar")));
    const File *uefi = entryAt(manifest, QStringLiteral("config/uefi.toml"));
    QVERIFY(uefi);
    QVERIFY(uefi->source.isEmpty());
    QCOMPARE(uefi->required, false);
    QVERIFY2(!manifest.warnings.join(QStringLiteral("|")).contains(QStringLiteral("server.toml")), "serveronly 文件不应产生本地/远程条目");
    bool mismatchWarned = false;
    for (const QString &warning : manifest.warnings)
        if (warning.contains(QStringLiteral("不一致")) && warning.contains(QStringLiteral("mismatch.jar"))) mismatchWarned = true;
    QVERIFY2(mismatchWarned, "不一致的本地文件应给出重新获取告警");
    // 仅服务端文件、帐号、启动脚本、内部元数据和顶层点号目录都不导入。
    const QStringList excluded{
        QStringLiteral("config/server.toml"), QStringLiteral("accounts.json"), QStringLiteral("launcher_accounts.json"),
        QStringLiteral("launcher_profiles.json"), QStringLiteral("usercache.json"), QStringLiteral("usernamecache.json"),
        QStringLiteral("instance.json"), QStringLiteral("instance.json.bak"), QStringLiteral("instance.json__tmp"),
        QStringLiteral("version.json"), QStringLiteral(".ftbapp/version.json"), QStringLiteral("modifications.json"),
        QStringLiteral("version_mods.json"), QStringLiteral("start.sh"), QStringLiteral("start.bat"),
        QStringLiteral("run.sh"), QStringLiteral("launch.command"), QStringLiteral("logs/latest.log"),
        QStringLiteral(".hidden/secret.txt"),
    };
    for (const QString &path : excluded) QVERIFY2(!entryAt(manifest, path), qPrintable(path));
    // 原件保持不变。
    QCOMPARE(readAll(root + "/mods/mod1.jar"), modData);
    QCOMPARE(readAll(root + "/config/user.toml"), QByteArray("user-config"));
    QCOMPARE(readAll(root + "/saves/world/level.dat"), QByteArray("world-data"));
    QVERIFY(QFileInfo::exists(root + "/accounts.json"));
    QVERIFY(QFileInfo::exists(root + "/start.sh"));

    // 包装文件夹里的 FTB App 实例：source 带包装前缀，显示名称仍从实例根 instance.json 读取。
    {
        const QString outer = temp.filePath("wrapped");
        QVERIFY(put(outer + "/Inner/.ftbapp/version.json", versionJson.toUtf8()));
        QVERIFY(put(outer + "/Inner/instance.json", R"({"name":"包装里的实例"})"));
        QVERIFY(put(outer + "/Inner/mods/mod1.jar", modData));
        Manifest wrapped;
        QVERIFY2(parse(outer, &wrapped, &error), qPrintable(error));
        QCOMPARE(wrapped.format, QStringLiteral("FTB App"));
        QCOMPARE(wrapped.name, QStringLiteral("包装里的实例"));
        QCOMPARE(wrapped.version, QStringLiteral("1.4.0"));
        const File *mod = entryAt(wrapped, QStringLiteral("mods/mod1.jar"));
        QVERIFY(mod);
        QCOMPARE(mod->source, QStringLiteral("Inner/mods/mod1.jar"));
    }

    // 直接 version.json：只有具备 FTB 特征才识别；标记文件或普通 JSON 不当作 FTB 清单。
    {
        const QString direct = temp.filePath("direct-version");
        QVERIFY(put(direct + "/version.json", versionJson.toUtf8()));
        Manifest m;
        QVERIFY2(parse(direct, &m, &error), qPrintable(error));
        QCOMPARE(m.format, QStringLiteral("FTB App"));
        QCOMPARE(m.version, QStringLiteral("1.4.0"));
        QCOMPARE(m.name, QStringLiteral("direct-version"));
        QVERIFY(entryAt(m, QStringLiteral("mods/mod1.jar")));
    }
    {
        const QString notFtb = temp.filePath("not-ftb-version");
        QVERIFY(put(notFtb + "/version.json", R"({"name":"Not FTB","version":"1.0","files":[]})"));
        Manifest m;
        QVERIFY(!parse(notFtb, &m, &error));
        QVERIFY2(error.contains(QStringLiteral("无法识别")), qPrintable(error));
    }
    {
        const QString markerOnly = temp.filePath("marker-only");
        QVERIFY(put(markerOnly + "/version.json", R"({"__comment":"marker only"})"));
        Manifest m;
        QVERIFY(!parse(markerOnly, &m, &error));
        QVERIFY2(error.contains(QStringLiteral("无法识别")), qPrintable(error));
    }
    // 根 version.json 标记 + 旧 manifest.json：仍按旧 manifest.json 识别。
    {
        const QString oldRoot = temp.filePath("marker-plus-manifest");
        QVERIFY(put(oldRoot + "/version.json", R"({"__comment":"marker"})"));
        QVERIFY(put(oldRoot + "/manifest.json",
                    R"({"name":"Legacy Pack","version":"2.0","targets":[{"type":"game","name":"1.20.1","version":"1.20.1"}],"files":[{"path":"mods/a.jar","url":"https://dist.example/a.jar","sha1":"0123456789abcdef0123456789abcdef01234567","size":3}]})"));
        Manifest m;
        QVERIFY2(parse(oldRoot, &m, &error), qPrintable(error));
        QCOMPARE(m.format, QStringLiteral("FTB App"));
        QCOMPARE(m.name, QStringLiteral("Legacy Pack"));
        QCOMPARE(m.version, QStringLiteral("2.0"));
        QVERIFY(entryAt(m, QStringLiteral("mods/a.jar")));
    }
    // instance.json 的显示名称优先于清单名与目录名。
    {
        const QString named = temp.filePath("instance-named");
        QVERIFY(put(named + "/manifest.json",
                    R"({"name":"Pack Name","version":"3.0","targets":[{"type":"game","name":"1.20.1","version":"1.20.1"}],"files":[]})"));
        QVERIFY(put(named + "/instance.json", R"({"name":"Instance Display"})"));
        Manifest m;
        QVERIFY2(parse(named, &m, &error), qPrintable(error));
        QCOMPARE(m.name, QStringLiteral("Instance Display"));
        QCOMPARE(m.version, QStringLiteral("3.0"));
    }
}

void PackFormatTest::ftbRealSamples()
{
    // 真实 FTB 官方样本只在工作区提供时运行；样本内容不写入产品代码、测试或日志。
    QString sampleDir;
    const QStringList candidates{
        QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(QStringLiteral("../build-ftb-coverage")),
        QDir::current().absoluteFilePath(QStringLiteral("build-ftb-coverage")),
    };
    for (const QString &dir : candidates) {
        if (QFileInfo::exists(dir + QStringLiteral("/version-1-158.json"))
            && QFileInfo::exists(dir + QStringLiteral("/version-126-12599.json"))) {
            sampleDir = dir;
            break;
        }
    }
    if (sampleDir.isEmpty())
        QSKIP("工作区未提供 build-ftb-coverage 真实 FTB 样本，跳过真实样本复验（合成回归仍会运行）。");
    struct Sample {
        QString file, minecraft, loader, loaderVersion, version, mustHave, gitignorePath;
        int count;
    };
    const QList<Sample> samples{
        {QStringLiteral("version-1-158.json"), QStringLiteral("1.12.2"), QStringLiteral("forge"),
         QStringLiteral("14.23.5.2847"), QStringLiteral("1.4.0"), QStringLiteral("mods/Bookshelf-1.12.2-2.3.590.jar"),
         QString(), 1508},
        {QStringLiteral("version-126-12599.json"), QStringLiteral("1.21.1"), QStringLiteral("neoforge"),
         QStringLiteral("21.1.74"), QStringLiteral("1.4.1"), QStringLiteral("config/CoroUtil/General.toml"),
         QStringLiteral("config/almostunified/.gitignore"), 1235},
    };
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    for (const Sample &sample : samples) {
        const QByteArray bytes = readAll(sampleDir + QLatin1Char('/') + sample.file);
        QVERIFY2(bytes.size() > 100000, qPrintable(sample.file));
        const QString tag = sample.file.section(QLatin1Char('.'), 0, 0);
        // 几何 1：隔离目录里只有 manifest.json。
        const QString rootA = temp.filePath(QStringLiteral("iso-") + tag + QStringLiteral("-manifest"));
        QVERIFY(put(rootA + QStringLiteral("/manifest.json"), bytes));
        Manifest a;
        QString error;
        QVERIFY2(parse(rootA, &a, &error), qPrintable(sample.file + QStringLiteral(" manifest.json: ") + error));
        QCOMPARE(a.format, QStringLiteral("FTB App"));
        QCOMPARE(a.name, QFileInfo(rootA).fileName());
        QCOMPARE(a.version, sample.version);
        QCOMPARE(a.minecraft, sample.minecraft);
        QCOMPARE(a.loader, sample.loader);
        QCOMPARE(a.loaderVersion, sample.loaderVersion);
        QCOMPARE(a.files.size(), sample.count);
        QVERIFY(entryAt(a, sample.mustHave));
        if (!sample.gitignorePath.isEmpty()) QVERIFY(entryAt(a, sample.gitignorePath));
        int badSource = 0, badPlatform = 0, badUrls = 0, badPath = 0, badApp = 0;
        for (const File &file : a.files) {
            if (!file.source.isEmpty()) ++badSource;
            if (file.platform != QStringLiteral("ftb")) ++badPlatform;
            if (file.urls.isEmpty()) ++badUrls;
            if (!safePath(file.path)) ++badPath;
            if (file.path.startsWith(QStringLiteral(".ftbapp/"))) ++badApp;
        }
        QVERIFY2(badSource + badPlatform + badUrls + badPath + badApp == 0,
                 qPrintable(QStringLiteral("远程/路径检查失败：source=%1 platform=%2 urls=%3 path=%4 ftbapp=%5")
                                .arg(badSource).arg(badPlatform).arg(badUrls).arg(badPath).arg(badApp)));
        QVERIFY2(!a.warnings.join(QStringLiteral("|")).contains(QStringLiteral("不一致")), "隔离目录不应触发本地一致性告警");

        // 几何 2：隔离目录里 .ftbapp/version.json + 根标记 version.json + instance.json 显示名称。
        const QString rootB = temp.filePath(QStringLiteral("iso-") + tag + QStringLiteral("-ftbapp"));
        QVERIFY(put(rootB + QStringLiteral("/.ftbapp/version.json"), bytes));
        QVERIFY(put(rootB + QStringLiteral("/version.json"), R"({"__comment":"marker"})"));
        QVERIFY(put(rootB + QStringLiteral("/instance.json"), QByteArray(R"({"name":"隔离真实样本"})")));
        Manifest b;
        error.clear();
        QVERIFY2(parse(rootB, &b, &error), qPrintable(sample.file + QStringLiteral(" .ftbapp/version.json: ") + error));
        QCOMPARE(b.format, QStringLiteral("FTB App"));
        QCOMPARE(b.name, QStringLiteral("隔离真实样本"));
        QCOMPARE(b.version, sample.version);
        QCOMPARE(b.minecraft, sample.minecraft);
        QCOMPARE(b.loader, sample.loader);
        QCOMPARE(b.loaderVersion, sample.loaderVersion);
        QCOMPARE(b.files.size(), sample.count);
        QStringList pathsA = pathList(a);
        QStringList pathsB = pathList(b);
        pathsA.sort();
        pathsB.sort();
        QCOMPARE(pathsB, pathsA);
    }
}

void PackFormatTest::mcbbs()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath("mcbbs");
    const QByteArray aData("addon-a"), cData("addon-c"), localData("addon-local"), cfData("curse-data");
    const QString meta = QString::fromUtf8(R"JSON({
      "manifestType": "minecraftModpack",
      "manifestVersion": 2,
      "name": "MCBBS Pack",
      "version": "3.0",
      "author": "a",
      "description": "bbs desc",
      "fileApi": "https://file.example.com/pack",
      "addons": [
        {"id": "game", "version": "1.20.1"},
        {"id": "forge", "version": "47.2.0"},
        {"id": "optifine", "version": "1.0"}
      ],
      "files": [
        {"path": "mods/a.jar", "hash": "%1", "force": true},
        {"path": "config/c.toml", "hash": "%2", "force": false},
        {"path": "config/local.toml", "hash": "%3", "force": false},
        {"projectID": 123, "fileID": 456, "fileName": "cf.jar", "url": "https://edge.forgecdn.net/files/123/456/cf.jar", "force": true},
        {"projectID": 999, "fileID": 888, "fileName": "", "url": "", "force": true}
      ],
      "libraries": [{"name": "a:b:1"}],
      "launchInfo": {"launchArgument": ["--x"], "javaArgument": []},
      "settings": {"install_mods": true, "install_resourcepack": true}
    })JSON").arg(sha1hex(aData), sha1hex(cData), sha1hex(localData));
    QVERIFY(put(root + "/mcbbs.packmeta", meta.toUtf8()));
    QVERIFY(put(root + "/overrides/config/local.toml", "local"));
    QVERIFY(put(root + "/overrides/mods/local.jar", "local-jar"));

    QString error;
    Manifest parsed;
    QVERIFY2(parse(root, &parsed, &error), qPrintable(error));
    QCOMPARE(parsed.format, QStringLiteral("MCBBS"));
    QCOMPARE(parsed.name, QStringLiteral("MCBBS Pack"));
    QCOMPARE(parsed.version, QStringLiteral("3.0"));
    QCOMPARE(parsed.description, QStringLiteral("bbs desc"));
    QCOMPARE(parsed.minecraft, QStringLiteral("1.20.1"));
    QCOMPARE(parsed.loader, QStringLiteral("forge"));
    QCOMPARE(parsed.loaderVersion, QStringLiteral("47.2.0"));
    QCOMPARE(pathList(parsed).join(QStringLiteral("|")), QStringLiteral("config/c.toml|config/local.toml|mods/a.jar|mods/cf.jar|mods/local.jar|<empty>"));
    const File *c = entryAt(parsed, QStringLiteral("config/c.toml"));
    QVERIFY(c);
    QCOMPARE(c->platform, QStringLiteral("direct"));
    QCOMPARE(c->urls.join(QStringLiteral("|")), QStringLiteral("https://file.example.com/pack/overrides/config/c.toml"));
    QCOMPARE(c->sha1, sha1hex(cData));
    QCOMPARE(c->required, true);
    QVERIFY(c->source.isEmpty());
    const File *local = entryAt(parsed, QStringLiteral("config/local.toml"));
    QVERIFY(local);
    QCOMPARE(local->source, QStringLiteral("overrides/config/local.toml"));
    QVERIFY(local->urls.isEmpty());
    const File *a = entryAt(parsed, QStringLiteral("mods/a.jar"));
    QVERIFY(a);
    QCOMPARE(a->platform, QStringLiteral("direct"));
    QCOMPARE(a->urls.join(QStringLiteral("|")), QStringLiteral("https://file.example.com/pack/overrides/mods/a.jar"));
    QCOMPARE(a->sha1, sha1hex(aData));
    QCOMPARE(a->required, true);
    const File *cf = entryAt(parsed, QStringLiteral("mods/cf.jar"));
    QVERIFY(cf);
    QCOMPARE(cf->platform, QStringLiteral("curseforge"));
    QCOMPARE(cf->projectId, QStringLiteral("123"));
    QCOMPARE(cf->versionId, QStringLiteral("456"));
    QCOMPARE(cf->urls.join(QStringLiteral("|")), QStringLiteral("https://edge.forgecdn.net/files/123/456/cf.jar"));
    QCOMPARE(cf->title, QStringLiteral("cf.jar"));
    QCOMPARE(cf->required, true);
    const File *localJar = entryAt(parsed, QStringLiteral("mods/local.jar"));
    QVERIFY(localJar);
    QCOMPARE(localJar->source, QStringLiteral("overrides/mods/local.jar"));
    const File *empty = nullptr;
    for (const File &file : parsed.files)
        if (file.platform == QStringLiteral("curseforge") && file.path.isEmpty()) empty = &file;
    QVERIFY(empty);
    QCOMPARE(empty->projectId, QStringLiteral("999"));
    QCOMPARE(empty->versionId, QStringLiteral("888"));
    QCOMPARE(empty->required, true);
    bool optifineWarned = false, argsWarned = false, libsWarned = false;
    for (const QString &warning : parsed.warnings) {
        if (warning.contains(QStringLiteral("OptiFine"))) optifineWarned = true;
        if (warning.contains(QStringLiteral("启动参数"))) argsWarned = true;
        if (warning.contains(QStringLiteral("自定义库"))) libsWarned = true;
    }
    QVERIFY(optifineWarned);
    QVERIFY(argsWarned);
    QVERIFY(libsWarned);
}

void PackFormatTest::mcbbsVariantsAndErrors()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QString error;
    // install_mods/install_resourcepack 为 false 时，对应的远程文件成为可选项；manifest.json 回退识别。
    {
        const QString root = temp.filePath("mcbbs-settings");
        const QByteArray meta = QByteArray(R"({
          "manifestType": "minecraftModpack", "manifestVersion": 2, "name": "Opt", "version": "1",
          "fileApi": "https://file.example.com/p",
          "addons": [{"id": "game", "version": "1.20.1"}],
          "files": [
            {"path": "mods/a.jar", "hash": "0123456789abcdef0123456789abcdef01234567", "force": true},
            {"path": "resourcepacks/r.zip", "hash": "0123456789abcdef0123456789abcdef01234567", "force": true},
            {"path": "config/c.toml", "hash": "0123456789abcdef0123456789abcdef01234567", "force": true},
            {"projectID": 1, "fileID": 2, "fileName": "cf.jar", "url": "https://edge.forgecdn.net/x.jar", "force": true}
          ],
          "provider": {"install_mods": false, "install_resourcepack": false}
        })");
        QVERIFY(put(root + "/manifest.json", meta));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.format, QStringLiteral("MCBBS"));
        QCOMPARE(manifest.loader, QStringLiteral("none"));
        const File *mod = entryAt(manifest, QStringLiteral("mods/a.jar"));
        QVERIFY(mod);
        QCOMPARE(mod->required, false);
        const File *pack = entryAt(manifest, QStringLiteral("resourcepacks/r.zip"));
        QVERIFY(pack);
        QCOMPARE(pack->required, false);
        const File *cfg = entryAt(manifest, QStringLiteral("config/c.toml"));
        QVERIFY(cfg);
        QCOMPARE(cfg->required, true);
        const File *cf = entryAt(manifest, QStringLiteral("mods/cf.jar"));
        QVERIFY(cf);
        QCOMPARE(cf->required, false);
    }
    // 多个加载器；addons 无效。
    auto expectFail = [&](const QString &label, const QByteArray &meta) {
        const QString root = temp.filePath("mcbbs-bad-" + label);
        QVERIFY(put(root + "/mcbbs.packmeta", meta));
        Manifest manifest;
        QString failure;
        QVERIFY2(!parse(root, &manifest, &failure), qPrintable(label));
        QVERIFY2(!failure.isEmpty(), qPrintable(label));
    };
    expectFail(QStringLiteral("multi-loader"), R"({"name":"x","version":"1","fileApi":"https://f.example.com/p","addons":[{"id":"game","version":"1.20.1"},{"id":"forge","version":"47.2.0"},{"id":"fabric","version":"0.15.0"}],"files":[]})");
    expectFail(QStringLiteral("no-game"), R"({"name":"x","version":"1","fileApi":"https://f.example.com/p","addons":[{"id":"forge","version":"47.2.0"}],"files":[]})");
    expectFail(QStringLiteral("no-addons"), R"({"name":"x","version":"1","files":[]})");
    expectFail(QStringLiteral("bad-json"), "{not json");
    expectFail(QStringLiteral("traversal-path"), R"({"name":"x","version":"1","fileApi":"https://f.example.com/p","addons":[{"id":"game","version":"1.20.1"}],"files":[{"path":"../mods/a.jar","hash":"0123456789abcdef0123456789abcdef01234567"}]})");
    expectFail(QStringLiteral("bad-hash"), R"({"name":"x","version":"1","fileApi":"https://f.example.com/p","addons":[{"id":"game","version":"1.20.1"}],"files":[{"path":"mods/a.jar","hash":"abc"}]})");
    expectFail(QStringLiteral("no-fileapi"), R"({"name":"x","version":"1","addons":[{"id":"game","version":"1.20.1"}],"files":[{"path":"mods/a.jar","hash":"0123456789abcdef0123456789abcdef01234567"}]})");
    expectFail(QStringLiteral("http-fileapi"), R"({"name":"x","version":"1","fileApi":"http://file.example.com/p","addons":[{"id":"game","version":"1.20.1"}],"files":[{"path":"mods/a.jar","hash":"0123456789abcdef0123456789abcdef01234567"}]})");
    expectFail(QStringLiteral("bad-curse-ids"), R"({"name":"x","version":"1","addons":[{"id":"game","version":"1.20.1"}],"files":[{"projectID":1,"fileID":0,"fileName":"x.jar"}]})");
    expectFail(QStringLiteral("bad-filename"), R"({"name":"x","version":"1","addons":[{"id":"game","version":"1.20.1"}],"files":[{"projectID":1,"fileID":2,"fileName":"../x.jar"}]})");
    expectFail(QStringLiteral("loader-no-version"), R"({"name":"x","version":"1","addons":[{"id":"game","version":"1.20.1"},{"id":"forge","version":""}],"files":[]})");
}

void PackFormatTest::genericManifest()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath("generic");
    const QByteArray bData("generic-b"), localData("generic-local");
    const QString manifest = QString::fromUtf8(R"JSON({
      "name": "Generic Pack",
      "version": "0.9",
      "description": "gen desc",
      "minecraft": "1.20.1",
      "loader": "fabric",
      "loaderVersion": "0.15.0",
      "overrides": "overrides",
      "files": [
        {"path": "mods/a.jar", "url": "https://example.com/a.jar", "sha1": "%1", "size": 5, "required": false},
        {"path": "mods/b.jar", "urls": ["https://example.com/b.jar", "http://insecure.example/b.jar"], "sha256": "%2", "fileSize": 9},
        {"path": "config/c.txt", "url": "https://example.com/c.txt", "sha1": "%3"},
        {"path": "config/local.txt", "url": "https://example.com/local.txt", "sha1": "%4"},
        {"path": "mods/d.jar", "platform": "curseforge", "projectId": 123, "versionId": 456},
        {"path": "mods/e.jar", "platform": "modrinth", "projectId": "P", "versionId": "V", "urls": ["https://cdn.modrinth.com/e.jar"], "sha512": "%5"}
      ]
    })JSON").arg(sha1hex("a"), sha256hex(bData), sha1hex("c"), sha1hex(localData), sha512hex("e"));
    QVERIFY(put(root + "/manifest.json", manifest.toUtf8()));
    QVERIFY(put(root + "/overrides/config/local.txt", "local-override"));
    QVERIFY(put(root + "/overrides/config/from-override.txt", "from-override"));

    QString error;
    Manifest parsed;
    QVERIFY2(parse(root, &parsed, &error), qPrintable(error));
    QCOMPARE(parsed.format, QStringLiteral("Manifest"));
    QCOMPARE(parsed.name, QStringLiteral("Generic Pack"));
    QCOMPARE(parsed.version, QStringLiteral("0.9"));
    QCOMPARE(parsed.description, QStringLiteral("gen desc"));
    QCOMPARE(parsed.minecraft, QStringLiteral("1.20.1"));
    QCOMPARE(parsed.loader, QStringLiteral("fabric"));
    QCOMPARE(parsed.loaderVersion, QStringLiteral("0.15.0"));
    QCOMPARE(pathList(parsed).join(QStringLiteral("|")), QStringLiteral("config/c.txt|config/from-override.txt|config/local.txt|mods/a.jar|mods/b.jar|mods/d.jar|mods/e.jar"));
    const File *local = entryAt(parsed, QStringLiteral("config/local.txt"));
    QVERIFY(local);
    QCOMPARE(local->source, QStringLiteral("overrides/config/local.txt"));
    QVERIFY(local->urls.isEmpty());
    const File *a = entryAt(parsed, QStringLiteral("mods/a.jar"));
    QVERIFY(a);
    QCOMPARE(a->platform, QStringLiteral("direct"));
    QCOMPARE(a->urls.join(QStringLiteral("|")), QStringLiteral("https://example.com/a.jar"));
    QCOMPARE(a->sha1, sha1hex("a"));
    QCOMPARE(a->size, qint64(5));
    QCOMPARE(a->required, false);
    QCOMPARE(a->title, QStringLiteral("a.jar"));
    const File *b = entryAt(parsed, QStringLiteral("mods/b.jar"));
    QVERIFY(b);
    QCOMPARE(b->urls.join(QStringLiteral("|")), QStringLiteral("https://example.com/b.jar"));
    QCOMPARE(b->sha256, sha256hex(bData));
    QCOMPARE(b->size, qint64(9));
    QCOMPARE(b->required, true);
    const File *d = entryAt(parsed, QStringLiteral("mods/d.jar"));
    QVERIFY(d);
    QCOMPARE(d->platform, QStringLiteral("curseforge"));
    QCOMPARE(d->projectId, QStringLiteral("123"));
    QCOMPARE(d->versionId, QStringLiteral("456"));
    QVERIFY(d->urls.isEmpty());
    const File *e = entryAt(parsed, QStringLiteral("mods/e.jar"));
    QVERIFY(e);
    QCOMPARE(e->platform, QStringLiteral("modrinth"));
    QCOMPARE(e->projectId, QStringLiteral("P"));
    QCOMPARE(e->versionId, QStringLiteral("V"));
    QCOMPARE(e->sha512, sha512hex("e"));
    QCOMPARE(e->urls.join(QStringLiteral("|")), QStringLiteral("https://cdn.modrinth.com/e.jar"));

    // minecraft 对象形式 + 直接 URL 文件。
    {
        const QString objRoot = temp.filePath("generic-object");
        {
        const QByteArray jsonData = R"JSON({"name":"Obj","minecraft":{"version":"1.18.2"},"files":[{"path":"mods/x.jar","url":"https://example.com/x.jar"}]})JSON";
        QVERIFY(put(objRoot + "/manifest.json", jsonData));
    }
        Manifest manifest;
        QVERIFY2(parse(objRoot, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.format, QStringLiteral("Manifest"));
        QCOMPARE(manifest.minecraft, QStringLiteral("1.18.2"));
        QCOMPARE(manifest.loader, QStringLiteral("none"));
        QCOMPARE(pathList(manifest).join(QStringLiteral("|")), QStringLiteral("mods/x.jar"));
    }
    // 以 forge 字段给出加载器。
    {
        const QString forgeRoot = temp.filePath("generic-forge");
        QVERIFY(put(forgeRoot + "/manifest.json", R"JSON({"name":"F","minecraft":"1.20.1","forge":"47.2.0","files":[]})JSON"));
        Manifest manifest;
        QVERIFY2(parse(forgeRoot, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.loader, QStringLiteral("forge"));
        QCOMPARE(manifest.loaderVersion, QStringLiteral("47.2.0"));
    }
    // fileName 回退到 mods/。
    {
        const QString fnRoot = temp.filePath("generic-filename");
        {
        const QByteArray jsonData = R"JSON({"name":"FN","minecraft":"1.20.1","files":[{"fileName":"only.jar","url":"https://example.com/only.jar"}]})JSON";
        QVERIFY(put(fnRoot + "/manifest.json", jsonData));
    }
        Manifest manifest;
        QVERIFY2(parse(fnRoot, &manifest, &error), qPrintable(error));
        QCOMPARE(pathList(manifest).join(QStringLiteral("|")), QStringLiteral("mods/only.jar"));
    }
}

void PackFormatTest::genericManifestErrors()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QString error;
    auto expectFail = [&](const QString &label, const QByteArray &json) {
        const QString root = temp.filePath("generic-bad-" + label);
        QVERIFY(put(root + "/manifest.json", json));
        Manifest manifest;
        QString failure;
        QVERIFY2(!parse(root, &manifest, &failure), qPrintable(label));
        QVERIFY2(!failure.isEmpty(), qPrintable(label));
    };
    expectFail(QStringLiteral("no-minecraft"), R"({"name":"x","files":[{"path":"mods/a.jar","url":"https://example.com/a.jar"}]})");
    expectFail(QStringLiteral("direct-no-url"), R"({"name":"x","minecraft":"1.20.1","files":[{"path":"mods/a.jar","url":"http://insecure.example/a.jar"}]})");
    expectFail(QStringLiteral("traversal"), R"({"name":"x","minecraft":"1.20.1","files":[{"path":"../a.jar","url":"https://example.com/a.jar"}]})");
    expectFail(QStringLiteral("reserved"), R"({"name":"x","minecraft":"1.20.1","files":[{"path":"versions/a.jar","url":"https://example.com/a.jar"}]})");
    expectFail(QStringLiteral("cf-missing-ids"), R"({"name":"x","minecraft":"1.20.1","files":[{"path":"mods/a.jar","platform":"curseforge","projectId":123}]})");
    expectFail(QStringLiteral("unsupported-platform"), R"({"name":"x","minecraft":"1.20.1","files":[{"path":"mods/a.jar","platform":"github","projectId":"1","versionId":"2"}]})");
    expectFail(QStringLiteral("bad-hash"), R"({"name":"x","minecraft":"1.20.1","files":[{"path":"mods/a.jar","url":"https://example.com/a.jar","sha256":"zz"}]})");
    expectFail(QStringLiteral("unknown-loader"), R"({"name":"x","minecraft":"1.20.1","loader":"rift","loaderVersion":"1","files":[]})");
    expectFail(QStringLiteral("none-with-version"), R"({"name":"x","minecraft":"1.20.1","loader":"none","loaderVersion":"1","files":[]})");
    expectFail(QStringLiteral("multi-loader"), R"({"name":"x","minecraft":"1.20.1","forge":"47.2.0","fabric":"0.15.0","files":[]})");
    expectFail(QStringLiteral("loader-no-version"), R"({"name":"x","minecraft":"1.20.1","loader":"fabric","files":[]})");
    expectFail(QStringLiteral("files-not-array"), R"({"name":"x","minecraft":"1.20.1","files":{}})");
    expectFail(QStringLiteral("duplicate"), R"({"name":"x","minecraft":"1.20.1","files":[{"path":"mods/a.jar","url":"https://example.com/a.jar"},{"path":"mods/A.jar","url":"https://example.com/b.jar"}]})");
    expectFail(QStringLiteral("bad-overrides"), R"({"name":"x","minecraft":"1.20.1","overrides":"../evil","files":[]})");
    expectFail(QStringLiteral("bad-size"), R"({"name":"x","minecraft":"1.20.1","files":[{"path":"mods/a.jar","url":"https://example.com/a.jar","size":-2}]})");
}

void PackFormatTest::wrapperAndRootErrors()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QString error;

    // 两个候选文件夹 → 拒绝并点名。
    {
        const QString root = temp.filePath("two");
        QVERIFY(makeLqj(root + "/a", QByteArray("minecraft=1.20.1\nloader=none\nloaderVersion=\n"), QByteArray("name=A\n"), QByteArray("1\n")));
        QVERIFY(makeLqj(root + "/b", QByteArray("minecraft=1.20.1\nloader=none\nloaderVersion=\n"), QByteArray("name=B\n"), QByteArray("1\n")));
        Manifest manifest;
        QVERIFY(!parse(root, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("a")) && error.contains(QStringLiteral("b")), qPrintable(error));
    }
    // 包装文件夹里的清单损坏。
    {
        const QString root = temp.filePath("bad-inner");
        QVERIFY(put(root + "/inner/manifest.json", "{not json"));
        Manifest manifest;
        QVERIFY(!parse(root, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("manifest.json")), qPrintable(error));
    }
    // 根目录清单损坏，不回退到其它目录。
    {
        const QString root = temp.filePath("bad-root");
        QVERIFY(put(root + "/manifest.json", "[]"));
        QVERIFY(makeLqj(root + "/inner"));
        Manifest manifest;
        QVERIFY(!parse(root, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("manifest.json")), qPrintable(error));
    }
    // 无法识别的 manifest.json。
    {
        const QString root = temp.filePath("unknown-manifest");
        QVERIFY(put(root + "/manifest.json", R"({"hello":"world"})"));
        Manifest manifest;
        QVERIFY(!parse(root, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("manifest.json")), qPrintable(error));
    }
    // 两层包装不被支持。
    {
        const QString root = temp.filePath("nested");
        QVERIFY(makeLqj(root + "/outer/inner"));
        Manifest manifest;
        QVERIFY(!parse(root, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("无法识别")), qPrintable(error));
    }
    // 包装文件夹名称不安全。
    {
        const QString root = temp.filePath("bad-wrapper-name");
        QVERIFY(makeLqj(root + "/bad:name"));
        Manifest manifest;
        QVERIFY(!parse(root, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("包装文件夹")), qPrintable(error));
    }
    // 根目录没有清单、只有文件。
    {
        const QString root = temp.filePath("empty-root");
        QVERIFY(put(root + "/README.md", "hi"));
        Manifest manifest;
        QVERIFY(!parse(root, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("无法识别")), qPrintable(error));
    }
    // 非法 root。
    {
        Manifest manifest;
        QVERIFY(!parse(QString(), &manifest, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!parse(temp.filePath("missing"), &manifest, &error));
        QVERIFY(!parse(temp.filePath("stray.txt"), &manifest, &error));
    }
    // 包装目录检测忽略隐藏目录与符号链接目录。
    {
        const QString root = temp.filePath("junk-wrapper");
        const QString inner = root + "/RealPack";
        QVERIFY(makeLqj(inner, QByteArray("minecraft=1.20.1\nloader=fabric\nloaderVersion=0.15.0\n"),
                        QByteArray("name=Real\n"), QByteArray("1.0\n")));
        QVERIFY(put(root + "/.hidden/game.txt", "minecraft=9.9.9\n"));
        QVERIFY(put(root + "/__MACOSX/._x", "junk"));
        Manifest manifest;
        QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
        QCOMPARE(manifest.name, QStringLiteral("Real"));
    }
}

void PackFormatTest::symlinksRejected()
{
#ifndef Q_OS_WIN
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString outsideDir = temp.filePath("outside");
    QVERIFY(put(outsideDir + "/mods/evil.jar", "evil"));
    QVERIFY(put(outsideDir + "/evil.toml", "evil"));
    QString error;

    // root 本身是链接。
    {
        const QString root = temp.filePath("link-root");
        QVERIFY(makeLqj(root));
        const QString link = temp.filePath("root-link");
        QVERIFY(QFile::link(root, link));
        Manifest manifest;
        QVERIFY(!parse(link, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
    }
    // MultiMC 游戏目录中的文件链接。
    {
        const QString root = temp.filePath("mmc-link");
        QVERIFY(put(root + "/mmc-pack.json", R"({"formatVersion":1,"components":[{"uid":"net.minecraft","version":"1.20.1"}]})"));
        QVERIFY(put(root + "/instance.cfg", "InstanceType=OneSix\nname=L\n"));
        QVERIFY(QDir().mkpath(root + "/.minecraft/mods"));
        QVERIFY(QFile::link(outsideDir + "/mods/evil.jar", root + "/.minecraft/mods/link.jar"));
        Manifest manifest;
        QVERIFY(!parse(root, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("链接")), qPrintable(error));
    }
    // CurseForge overrides 中的目录链接。
    {
        const QString root = temp.filePath("cf-link");
        QVERIFY(put(root + "/manifest.json", R"({"manifestType":"minecraftModpack","name":"L","version":"1","minecraft":{"version":"1.20.1"},"files":[]})"));
        QVERIFY(QDir().mkpath(root + "/overrides"));
        const QString link = root + "/overrides/config";
        QVERIFY(QFile::link(outsideDir, link));
        Manifest manifest;
        QVERIFY(!parse(root, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("链接")), qPrintable(error));
    }
    // 根清单本身是链接。
    {
        const QString root = temp.filePath("manifest-link");
        QVERIFY(QDir().mkpath(root));
        const QString real = temp.filePath("real-manifest.json");
        QVERIFY(put(real, R"({"manifestType":"minecraftModpack","name":"L","version":"1","minecraft":{"version":"1.20.1"},"files":[]})"));
        QVERIFY(QFile::link(real, root + "/manifest.json"));
        Manifest manifest;
        QVERIFY(!parse(root, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
    }
    // instance.cfg 是链接。
    {
        const QString root = temp.filePath("cfg-link");
        QVERIFY(put(root + "/mmc-pack.json", R"({"formatVersion":1,"components":[{"uid":"net.minecraft","version":"1.20.1"}]})"));
        const QString real = temp.filePath("real.cfg");
        QVERIFY(put(real, "InstanceType=OneSix\nname=X\n"));
        QVERIFY(QFile::link(real, root + "/instance.cfg"));
        Manifest manifest;
        QVERIFY(!parse(root, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
    }
    // FTB App：.ftbapp 目录本身是链接。
    {
        const QString outsideApp = temp.filePath("ftb-outside-app");
        QVERIFY(put(outsideApp + "/.ftbapp/version.json",
                    R"({"name":"1.0","targets":[{"type":"game","name":"1.20.1","version":"1.20.1"}],"files":[]})"));
        const QString root = temp.filePath("ftb-app-link");
        QVERIFY(QDir().mkpath(root));
        QVERIFY(QFile::link(outsideApp + "/.ftbapp", root + "/.ftbapp"));
        Manifest manifest;
        QVERIFY(!parse(root, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
    }
    // FTB App：.ftbapp/version.json 是链接。
    {
        const QString root = temp.filePath("ftb-version-link");
        QVERIFY(QDir().mkpath(root + "/.ftbapp"));
        const QString real = temp.filePath("real-version.json");
        QVERIFY(put(real, R"({"name":"1.0","targets":[{"type":"game","name":"1.20.1","version":"1.20.1"}],"files":[]})"));
        QVERIFY(QFile::link(real, root + "/.ftbapp/version.json"));
        Manifest manifest;
        QVERIFY(!parse(root, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
    }
    // FTB App：instance.json 是链接。
    {
        const QString root = temp.filePath("ftb-instance-link");
        QVERIFY(put(root + "/.ftbapp/version.json",
                    R"({"name":"1.0","targets":[{"type":"game","name":"1.20.1","version":"1.20.1"}],"files":[]})"));
        const QString real = temp.filePath("real-instance.json");
        QVERIFY(put(real, R"({"name":"Linked Instance"})"));
        QVERIFY(QFile::link(real, root + "/instance.json"));
        Manifest manifest;
        QVERIFY(!parse(root, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
    }
    // FTB App：实际游戏目录里的文件链接。
    {
        const QString root = temp.filePath("ftb-local-link");
        QVERIFY(put(root + "/.ftbapp/version.json",
                    R"({"name":"1.0","targets":[{"type":"game","name":"1.20.1","version":"1.20.1"}],"files":[]})"));
        QVERIFY(QDir().mkpath(root + "/mods"));
        QVERIFY(QFile::link(outsideDir + "/mods/evil.jar", root + "/mods/link.jar"));
        Manifest manifest;
        QVERIFY(!parse(root, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("链接")), qPrintable(error));
    }
    // FTB App：直接 version.json 是链接。
    {
        const QString root = temp.filePath("ftb-direct-version-link");
        QVERIFY(QDir().mkpath(root));
        const QString real = temp.filePath("real-direct.json");
        QVERIFY(put(real, R"({"name":"1.0","targets":[{"type":"game","name":"1.20.1","version":"1.20.1"}],"files":[]})"));
        QVERIFY(QFile::link(real, root + "/version.json"));
        Manifest manifest;
        QVERIFY(!parse(root, &manifest, &error));
        QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
    }
#endif
}

void PackFormatTest::modLineAndParseModLine()
{
    const QByteArray data("mod-content");
    File full;
    full.path = QString::fromUtf8("mods/示例-1.0.jar");
    full.platform = QStringLiteral(" CurseForge ");
    full.projectId = QStringLiteral(" 123 ");
    full.versionId = QStringLiteral(" 456 ");
    full.sha1 = sha1hex(data);
    full.sha256 = sha256hex(data);
    full.sha512 = sha512hex(data);
    full.size = data.size();
    full.title = QStringLiteral("示例 \"标题\"\n第二行");
    full.alternatePlatform = QStringLiteral("Modrinth");
    full.alternateProjectId = QStringLiteral("proj");
    full.alternateVersionId = QStringLiteral("ver");
    full.urls = QStringList{QStringLiteral("https://example.com/ignored.jar")};
    full.source = QStringLiteral("data/mods/ignored.jar");
    full.required = false;

    const QString line = modLine(full);
    QVERIFY(!line.isEmpty());
    QVERIFY(!line.contains(QLatin1Char('\n')));
    QVERIFY(!line.contains(QLatin1String("://")));
    QJsonParseError parseError;
    const QJsonObject object = QJsonDocument::fromJson(line.toUtf8(), &parseError).object();
    QCOMPARE(parseError.error, QJsonParseError::NoError);
    QCOMPARE(object.value(QStringLiteral("platform")).toString(), QStringLiteral("curseforge"));
    QCOMPARE(object.value(QStringLiteral("projectId")).toString(), QStringLiteral("123"));
    QCOMPARE(object.value(QStringLiteral("versionId")).toString(), QStringLiteral("456"));
    QCOMPARE(object.value(QStringLiteral("path")).toString(), full.path);
    QCOMPARE(object.value(QStringLiteral("sha1")).toString(), full.sha1);
    QCOMPARE(object.value(QStringLiteral("sha256")).toString(), full.sha256);
    QCOMPARE(object.value(QStringLiteral("sha512")).toString(), full.sha512);
    QCOMPARE(object.value(QStringLiteral("size")).toInteger(), qint64(data.size()));
    QCOMPARE(object.value(QStringLiteral("title")).toString(), full.title);
    QCOMPARE(object.value(QStringLiteral("alternatePlatform")).toString(), QStringLiteral("modrinth"));
    QCOMPARE(object.value(QStringLiteral("alternateProjectId")).toString(), QStringLiteral("proj"));
    QCOMPARE(object.value(QStringLiteral("alternateVersionId")).toString(), QStringLiteral("ver"));
    for (const QString &forbidden : {QStringLiteral("urls"), QStringLiteral("url"), QStringLiteral("source"),
                                     QStringLiteral("required"), QStringLiteral("downloads")})
        QVERIFY2(!object.contains(forbidden), qPrintable(forbidden));

    File parsed;
    QString error;
    QVERIFY2(parseModLine(line, &parsed, &error), qPrintable(error));
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(parsed.path, full.path);
    QCOMPARE(parsed.platform, QStringLiteral("curseforge"));
    QCOMPARE(parsed.projectId, QStringLiteral("123"));
    QCOMPARE(parsed.versionId, QStringLiteral("456"));
    QCOMPARE(parsed.sha1, full.sha1);
    QCOMPARE(parsed.sha256, full.sha256);
    QCOMPARE(parsed.sha512, full.sha512);
    QCOMPARE(parsed.size, qint64(data.size()));
    QCOMPARE(parsed.title, full.title);
    QCOMPARE(parsed.alternatePlatform, QStringLiteral("modrinth"));
    QCOMPARE(parsed.alternateProjectId, QStringLiteral("proj"));
    QCOMPARE(parsed.alternateVersionId, QStringLiteral("ver"));
    QCOMPARE(parsed.required, true);
    QVERIFY(parsed.source.isEmpty());
    QVERIFY(parsed.urls.isEmpty());

    // 可选字段省略。
    File minimal;
    minimal.path = QStringLiteral("mods/min.jar");
    minimal.platform = QStringLiteral("modrinth");
    minimal.projectId = QStringLiteral("P");
    minimal.versionId = QStringLiteral("V");
    const QString minimalLine = modLine(minimal);
    QVERIFY(!minimalLine.isEmpty());
    const QJsonObject minimalObject = QJsonDocument::fromJson(minimalLine.toUtf8()).object();
    for (const QString &key : {QStringLiteral("sha1"), QStringLiteral("sha256"), QStringLiteral("sha512"),
                               QStringLiteral("size"), QStringLiteral("title"), QStringLiteral("alternatePlatform"),
                               QStringLiteral("alternateProjectId"), QStringLiteral("alternateVersionId")})
        QVERIFY2(!minimalObject.contains(key), qPrintable(key));
    File minimalParsed;
    QVERIFY2(parseModLine(minimalLine, &minimalParsed, &error), qPrintable(error));
    QCOMPARE(minimalParsed.sha1, QString());
    QCOMPARE(minimalParsed.sha256, QString());
    QCOMPARE(minimalParsed.sha512, QString());
    QCOMPARE(minimalParsed.size, qint64(-1));
    QCOMPARE(minimalParsed.title, QString());
    QCOMPARE(minimalParsed.alternatePlatform, QString());
    QCOMPARE(minimalParsed.required, true);

    // 手写 JSON：大小写哈希归一、前后空白容忍、未知字段忽略。
    const QString handwritten = QStringLiteral(
        "  {\"platform\":\"modrinth\",\"projectId\":\"P\",\"versionId\":\"V\",\"path\":\"mods/x.jar\","
        "\"sha1\":\"%1\",\"size\":7,\"unknown\":true}  \n").arg(sha1hex(data).toUpper());
    File hand;
    QVERIFY2(parseModLine(handwritten, &hand, &error), qPrintable(error));
    QCOMPARE(hand.sha1, sha1hex(data));
    QCOMPARE(hand.size, qint64(7));
    QCOMPARE(hand.platform, QStringLiteral("modrinth"));
    // 同样的记录可用 modLine 往返。
    QVERIFY(!modLine(hand).isEmpty());
}

void PackFormatTest::parseModLineErrors()
{
    auto expectFail = [](const QString &label, const QString &line) {
        File file;
        QString error;
        QVERIFY2(!parseModLine(line, &file, &error), qPrintable(label));
        QVERIFY2(!error.isEmpty(), qPrintable(label));
    };
    expectFail(QStringLiteral("empty"), QString());
    expectFail(QStringLiteral("blank"), QStringLiteral("   "));
    expectFail(QStringLiteral("array"), QStringLiteral("[]"));
    expectFail(QStringLiteral("not-json"), QStringLiteral("{oops"));
    expectFail(QStringLiteral("empty-object"), QStringLiteral("{}"));
    expectFail(QStringLiteral("no-platform"), QStringLiteral(R"({"projectId":"P","versionId":"V","path":"mods/x.jar"})"));
    expectFail(QStringLiteral("direct-platform"), QStringLiteral(R"({"platform":"direct","projectId":"P","versionId":"V","path":"mods/x.jar"})"));
    expectFail(QStringLiteral("unknown-platform"), QStringLiteral(R"({"platform":"github","projectId":"P","versionId":"V","path":"mods/x.jar"})"));
    expectFail(QStringLiteral("platform-number"), QStringLiteral(R"({"platform":5,"projectId":"P","versionId":"V","path":"mods/x.jar"})"));
    expectFail(QStringLiteral("no-project"), QStringLiteral(R"({"platform":"modrinth","versionId":"V","path":"mods/x.jar"})"));
    expectFail(QStringLiteral("empty-project"), QStringLiteral(R"({"platform":"modrinth","projectId":" ","versionId":"V","path":"mods/x.jar"})"));
    expectFail(QStringLiteral("project-number"), QStringLiteral(R"({"platform":"modrinth","projectId":123,"versionId":"V","path":"mods/x.jar"})"));
    expectFail(QStringLiteral("no-version"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","path":"mods/x.jar"})"));
    expectFail(QStringLiteral("no-path"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V"})"));
    expectFail(QStringLiteral("traversal"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"../x.jar"})"));
    expectFail(QStringLiteral("absolute"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"/mods/x.jar"})"));
    expectFail(QStringLiteral("middle-traversal"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/../x.jar"})"));
    expectFail(QStringLiteral("backslash"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/a\\b.jar"})"));
    expectFail(QStringLiteral("colon"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/a:b.jar"})"));
    expectFail(QStringLiteral("reserved"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/CON"})"));
    expectFail(QStringLiteral("outside-mods"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"config/x.jar"})"));
    expectFail(QStringLiteral("urls"), QString::fromUtf8(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/x.jar","urls":["https://example.com/x.jar"]})"));
    expectFail(QStringLiteral("url"), QString::fromUtf8(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/x.jar","url":"https://example.com/x.jar"})"));
    expectFail(QStringLiteral("downloads"), QString::fromUtf8(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/x.jar","downloads":["https://example.com/x.jar"]})"));
    expectFail(QStringLiteral("short-sha1"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/x.jar","sha1":"abc"})"));
    expectFail(QStringLiteral("bad-sha256"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/x.jar","sha256":"zzzz"})"));
    expectFail(QStringLiteral("bad-sha512"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/x.jar","sha512":"0123"})"));
    expectFail(QStringLiteral("hash-number"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/x.jar","sha1":123})"));
    expectFail(QStringLiteral("size-negative"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/x.jar","size":-1})"));
    expectFail(QStringLiteral("size-fraction"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/x.jar","size":1.5})"));
    expectFail(QStringLiteral("size-string"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/x.jar","size":"3"})"));
    expectFail(QStringLiteral("size-too-big"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/x.jar","size":2000000000})"));
    expectFail(QStringLiteral("title-number"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/x.jar","title":5})"));
    expectFail(QStringLiteral("title-nul"), QStringLiteral("{\"platform\":\"modrinth\",\"projectId\":\"P\",\"versionId\":\"V\",\"path\":\"mods/x.jar\",\"title\":\"a\\u0000b\"}"));
    expectFail(QStringLiteral("alt-platform"), QStringLiteral(R"({"platform":"modrinth","projectId":"P","versionId":"V","path":"mods/x.jar","alternatePlatform":"direct"})"));
    expectFail(QStringLiteral("control-in-id"), QStringLiteral("{\"platform\":\"modrinth\",\"projectId\":\"P\\nQ\",\"versionId\":\"V\",\"path\":\"mods/x.jar\"}"));
}

void PackFormatTest::modLineRejectsInvalidRecords()
{
    auto baseFile = [] {
        File file;
        file.path = QStringLiteral("mods/x.jar");
        file.platform = QStringLiteral("modrinth");
        file.projectId = QStringLiteral("P");
        file.versionId = QStringLiteral("V");
        return file;
    };
    {
        File file = baseFile();
        QVERIFY(!modLine(file).isEmpty());
    }
    {
        File file = baseFile();
        file.platform = QStringLiteral("direct");
        QVERIFY(modLine(file).isEmpty());
    }
    {
        File file = baseFile();
        file.platform.clear();
        QVERIFY(modLine(file).isEmpty());
    }
    {
        File file = baseFile();
        file.projectId.clear();
        QVERIFY(modLine(file).isEmpty());
    }
    {
        File file = baseFile();
        file.versionId = QStringLiteral("  ");
        QVERIFY(modLine(file).isEmpty());
    }
    {
        File file = baseFile();
        file.path.clear();
        QVERIFY(modLine(file).isEmpty());
    }
    {
        File file = baseFile();
        file.path = QStringLiteral("config/x.jar");
        QVERIFY(modLine(file).isEmpty());
    }
    {
        File file = baseFile();
        file.path = QStringLiteral("mods/../x.jar");
        QVERIFY(modLine(file).isEmpty());
    }
    {
        File file = baseFile();
        file.sha1 = QStringLiteral("abc");
        QVERIFY(modLine(file).isEmpty());
    }
    {
        File file = baseFile();
        file.sha512 = QString(129, QLatin1Char('a'));
        QVERIFY(modLine(file).isEmpty());
    }
    {
        File file = baseFile();
        file.size = 2000000000;
        QVERIFY(modLine(file).isEmpty());
    }
    {
        File file = baseFile();
        file.alternatePlatform = QStringLiteral("direct");
        QVERIFY(modLine(file).isEmpty());
    }
    {
        File file = baseFile();
        file.title = QString::fromUtf8("a") + QChar(0) + QStringLiteral("b");
        QVERIFY(modLine(file).isEmpty());
    }
}

void PackFormatTest::lqjComponentPlanRoundTrip()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString h = QString(64, QLatin1Char('a'));
    const QString r = QString(64, QLatin1Char('b'));
    const QString plan = QStringLiteral("{\"schema\":1,\"lwjgl\":\"3.3.3\",\"optiFine\":\"HD_U_I6\",\"patches\":[{\"hash\":\"%1\",\"name\":\"missing.jar\",\"enabled\":true,\"bundled\":false}],\"replacement\":{\"hash\":\"%2\",\"name\":\"replacement.jar\",\"enabled\":true}}").arg(h, r);
    auto gameWith = [](const QString &p) {
        return QByteArray("minecraft=1.20.1\nloader=fabric\nloaderVersion=0.15.0\ncomponents=") + p.toUtf8() + "\n";
    };
    const QString root = temp.filePath("pack");
    QVERIFY(makeLqj(root, gameWith(plan)));
    QVERIFY(put(root + "/data/config/a.toml", "toml"));
    Manifest manifest;
    QString error;
    QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
    QCOMPARE(manifest.componentPlan, plan);
    QCOMPARE(manifest.minecraft, QStringLiteral("1.20.1"));
    QCOMPARE(manifest.loader, QStringLiteral("fabric"));
    QCOMPARE(manifest.loaderVersion, QStringLiteral("0.15.0"));
    QCOMPARE(manifest.files.size(), 1);
    QVERIFY(manifest.files.first().componentKind.isEmpty());

    // 带空格的非紧凑声明按固定顺序规范化为紧凑单行。
    const QString spacedRoot = temp.filePath("spaced");
    QVERIFY(makeLqj(spacedRoot, gameWith(QStringLiteral("{\"schema\": 1, \"lwjgl\": \"3.3.3\"}"))));
    Manifest spaced;
    QVERIFY2(parse(spacedRoot, &spaced, &error), qPrintable(error));
    QCOMPARE(spaced.componentPlan, QStringLiteral("{\"schema\":1,\"lwjgl\":\"3.3.3\"}"));

    // 空 components= 等同未声明；旧包没有这一行。
    const QString emptyRoot = temp.filePath("empty-components");
    QVERIFY(makeLqj(emptyRoot, QByteArray("minecraft=1.20.1\nloader=none\nloaderVersion=\ncomponents=\n")));
    Manifest emptyPlan;
    QVERIFY2(parse(emptyRoot, &emptyPlan, &error), qPrintable(error));
    QVERIFY(emptyPlan.componentPlan.isEmpty());
    const QString legacyRoot = temp.filePath("legacy");
    QVERIFY(makeLqj(legacyRoot));
    Manifest legacy;
    QVERIFY2(parse(legacyRoot, &legacy, &error), qPrintable(error));
    QVERIFY(legacy.componentPlan.isEmpty());

    // 合法配置、资源与独立模组：config/optifine、resourcepacks/<包>/optifine 与普通模组都能
    // 随包并导入（旧包没有 components= 也照常读取），不能被当成 OptiFine 二进制或原版核心。
    const QString optiRoot = temp.filePath("optifine-config");
    QVERIFY(makeLqj(optiRoot));
    QVERIFY(put(optiRoot + "/data/config/optifine/options.txt", "of-options"));
    QVERIFY(put(optiRoot + "/data/config/optifine/shaders.properties", "shaders"));
    QVERIFY(put(optiRoot + "/data/resourcepacks/MyPack/optifine/sky/world0.png", "png"));
    QVERIFY(put(optiRoot + "/data/mods/example.jar", "mod-bytes"));
    Manifest opti;
    QVERIFY2(parse(optiRoot, &opti, &error), qPrintable(error));
    QCOMPARE(pathList(opti).join(QStringLiteral("|")),
             QStringLiteral("config/optifine/options.txt|config/optifine/shaders.properties|mods/example.jar|resourcepacks/MyPack/optifine/sky/world0.png"));

    // 包装目录与导出回环：声明只随 game.txt 保存，不新增根说明文件。
    const QString wrapped = temp.filePath("wrapped");
    QVERIFY(makeLqj(wrapped + "/inner", gameWith(plan)));
    Manifest fromWrapper;
    QVERIFY2(parse(wrapped, &fromWrapper, &error), qPrintable(error));
    QCOMPARE(fromWrapper.componentPlan, plan);
    const QString inst = temp.filePath("instance");
    QVERIFY(QDir().mkpath(inst));
    QVERIFY(put(inst + "/config/a.toml", "toml"));
    Manifest out;
    out.name = QStringLiteral("Pack");
    out.version = QStringLiteral("1.0.0");
    out.minecraft = QStringLiteral("1.20.1");
    out.loader = QStringLiteral("fabric");
    out.loaderVersion = QStringLiteral("0.15.0");
    out.componentPlan = plan;
    const QString archive = temp.filePath("plan.7z");
    QVERIFY2(writeLqj(inst, out, {QStringLiteral("config")}, archive, Context{}, &error), qPrintable(error));
    const QString unpacked = temp.filePath("unpacked");
    QVERIFY2(unpack(archive, unpacked, Context{}, &error), qPrintable(error));
    Manifest reparsed;
    QVERIFY2(parse(unpacked, &reparsed, &error), qPrintable(error));
    QCOMPARE(reparsed.componentPlan, plan);
    for (const auto &file : reparsed.files) QVERIFY(file.componentKind.isEmpty());
    QVERIFY(!QFileInfo::exists(unpacked + "/data/.lqj-patches"));
    QVERIFY(!QFileInfo::exists(unpacked + "/components.txt"));
}

void PackFormatTest::lqjBundledPatchAndReservedArea()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QByteArray patchData("PATCH-BYTES");
    const QString h = sha256hex(patchData);
    const QString plan = QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"fix.jar\",\"enabled\":true,\"bundled\":true}]}").arg(h);
    auto gameWith = [](const QString &p) {
        return QByteArray("minecraft=1.20.1\nloader=none\nloaderVersion=\ncomponents=") + p.toUtf8() + "\n";
    };
    const QString root = temp.filePath("pack");
    QVERIFY(makeLqj(root, gameWith(plan)));
    QVERIFY(put(root + "/data/.lqj-patches/" + h + ".jar", patchData));
    QVERIFY(put(root + "/data/config/a.toml", "toml"));
    Manifest manifest;
    QString error;
    QVERIFY2(parse(root, &manifest, &error), qPrintable(error));
    QCOMPARE(manifest.format, QStringLiteral("LQJ"));
    QCOMPARE(manifest.componentPlan, plan);
    QCOMPARE(pathList(manifest).join(QStringLiteral("|")),
             QStringLiteral(".lqj-patches/%1.jar|config/a.toml").arg(h));
    const File *patch = entryAt(manifest, QStringLiteral(".lqj-patches/") + h + ".jar");
    QVERIFY(patch);
    QCOMPARE(patch->componentKind, QStringLiteral("patch"));
    QCOMPARE(patch->source, QStringLiteral("data/.lqj-patches/") + h + ".jar");
    QCOMPARE(patch->sha256, h);
    QCOMPARE(patch->size, qint64(patchData.size()));
    QCOMPARE(patch->required, true);
    QVERIFY(patch->platform.isEmpty());
    QVERIFY(patch->urls.isEmpty());
    QVERIFY(patch->title.isEmpty());
    const File *config = entryAt(manifest, QStringLiteral("config/a.toml"));
    QVERIFY(config);
    QVERIFY(config->componentKind.isEmpty());

    // 包装目录时 source 带包装前缀，安装路径仍是保留区相对路径。
    const QString wrapped = temp.filePath("wrapped");
    QVERIFY(makeLqj(wrapped + "/packdir", gameWith(plan)));
    QVERIFY(put(wrapped + "/packdir/data/.lqj-patches/" + h + ".jar", patchData));
    Manifest fromWrapper;
    QVERIFY2(parse(wrapped, &fromWrapper, &error), qPrintable(error));
    const File *wrappedPatch = entryAt(fromWrapper, QStringLiteral(".lqj-patches/") + h + ".jar");
    QVERIFY(wrappedPatch);
    QCOMPARE(wrappedPatch->source, QStringLiteral("packdir/data/.lqj-patches/") + h + ".jar");
    QCOMPARE(wrappedPatch->componentKind, QStringLiteral("patch"));

    // bundled=true 但 enabled=false 的随包补丁仍按声明归档，并在清单中保留记录。
    const QString disabledPlan = QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"fix.jar\",\"enabled\":false,\"bundled\":true}]}").arg(h);
    const QString disabledRoot = temp.filePath("disabled");
    QVERIFY(makeLqj(disabledRoot, gameWith(disabledPlan)));
    QVERIFY(put(disabledRoot + "/data/.lqj-patches/" + h + ".jar", patchData));
    Manifest disabled;
    QVERIFY2(parse(disabledRoot, &disabled, &error), qPrintable(error));
    QVERIFY(entryAt(disabled, QStringLiteral(".lqj-patches/") + h + ".jar"));

    // 旧包没有组件声明与保留区时行为不变。
    const QString legacyRoot = temp.filePath("legacy");
    QVERIFY(makeLqj(legacyRoot));
    QVERIFY(put(legacyRoot + "/data/config/a.toml", "toml"));
    Manifest legacy;
    QVERIFY2(parse(legacyRoot, &legacy, &error), qPrintable(error));
    QVERIFY(legacy.componentPlan.isEmpty());
    QCOMPARE(pathList(legacy).join(QStringLiteral("|")), QStringLiteral("config/a.toml"));
}

void PackFormatTest::lqjRejectsInvalidComponents()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    int index = 0;
    auto gameWith = [](const QString &p) {
        return QByteArray("minecraft=1.20.1\nloader=none\nloaderVersion=\ncomponents=") + p.toUtf8() + "\n";
    };
    auto expectFail = [&](const QString &label, const QByteArray &game,
                          const std::function<void(const QString &)> &mutate = {}) {
        const QString root = temp.filePath(QStringLiteral("case-%1-%2").arg(++index).arg(label));
        QVERIFY2(makeLqj(root, game), qPrintable(label));
        if (mutate) mutate(root);
        Manifest manifest;
        QString error;
        QVERIFY2(!parse(root, &manifest, &error), qPrintable(label));
        QVERIFY2(!error.isEmpty(), qPrintable(label));
    };
    auto planFail = [&](const QString &label, const QString &plan) {
        expectFail(label, gameWith(plan));
    };
    const QString h = QString(64, QLatin1Char('a'));
    const QString h2 = QString(64, QLatin1Char('b'));
    auto bundled = [&](const QString &hash, const QString &name) {
        return QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"%2\",\"enabled\":true,\"bundled\":true}]}").arg(hash, name);
    };
    auto singlePatch = [&](const QString &fields) {
        return QStringLiteral("{\"schema\":1,\"patches\":[{") + fields + QStringLiteral("}]}");
    };

    planFail(QStringLiteral("bad-json"), QStringLiteral("{\"schema\":1"));
    planFail(QStringLiteral("not-object"), QStringLiteral("[]"));
    planFail(QStringLiteral("unknown-component"), QStringLiteral("{\"schema\":1,\"forge\":\"47.2.0\"}"));
    planFail(QStringLiteral("schema-2"), QStringLiteral("{\"schema\":2}"));
    planFail(QStringLiteral("schema-string"), QStringLiteral("{\"schema\":\"1\"}"));
    planFail(QStringLiteral("url-lwjgl"), QStringLiteral("{\"schema\":1,\"lwjgl\":\"https://evil.example/x\"}"));
    planFail(QStringLiteral("absolute-lwjgl"), QStringLiteral("{\"schema\":1,\"lwjgl\":\"/etc/passwd\"}"));
    planFail(QStringLiteral("java-arg-lwjgl"), QStringLiteral("{\"schema\":1,\"lwjgl\":\"-Xmx1G\"}"));
    planFail(QStringLiteral("command-lwjgl"), QStringLiteral("{\"schema\":1,\"lwjgl\":\"java -jar x\"}"));
    planFail(QStringLiteral("url-optifine"), QStringLiteral("{\"schema\":1,\"optiFine\":\"http://evil/x\"}"));
    planFail(QStringLiteral("absolute-optifine"), QStringLiteral("{\"schema\":1,\"optiFine\":\"/tmp/OptiFine.jar\"}"));
    planFail(QStringLiteral("number-lwjgl"), QStringLiteral("{\"schema\":1,\"lwjgl\":333}"));
    planFail(QStringLiteral("bool-optifine"), QStringLiteral("{\"schema\":1,\"optiFine\":true}"));
    planFail(QStringLiteral("patches-not-array"), QStringLiteral("{\"schema\":1,\"patches\":\"x\"}"));
    planFail(QStringLiteral("patch-not-object"), QStringLiteral("{\"schema\":1,\"patches\":[\"x\"]}"));
    planFail(QStringLiteral("missing-hash"), singlePatch(QStringLiteral("\"name\":\"a.jar\"")));
    planFail(QStringLiteral("bad-hash"), singlePatch(QStringLiteral("\"hash\":\"abc\",\"name\":\"a.jar\"")));
    planFail(QStringLiteral("missing-name"), singlePatch(QStringLiteral("\"hash\":\"") + h + QStringLiteral("\"")));
    planFail(QStringLiteral("traversal-name"), bundled(h, QStringLiteral("../evil.jar")));
    planFail(QStringLiteral("absolute-name"), bundled(h, QStringLiteral("/evil.jar")));
    planFail(QStringLiteral("slash-name"), bundled(h, QStringLiteral("a/evil.jar")));
    planFail(QStringLiteral("url-name"), bundled(h, QStringLiteral("https://evil/x.jar")));
    planFail(QStringLiteral("shell-name"), bundled(h, QStringLiteral("evil;rm.jar")));
    planFail(QStringLiteral("non-jar-name"), bundled(h, QStringLiteral("evil.txt")));
    planFail(QStringLiteral("optifine-bundle"), bundled(h, QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar")));
    planFail(QStringLiteral("probe-bundle"), bundled(h, QStringLiteral("probe.jar")));
    planFail(QStringLiteral("vanilla-bundle"), bundled(h, QStringLiteral("1.20.1.jar")));
    planFail(QStringLiteral("minecraft-bundle"), bundled(h, QStringLiteral("minecraft.jar")));
    planFail(QStringLiteral("enabled-not-bool"), singlePatch(QStringLiteral("\"hash\":\"") + h + QStringLiteral("\",\"name\":\"a.jar\",\"enabled\":\"yes\"")));
    planFail(QStringLiteral("bundled-not-bool"), singlePatch(QStringLiteral("\"hash\":\"") + h + QStringLiteral("\",\"name\":\"a.jar\",\"bundled\":1")));
    planFail(QStringLiteral("duplicate-hash"), QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"a.jar\"},{\"hash\":\"%1\",\"name\":\"b.jar\"}]}").arg(h));
    planFail(QStringLiteral("duplicate-name"), QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"a.jar\"},{\"hash\":\"%2\",\"name\":\"a.jar\"}]}").arg(h, h2));
    planFail(QStringLiteral("duplicate-replacement-name"), QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"a.jar\"}],\"replacement\":{\"hash\":\"%2\",\"name\":\"a.jar\",\"enabled\":true}}").arg(h, h2));
    planFail(QStringLiteral("replacement-bundled"), QStringLiteral("{\"schema\":1,\"replacement\":{\"hash\":\"") + h + QStringLiteral("\",\"name\":\"replacement.jar\",\"enabled\":true,\"bundled\":true}}"));
    planFail(QStringLiteral("replacement-unknown"), QStringLiteral("{\"schema\":1,\"replacement\":{\"hash\":\"") + h + QStringLiteral("\",\"name\":\"replacement.jar\",\"url\":\"https://evil/x\"}}"));
    planFail(QStringLiteral("replacement-bad-name"), QStringLiteral("{\"schema\":1,\"replacement\":{\"hash\":\"") + h + QStringLiteral("\",\"name\":\"../replacement.jar\",\"enabled\":true}}"));
    planFail(QStringLiteral("replacement-bad-hash"), QStringLiteral("{\"schema\":1,\"replacement\":{\"hash\":\"xyz\",\"name\":\"replacement.jar\",\"enabled\":true}}"));
    // 替换 JAR 的 hash 不能出现在补丁里：否则同一份替换 JAR 可借随包补丁或本地补件重复分发。
    planFail(QStringLiteral("patch-replacement-hash-bundled"), QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"patch.jar\",\"enabled\":true,\"bundled\":true}],\"replacement\":{\"hash\":\"%1\",\"name\":\"replacement.jar\",\"enabled\":true}}").arg(h));
    planFail(QStringLiteral("patch-replacement-hash-unbundled"), QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"patch.jar\",\"enabled\":true,\"bundled\":false}],\"replacement\":{\"hash\":\"%1\",\"name\":\"replacement.jar\",\"enabled\":true}}").arg(h));
    planFail(QStringLiteral("newline-plan"), QStringLiteral("{\"schema\":1,\n\"lwjgl\":\"3.3.3\"}"));

    // 保留区与 data/ 过滤：声明不合法、未声明、缺文件、越界、敏感/内部内容都不能绕过。
    const QByteArray patchData("PATCH-BYTES");
    const QString hp = sha256hex(patchData);
    const QString bundledPlan = QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"fix.jar\",\"enabled\":true,\"bundled\":true}]}").arg(hp);
    const QString unbundledPlan = QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"fix.jar\",\"enabled\":true,\"bundled\":false}]}").arg(hp);
    const QString replacementPlan = QStringLiteral("{\"schema\":1,\"replacement\":{\"hash\":\"%1\",\"name\":\"replacement.jar\",\"enabled\":true}}").arg(hp);
    const QByteArray legacyGame("minecraft=1.20.1\nloader=none\nloaderVersion=\n");

    expectFail(QStringLiteral("bundled-missing-file"), gameWith(bundledPlan));
    expectFail(QStringLiteral("undeclared-file"), gameWith(QStringLiteral("{}")), [&](const QString &root) {
        QVERIFY(put(root + "/data/.lqj-patches/" + hp + ".jar", patchData));
    });
    expectFail(QStringLiteral("legacy-undeclared-file"), legacyGame, [&](const QString &root) {
        QVERIFY(put(root + "/data/.lqj-patches/" + hp + ".jar", patchData));
    });
    expectFail(QStringLiteral("unbundled-file"), gameWith(unbundledPlan), [&](const QString &root) {
        QVERIFY(put(root + "/data/.lqj-patches/" + hp + ".jar", patchData));
    });
    expectFail(QStringLiteral("replacement-file"), gameWith(replacementPlan), [&](const QString &root) {
        QVERIFY(put(root + "/data/.lqj-patches/" + hp + ".jar", patchData));
    });
    // 已声明替换 JAR 的 SHA256 不能借普通文件重复分发：相同内容换个文件名放进 data/ 也拒绝。
    expectFail(QStringLiteral("replacement-copy-renamed-jar"), gameWith(replacementPlan), [&](const QString &root) {
        QVERIFY(put(root + "/data/mods/renamed-replacement.jar", patchData));
    });
    expectFail(QStringLiteral("replacement-copy-other-suffix"), gameWith(replacementPlan), [&](const QString &root) {
        QVERIFY(put(root + "/data/config/renamed.bin", patchData));
    });
    expectFail(QStringLiteral("hash-mismatch"), gameWith(bundledPlan), [&](const QString &root) {
        QVERIFY(put(root + "/data/.lqj-patches/" + hp + ".jar", "OTHER-BYTES"));
    });
    expectFail(QStringLiteral("non-jar-file"), gameWith(bundledPlan), [&](const QString &root) {
        QVERIFY(put(root + "/data/.lqj-patches/readme.txt", "x"));
    });
    expectFail(QStringLiteral("uppercase-name"), gameWith(bundledPlan), [&](const QString &root) {
        QVERIFY(put(root + "/data/.lqj-patches/" + hp.toUpper() + ".jar", patchData));
    });
    expectFail(QStringLiteral("nested-dir"), gameWith(bundledPlan), [&](const QString &root) {
        QVERIFY(put(root + "/data/.lqj-patches/sub/" + hp + ".jar", patchData));
    });
    expectFail(QStringLiteral("reserved-uppercase-dir"), gameWith(bundledPlan), [&](const QString &root) {
        QVERIFY(put(root + "/data/.LQJ-PATCHES/" + hp + ".jar", patchData));
    });
    expectFail(QStringLiteral("nested-launcher"), gameWith(QStringLiteral("{}")), [&](const QString &root) {
        QVERIFY(put(root + "/data/config/.launcher/pack.json", "x"));
    });
    expectFail(QStringLiteral("nested-logs"), gameWith(QStringLiteral("{}")), [&](const QString &root) {
        QVERIFY(put(root + "/data/config/debug.log", "x"));
    });
    expectFail(QStringLiteral("logs-dir"), gameWith(QStringLiteral("{}")), [&](const QString &root) {
        QVERIFY(put(root + "/data/logs/latest.log", "x"));
    });
    expectFail(QStringLiteral("credentials"), gameWith(QStringLiteral("{}")), [&](const QString &root) {
        QVERIFY(put(root + "/data/accounts.json", "{}"));
    });
    expectFail(QStringLiteral("optifine-jar"), gameWith(QStringLiteral("{}")), [&](const QString &root) {
        QVERIFY(put(root + "/data/mods/OptiFine-1.20.1_HD_U_I6.jar", "x"));
    });
    expectFail(QStringLiteral("optifine-disabled"), gameWith(QStringLiteral("{}")), [&](const QString &root) {
        QVERIFY(put(root + "/data/mods/OptiFine-1.20.1_HD_U_I6.jar.disabled", "x"));
    });
    expectFail(QStringLiteral("optifine-config-jar"), gameWith(QStringLiteral("{}")), [&](const QString &root) {
        QVERIFY(put(root + "/data/config/optifine/OptiFine_1.20.1_HD_U_I6.jar", "x"));
    });
    expectFail(QStringLiteral("vanilla-root-jar"), gameWith(QStringLiteral("{}")), [&](const QString &root) {
        QVERIFY(put(root + "/data/minecraft.jar", "x"));
    });
    expectFail(QStringLiteral("vanilla-version-jar"), gameWith(QStringLiteral("{}")), [&](const QString &root) {
        QVERIFY(put(root + "/data/1.20.1.jar", "x"));
    });
    expectFail(QStringLiteral("vanilla-version-client-jar"), gameWith(QStringLiteral("{}")), [&](const QString &root) {
        QVERIFY(put(root + "/data/1.20.1-client.jar", "x"));
    });
    expectFail(QStringLiteral("vanilla-minecraft-version-jar"), gameWith(QStringLiteral("{}")), [&](const QString &root) {
        QVERIFY(put(root + "/data/mods/minecraft-1.20.1.jar", "x"));
    });
    expectFail(QStringLiteral("vanilla-disabled-jar"), gameWith(QStringLiteral("{}")), [&](const QString &root) {
        QVERIFY(put(root + "/data/client.jar.disabled", "x"));
    });
    expectFail(QStringLiteral("vanilla-core"), gameWith(QStringLiteral("{}")), [&](const QString &root) {
        QVERIFY(put(root + "/data/versions/1.20.1/1.20.1.jar", "x"));
    });
    expectFail(QStringLiteral("nested-reserved"), gameWith(QStringLiteral("{}")), [&](const QString &root) {
        QVERIFY(put(root + "/data/config/.lqj-patches/x.jar", "x"));
    });
#if !defined(Q_OS_WIN)
    expectFail(QStringLiteral("symlink-patch"), gameWith(bundledPlan), [&](const QString &root) {
        const QString outside = QFileInfo(root).absolutePath() + "/outside-patch-" + QFileInfo(root).fileName() + ".jar";
        QVERIFY(put(outside, patchData));
        QVERIFY(QDir().mkpath(root + "/data/.lqj-patches"));
        QVERIFY(QFile::link(outside, root + "/data/.lqj-patches/" + hp + ".jar"));
    });
#endif
}
QTEST_GUILESS_MAIN(PackFormatTest)
#include "tst_packformat.moc"
