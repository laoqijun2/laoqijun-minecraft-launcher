#include "neoforgemeta.h"
#include "forgemeta.h"
#include "forgeinstall.h"
#include "neoforgeinstall.h"
#include "download.h"
#include "install.h"
#include "loader.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QMutex>
#include <QMutexLocker>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>
#include <zlib.h>

namespace {

QByteArray digest(const QByteArray &data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex();
}

void writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("测试文件写入失败");
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

void put32(QByteArray &out, quint32 value)
{
    out.append(char(value & 0xff));
    out.append(char((value >> 8) & 0xff));
    out.append(char((value >> 16) & 0xff));
    out.append(char((value >> 24) & 0xff));
}

void put16(QByteArray &out, quint16 value)
{
    out.append(char(value & 0xff));
    out.append(char((value >> 8) & 0xff));
}

// 最小 stored zip：用于在测试里构造带 install_profile.json / version.json 的
// 假 NeoForge 安装器，不需要真实安装器或网络。
QByteArray storedZip(const QVector<QPair<QByteArray, QByteArray>> &entries)
{
    struct Record {
        QByteArray name;
        quint32 crc;
        quint32 size;
        quint32 offset;
    };
    QVector<Record> records;
    QByteArray out;
    for (const auto &entry : entries) {
        Record record;
        record.name = entry.first;
        record.size = quint32(entry.second.size());
        record.crc = quint32(crc32(0, reinterpret_cast<const Bytef *>(entry.second.constData()),
                                  uInt(entry.second.size())));
        record.offset = quint32(out.size());
        put32(out, 0x04034b50);
        put16(out, 20);
        put16(out, 0);
        put16(out, 0);
        put16(out, 0);
        put16(out, 0);
        put32(out, record.crc);
        put32(out, record.size);
        put32(out, record.size);
        put16(out, quint16(record.name.size()));
        put16(out, 0);
        out.append(record.name);
        out.append(entry.second);
        records.append(record);
    }
    const quint32 centralOffset = quint32(out.size());
    for (const auto &record : records) {
        put32(out, 0x02014b50);
        put16(out, 20);
        put16(out, 20);
        put16(out, 0);
        put16(out, 0);
        put16(out, 0);
        put16(out, 0);
        put32(out, record.crc);
        put32(out, record.size);
        put32(out, record.size);
        put16(out, quint16(record.name.size()));
        put16(out, 0);
        put16(out, 0);
        put16(out, 0);
        put16(out, 0);
        put32(out, 0);
        put32(out, record.offset);
        out.append(record.name);
    }
    const quint32 centralSize = quint32(out.size()) - centralOffset;
    put32(out, 0x06054b50);
    put16(out, 0);
    put16(out, 0);
    put16(out, quint16(records.size()));
    put16(out, quint16(records.size()));
    put32(out, centralSize);
    put32(out, centralOffset);
    put16(out, 0);
    return out;
}

QByteArray metadataXml(const QStringList &versions)
{
    QString xml = QStringLiteral("<metadata><groupId>net.neoforged</groupId>"
                                 "<artifactId>forge</artifactId><versioning><versions>");
    for (const auto &version : versions)
        xml += QStringLiteral("<version>") + version + QStringLiteral("</version>");
    xml += QStringLiteral("</versions></versioning></metadata>");
    return xml.toUtf8();
}

struct FakeNet {
    QHash<QString, QByteArray> bodies;
    mutable QStringList catalogUrls;
    mutable QStringList downloadUrls;
    mutable QSet<QString> missing;
    mutable QMutex mutex;

    CatalogFetch catalogFetch() const
    {
        return [this](const QUrl &url, QByteArray *body, QString *error) {
            QMutexLocker lock(&mutex);
            catalogUrls << url.toString();
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
    }

    DownloadFetch downloadFetch() const
    {
        return [this](const QUrl &url, const DownloadResume &resume, DownloadResponse *response,
                      QString *error) {
            QMutexLocker lock(&mutex);
            const auto key = url.toString();
            downloadUrls << key;
            if (!bodies.contains(key)) {
                *error = QStringLiteral("HTTP 404：%1").arg(key);
                return false;
            }
            const auto content = bodies.value(key);
            if (resume.offset > 0) {
                if (resume.offset >= content.size()) {
                    *error = QStringLiteral("HTTP 416");
                    return false;
                }
                response->body = content.mid(resume.offset);
                response->partial = true;
            } else {
                response->body = content;
                response->partial = false;
            }
            response->totalSize = content.size();
            return true;
        };
    }

    void put(const QUrl &url, const QByteArray &body) { bodies.insert(url.toString(), body); }
    void put(const QString &url, const QByteArray &body) { bodies.insert(url, body); }
};

const QString bmclMaven = QStringLiteral("https://bmclapi2.bangbang93.com/maven");

QUrl bmcl(const QUrl &official)
{
    const auto host = official.host();
    const auto path = official.path(QUrl::FullyEncoded);
    if (host == QStringLiteral("maven.neoforged.net")) {
        const auto releases = QStringLiteral("/releases/");
        Q_ASSERT(path.startsWith(releases));
        return QUrl(bmclMaven + path.mid(releases.size() - 1));
    }
    if (host == QStringLiteral("libraries.minecraft.net")) return QUrl(bmclMaven + path);
    return official;
}

ForgeBuild neoBuild(const QString &gameVersion = QStringLiteral("1.20.1"),
                    const QString &build = QStringLiteral("47.1.106"),
                    const QString &sha1 = QString())
{
    ForgeBuild result;
    result.kind = LoaderKind::NeoForge;
    result.gameVersion = gameVersion;
    result.build = build;
    result.mavenVersion = neoforgeMavenVersion(gameVersion, build);
    result.fullId = gameVersion == QStringLiteral("1.20.1")
        ? QStringLiteral("1.20.1-forge-") + build
        : QStringLiteral("neoforge-") + build;
    result.installerUrl = neoforgeInstallerUrl(gameVersion, result.mavenVersion);
    result.installerSha1 = sha1;
    result.requiredJavaMajor = 17;
    result.modernInstaller = true;
    return result;
}

struct InstallerLib {
    QString name;
    QString path;
    QUrl officialUrl;
    QByteArray body;
};

struct InstallerJar {
    QByteArray bytes;
    QVector<InstallerLib> libraries;
    QJsonObject installProfile;
    QJsonObject versionJson;
    QByteArray signature;  // 假签名（只在测试注入验证器时使用）
};

QJsonObject artifactObject(const InstallerLib &lib)
{
    return QJsonObject{{QStringLiteral("path"), lib.path},
                       {QStringLiteral("url"), lib.officialUrl.toString()},
                       {QStringLiteral("sha1"), QString::fromLatin1(digest(lib.body))},
                       {QStringLiteral("size"), lib.body.size()}};
}

QJsonArray libraryArray(const QVector<InstallerLib> &libraries)
{
    QJsonArray array;
    for (const auto &lib : libraries)
        array.append(QJsonObject{{QStringLiteral("name"), lib.name},
                                 {QStringLiteral("downloads"),
                                  QJsonObject{{QStringLiteral("artifact"), artifactObject(lib)}}}});
    return array;
}

InstallerJar makeInstallerJar(const ForgeBuild &build, bool rightPairing = true)
{
    InstallerJar jar;
    InstallerLib loaderLib;
    loaderLib.name = QStringLiteral("net.neoforged.fancymodloader:loader:47.2.2");
    loaderLib.path = QStringLiteral("net/neoforged/fancymodloader/loader/47.2.2/loader-47.2.2.jar");
    loaderLib.officialUrl = QUrl(QStringLiteral(
        "https://maven.neoforged.net/releases/net/neoforged/fancymodloader/loader/47.2.2/"
        "loader-47.2.2.jar"));
    loaderLib.body = QByteArray("fancymodloader loader jar");
    InstallerLib mcLib;
    mcLib.name = QStringLiteral("com.example:neoforge-dep:1.0");
    mcLib.path = QStringLiteral("com/example/neoforge-dep/1.0/neoforge-dep-1.0.jar");
    mcLib.officialUrl = QUrl(QStringLiteral(
        "https://libraries.minecraft.net/com/example/neoforge-dep/1.0/neoforge-dep-1.0.jar"));
    mcLib.body = QByteArray("neoforge dependency jar");
    jar.libraries = {loaderLib, mcLib};

    const auto profileMinecraft = rightPairing ? build.gameVersion : QStringLiteral("1.20.4");
    const auto profileVersion = rightPairing ? build.fullId : QStringLiteral("1.20.1-forge-47.1.1");
    jar.installProfile = QJsonObject{
        {QStringLiteral("spec"), 1},
        {QStringLiteral("profile"), build.kind == LoaderKind::NeoForge
             ? (build.gameVersion == QStringLiteral("1.20.1") ? QStringLiteral("forge")
                                                              : QStringLiteral("NeoForge"))
             : QStringLiteral("forge")},
        {QStringLiteral("version"), profileVersion},
        {QStringLiteral("minecraft"), profileMinecraft},
        {QStringLiteral("json"), QStringLiteral("/version.json")},
        {QStringLiteral("libraries"), libraryArray(jar.libraries)},
        {QStringLiteral("processors"), QJsonArray{}}};
    jar.versionJson = QJsonObject{
        {QStringLiteral("id"), profileVersion},
        {QStringLiteral("inheritsFrom"), build.gameVersion},
        {QStringLiteral("type"), QStringLiteral("release")},
        {QStringLiteral("mainClass"), QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher")},
        {QStringLiteral("arguments"),
         QJsonObject{{QStringLiteral("game"),
                      QJsonArray{QStringLiteral("--launchTarget"), QStringLiteral("forgeclient")}},
                     {QStringLiteral("jvm"), QJsonArray{}}}},
        {QStringLiteral("libraries"), libraryArray(jar.libraries)}};
    jar.signature = QByteArray("-----BEGIN PGP SIGNATURE-----\n\nfake\n"
                               "-----END PGP SIGNATURE-----\n");
    jar.bytes = storedZip({{QByteArray("install_profile.json"),
                            QJsonDocument(jar.installProfile).toJson()},
                           {QByteArray("version.json"),
                            QJsonDocument(jar.versionJson).toJson()}});
    return jar;
}

struct FakeInstaller {
    QString java;
    QString jar;
    QString staging;
    QStringList arguments;
    QStringList extraArguments;
    int calls = 0;
    int exitCode = 0;
    bool started = true;
    bool writeProfile = true;
    QByteArray output = "NeoForge installer finished";
    QJsonObject versionJson;
    QStringList sawLibraries;  // 运行安装器时暂存目录里已存在的声明库
    QStringList expectedLibraries;

    ForgeInstallerRunner runner()
    {
        return [this](const QString &javaExecutable, const QString &installerJar,
                      const QString &stagingDirectory, const QStringList &extra,
                      const std::function<void(const QString &)> &phase) -> ForgeInstallerRun {
            ++calls;
            java = javaExecutable;
            jar = installerJar;
            staging = stagingDirectory;
            extraArguments = extra;
            if (phase) phase(QStringLiteral("正在运行官方安装器…"));
            ForgeInstallerRun run;
            run.arguments = QStringList{QStringLiteral("--installClient"), stagingDirectory} + extra;
            arguments = run.arguments;
            sawLibraries.clear();
            for (const auto &path : expectedLibraries) {
                if (QFileInfo::exists(QDir(stagingDirectory).filePath(QStringLiteral("libraries/")
                                                                      + path)))
                    sawLibraries << path;
            }
            if (writeProfile && !versionJson.isEmpty()) {
                const auto id = versionJson.value(QStringLiteral("id")).toString();
                writeFile(QDir(stagingDirectory).filePath(QStringLiteral("versions/") + id
                                                         + QLatin1Char('/') + id
                                                         + QStringLiteral(".json")),
                          QJsonDocument(versionJson).toJson(QJsonDocument::Indented));
            }
            run.output = output;
            run.exitCode = exitCode;
            run.started = started;
            return run;
        };
    }
};

// 原版 1.20.1 + 一个已经可用的 Forge 实例，用来验证 NeoForge 安装失败/成功都不动它。
struct GameRoot {
    QTemporaryDir temp;
    QString root;
    QString forgeProfile;
    QByteArray forgeProfileBody;

    explicit GameRoot(bool withForgeInstance = true)
    {
        root = temp.filePath("game");
        writeFile(QDir(root).filePath(QStringLiteral("versions/1.20.1/1.20.1.json")),
                  QByteArray(R"({"id":"1.20.1","type":"release"})"));
        writeFile(QDir(root).filePath(QStringLiteral("versions/1.20.1/1.20.1.jar")),
                  QByteArray("vanilla client jar"));
        if (withForgeInstance) {
            forgeProfile = QStringLiteral("1.20.1-forge-47.4.32");
            forgeProfileBody = QByteArray(R"({"id":"1.20.1-forge-47.4.32","inheritsFrom":"1.20.1",)"
                                          R"("mainClass":"cpw.mods.bootstraplauncher.BootstrapLauncher",)"
                                          R"("arguments":{"game":[],"jvm":[]},"libraries":[]})");
            writeFile(QDir(root).filePath(QStringLiteral("versions/") + forgeProfile
                                          + QLatin1Char('/') + forgeProfile
                                          + QStringLiteral(".json")),
                      forgeProfileBody);
            writeFile(QDir(root).filePath(QStringLiteral("libraries/net/minecraftforge/forge/"
                                                         "1.20.1-47.4.32/forge-1.20.1-47.4.32-client.jar")),
                      QByteArray("forge patched client jar"));
            writeFile(QDir(root).filePath(QStringLiteral("instances/forge-product/saves/world/level.dat")),
                      QByteArray("forge world"));
        }
    }

    void expectForgeUntouched() const
    {
        if (forgeProfile.isEmpty()) return;
        QCOMPARE(readFile(QDir(root).filePath(QStringLiteral("versions/") + forgeProfile
                                              + QLatin1Char('/') + forgeProfile
                                              + QStringLiteral(".json"))),
                 forgeProfileBody);
        QCOMPARE(readFile(QDir(root).filePath(QStringLiteral("instances/forge-product/saves/world/"
                                                             "level.dat"))),
                 QByteArray("forge world"));
        QVERIFY(QFileInfo::exists(QDir(root).filePath(
            QStringLiteral("libraries/net/minecraftforge/forge/1.20.1-47.4.32/"
                           "forge-1.20.1-47.4.32-client.jar"))));
    }
};

struct Harness {
    GameRoot game;
    QTemporaryDir cache;
    FakeNet net;
    InstallerJar jar;
    ForgeBuild build;
    FakeInstaller installer;

    // 安装器与声明库都可从 BMCLAPI 镜像取得；.sha1 仍只在官方源。
    explicit Harness(bool signatureOnly = false)
    {
        build = neoBuild();
        jar = makeInstallerJar(build);
        net.put(build.installerUrl, jar.bytes);
        net.put(bmcl(build.installerUrl), jar.bytes);
        if (!signatureOnly)
            net.put(neoforgeInstallerSha1Url(build.gameVersion, build.mavenVersion),
                    digest(jar.bytes) + "\n");
        net.put(neoforgeInstallerSignatureUrl(build.installerUrl), jar.signature);
        net.put(bmcl(neoforgeInstallerSignatureUrl(build.installerUrl)), jar.signature);
        for (const auto &lib : jar.libraries) {
            net.put(lib.officialUrl, lib.body);
            net.put(bmcl(lib.officialUrl), lib.body);
        }
        installer.versionJson = jar.versionJson;
        for (const auto &lib : jar.libraries) installer.expectedLibraries << lib.path;
    }

    ForgeInstallSetup setup()
    {
        ForgeInstallSetup setup;
        setup.gameRoot = game.root;
        setup.cacheDirectory = cache.path();
        setup.javaExecutable = QStringLiteral("/opt/java17/bin/java");
        setup.javaMajor = 17;
        setup.download = net.downloadFetch();
        setup.source = DownloadSourcePolicy::automatic(DownloadSource::BmclApi);
        setup.runInstaller = installer.runner();
        setup.verifyInstallerSignature =
            [this](const QString &installerPath, const QString &signature,
                   const QString &publicKey, QString *error) {
                Q_UNUSED(installerPath);
                Q_UNUSED(publicKey);
                ++signatureChecks;
                lastSignature = signature.toUtf8();
                if (signatureRejects) {
                    if (error) *error = QStringLiteral("模拟签名无效");
                    return false;
                }
                return signature == QString::fromUtf8(jar.signature);
            };
        return setup;
    }

    int signatureChecks = 0;
    QByteArray lastSignature;
    bool signatureRejects = false;
};

} // namespace

class TestNeoForge : public QObject {
    Q_OBJECT

private slots:
    void init()
    {
        qunsetenv("LAUNCHER_SOURCE");
    }

    // 按 NeoForge 官方 Maven 的版本规则配对：1.20.1 用 forge 制品的 47.1.x；
    // 1.20.2 起用 neoforge 制品，版本号前两段对应 MC 次版本与补丁版本。
    void metadataPairsGameVersions()
    {
        const auto xml = metadataXml({
            QStringLiteral("1.20.1-47.1.5"),
            QStringLiteral("1.20.1-47.1.105"),
            QStringLiteral("1.20.1-47.1.106"),
            QStringLiteral("1.20.1-47.4.32"),
            QStringLiteral("20.2.59-beta"),
            QStringLiteral("20.4.249"),
            QStringLiteral("20.4.250-beta"),
            QStringLiteral("21.1.1"),
            QStringLiteral("21.1.209"),
            QStringLiteral("21.1.214-beta"),
            QStringLiteral("21.10.5"),
            QStringLiteral("26.1.2.88"),
            QStringLiteral("26.1.0.5-beta"),
        });
        ForgeCatalog catalog;
        QString error;
        QVERIFY2(parseNeoForgeMavenMetadata(xml, QStringLiteral("1.20.1"), &catalog, &error),
                 qPrintable(error));
        QCOMPARE(catalog.kind, LoaderKind::NeoForge);
        QCOMPARE(catalog.builds.size(), 3);
        QCOMPARE(catalog.builds.first().build, QStringLiteral("47.1.106"));
        QCOMPARE(catalog.builds.first().mavenVersion, QStringLiteral("1.20.1-47.1.106"));
        QCOMPARE(catalog.builds.first().fullId, QStringLiteral("1.20.1-forge-47.1.106"));
        QCOMPARE(catalog.recommendedBuild, QStringLiteral("47.1.106"));
        QCOMPARE(catalog.builds.first().installerUrl.host(), QStringLiteral("maven.neoforged.net"));
        QVERIFY(catalog.builds.first().installerUrl.toString().contains(
            QStringLiteral("/net/neoforged/forge/1.20.1-47.1.106/")));
        QCOMPARE(catalog.builds.first().requiredJavaMajor, 17);

        ForgeCatalog modern;
        QVERIFY2(parseNeoForgeMavenMetadata(xml, QStringLiteral("1.21.1"), &modern, &error),
                 qPrintable(error));
        QCOMPARE(modern.builds.size(), 3);
        QCOMPARE(modern.builds.first().build, QStringLiteral("21.1.214-beta"));
        QVERIFY(modern.builds.first().latest);
        QVERIFY(!modern.builds.first().recommended);
        QCOMPARE(modern.recommendedBuild, QStringLiteral("21.1.209"));
        const auto *stable = modern.build(QStringLiteral("21.1.209"));
        QVERIFY(stable);
        QVERIFY(stable->recommended);
        QCOMPARE(stable->fullId, QStringLiteral("neoforge-21.1.209"));
        QCOMPARE(stable->installerUrl.toString(), QStringLiteral(
            "https://maven.neoforged.net/releases/net/neoforged/neoforge/21.1.209/"
            "neoforge-21.1.209-installer.jar"));
        QCOMPARE(stable->requiredJavaMajor, 21);

        // 1.21.10 不能被 21.1.x 前缀误匹配。
        ForgeCatalog ten;
        QVERIFY(parseNeoForgeMavenMetadata(xml, QStringLiteral("1.21.10"), &ten, &error));
        QCOMPARE(ten.builds.size(), 1);
        QCOMPARE(ten.builds.first().build, QStringLiteral("21.10.5"));

        // 只有测试版时如实说明，不伪造推荐稳定版。
        ForgeCatalog betaOnly;
        QVERIFY(parseNeoForgeMavenMetadata(xml, QStringLiteral("1.20.2"), &betaOnly, &error));
        QCOMPARE(betaOnly.builds.size(), 1);
        QVERIFY(betaOnly.recommendedBuild.isEmpty());
        QCOMPARE(betaOnly.builds.first().build, QStringLiteral("20.2.59-beta"));
        QVERIFY(betaOnly.builds.first().latest);

        // 26.x 的新版本号规则：第三段为 0 的 26.1.0.5-beta 属于 MC 26.1，
        // 26.1.2.88 属于 MC 26.1.2，不能只按前两段互相混入。
        ForgeCatalog future;
        QVERIFY(parseNeoForgeMavenMetadata(xml, QStringLiteral("26.1.2"), &future, &error));
        QCOMPARE(future.builds.size(), 1);
        QCOMPARE(future.builds.first().build, QStringLiteral("26.1.2.88"));
        QCOMPARE(future.builds.first().requiredJavaMajor, 0);
        ForgeCatalog futureMinor;
        QVERIFY(parseNeoForgeMavenMetadata(xml, QStringLiteral("26.1"), &futureMinor, &error));
        QCOMPARE(futureMinor.builds.size(), 1);
        QCOMPARE(futureMinor.builds.first().build, QStringLiteral("26.1.0.5-beta"));
        QVERIFY(!futureMinor.builds.first().recommended);

        // 没有对应发布线：说明原因，不给出空列表冒充成功。
        for (const auto &unsupported : {QStringLiteral("1.19.4"), QStringLiteral("1.20"),
                                        QStringLiteral("1.20.0"), QStringLiteral("24w14potato")}) {
            ForgeCatalog none;
            QVERIFY(!parseNeoForgeMavenMetadata(xml, unsupported, &none, &error));
            QVERIFY2(error.contains(QStringLiteral("没有适用于 Minecraft")), qPrintable(error));
            QVERIFY(none.builds.isEmpty());
        }
    }

    void mavenVersionPairingAndMismatch()
    {
        QString error;
        QCOMPARE(neoforgeMavenVersion(QStringLiteral("1.20.1"), QStringLiteral("47.1.106"), &error),
                 QStringLiteral("1.20.1-47.1.106"));
        QCOMPARE(neoforgeMavenVersion(QStringLiteral("1.20.1"),
                                      QStringLiteral("1.20.1-47.1.106"), &error),
                 QStringLiteral("1.20.1-47.1.106"));
        QCOMPARE(neoforgeMavenVersion(QStringLiteral("1.20.1"),
                                      QStringLiteral("1.20.1-forge-47.1.106"), &error),
                 QStringLiteral("1.20.1-47.1.106"));
        QCOMPARE(neoforgeMavenVersion(QStringLiteral("1.21.1"), QStringLiteral("21.1.209"), &error),
                 QStringLiteral("21.1.209"));
        QCOMPARE(neoforgeMavenVersion(QStringLiteral("1.21.1"),
                                      QStringLiteral("neoforge-21.1.209"), &error),
                 QStringLiteral("21.1.209"));
        QVERIFY(error.isEmpty());

        // 配错游戏版本、拿 Forge 的 47.4.x 或 Forge 风格版本号都拒绝。
        QVERIFY(neoforgeMavenVersion(QStringLiteral("1.20.1"), QStringLiteral("47.4.32"), &error)
                    .isEmpty());
        QVERIFY(error.contains(QStringLiteral("47.1.x")));
        QVERIFY(neoforgeMavenVersion(QStringLiteral("1.21.1"), QStringLiteral("21.0.167"), &error)
                    .isEmpty());
        QVERIFY(error.contains(QStringLiteral("21.0")));
        QVERIFY(neoforgeMavenVersion(QStringLiteral("1.21.1"),
                                     QStringLiteral("1.21.1-47.4.32"), &error)
                    .isEmpty());
        QVERIFY(error.contains(QStringLiteral("1.21.1")));
        QVERIFY(neoforgeMavenVersion(QStringLiteral("1.20.1"),
                                     QStringLiteral("1.20.4-20.4.249"), &error)
                    .isEmpty());
        QVERIFY(error.contains(QStringLiteral("1.20.4")));
        QVERIFY(neoforgeMavenVersion(QStringLiteral("1.20.1"), QStringLiteral("../evil"), &error)
                    .isEmpty());
        QVERIFY(neoforgeMavenVersion(QStringLiteral("1.20.1"), QString(), &error).isEmpty());
        QVERIFY(neoforgeMavenVersion(QStringLiteral("1.19.4"), QStringLiteral("19.4.1"), &error)
                    .isEmpty());
        QVERIFY(error.contains(QStringLiteral("没有适用于 Minecraft 1.19.4")));
    }

    void installerUrlsAreOfficialAndPaired()
    {
        const auto legacy = neoforgeInstallerUrl(QStringLiteral("1.20.1"),
                                                 QStringLiteral("1.20.1-47.1.106"));
        QCOMPARE(legacy.toString(), QStringLiteral(
            "https://maven.neoforged.net/releases/net/neoforged/forge/1.20.1-47.1.106/"
            "forge-1.20.1-47.1.106-installer.jar"));
        QVERIFY(neoforgeInstallerUrlTrusted(legacy));
        QVERIFY(neoforgeInstallerUrlTrusted(legacy, QStringLiteral("1.20.1")));
        QVERIFY(!neoforgeInstallerUrlTrusted(legacy, QStringLiteral("1.20.4")));
        QVERIFY(neoforgeInstallerUrlTrusted(
            QUrl(QStringLiteral("https://maven.neoforged.net/releases/net/neoforged/neoforge/"
                                "21.1.209/neoforge-21.1.209-installer.jar")),
            QStringLiteral("1.21.1")));
        QVERIFY(!neoforgeInstallerUrlTrusted(
            QUrl(QStringLiteral("https://maven.neoforged.net/releases/net/neoforged/neoforge/"
                                "20.4.249/neoforge-20.4.249-installer.jar")),
            QStringLiteral("1.21.1")));
        // Forge 官方 Maven、其他主机、非 HTTPS、越界路径、错误产物名都不接受。
        QVERIFY(!neoforgeInstallerUrlTrusted(
            QUrl(QStringLiteral("https://maven.minecraftforge.net/net/minecraftforge/forge/"
                                "1.20.1-47.4.32/forge-1.20.1-47.4.32-installer.jar"))));
        QVERIFY(!neoforgeInstallerUrlTrusted(
            QUrl(QStringLiteral("https://evil.example/releases/net/neoforged/forge/"
                                "1.20.1-47.1.106/forge-1.20.1-47.1.106-installer.jar"))));
        QVERIFY(!neoforgeInstallerUrlTrusted(
            QUrl(QStringLiteral("http://maven.neoforged.net/releases/net/neoforged/forge/"
                                "1.20.1-47.1.106/forge-1.20.1-47.1.106-installer.jar"))));
        QVERIFY(!neoforgeInstallerUrlTrusted(
            QUrl(QStringLiteral("https://maven.neoforged.net/releases/net/neoforged/forge/"
                                "1.20.1-47.1.106/../x.jar"))));
        QVERIFY(!neoforgeInstallerUrlTrusted(
            QUrl(QStringLiteral("https://maven.neoforged.net/releases/net/neoforged/forge/"
                                "1.20.1-47.1.106/neoforge-1.20.1-47.1.106-installer.jar"))));
        QVERIFY(!neoforgeInstallerUrlTrusted(
            QUrl(QStringLiteral("https://maven.neoforged.net/releases/net/neoforged/neoforge/"
                                "1.20.1-47.1.106/neoforge-1.20.1-47.1.106-installer.jar"))));
        QVERIFY(neoforgeInstallerSha1Url(QStringLiteral("1.20.1"),
                                         QStringLiteral("1.20.1-47.1.106"))
                    .toString()
                    .endsWith(QStringLiteral("-installer.jar.sha1")));
        QVERIFY(neoforgeInstallerSignatureUrl(legacy).toString().endsWith(
            QStringLiteral("-installer.jar.asc")));
    }

    void javaHints()
    {
        QCOMPARE(neoforgeJavaMajorHint(QStringLiteral("1.20.1")), 17);
        QCOMPARE(neoforgeJavaMajorHint(QStringLiteral("1.20.4")), 17);
        QCOMPARE(neoforgeJavaMajorHint(QStringLiteral("1.20.6")), 21);
        QCOMPARE(neoforgeJavaMajorHint(QStringLiteral("1.21.1")), 21);
        QCOMPARE(neoforgeJavaMajorHint(QStringLiteral("26.1")), 0);
        QCOMPARE(neoforgeJavaMajorHint(QStringLiteral("24w14potato")), 0);
    }

    // 元数据经来源策略取数：自动模式先问首选来源再换源，锁定模式只问锁定来源；
    // 取数失败时回落到缓存，两者都不可用或没有对应发行版时如实说明。
    void catalogUsesSourcePolicyAndCache()
    {
        QTemporaryDir cache;
        const auto metadataUrl = neoforgeMavenMetadataUrl(QStringLiteral("1.20.1"));
        QCOMPARE(metadataUrl.toString(), QStringLiteral(
            "https://maven.neoforged.net/releases/net/neoforged/forge/maven-metadata.xml"));

        // 自动（首选 BMCLAPI）：通过策略映射到 BMCLAPI，不先请求官方源。
        FakeNet net;
        net.put(bmcl(metadataUrl), metadataXml({QStringLiteral("1.20.1-47.1.106")}));
        bool gated = false;
        QString gateError;
        const auto bmclFetch = policyLoaderFetch(
            net.catalogFetch(),
            DownloadSourcePolicy::automatic(DownloadSource::BmclApi), false, &gated,
            &gateError);
        ForgeCatalog catalog;
        QString error;
        QVERIFY2(loadNeoForgeCatalog(QStringLiteral("1.20.1"), bmclFetch, cache.path(),
                                     &catalog, &error),
                 qPrintable(error));
        QCOMPARE(catalog.builds.size(), 1);
        QCOMPARE(net.catalogUrls.first(), bmcl(metadataUrl).toString());
        QVERIFY(!net.catalogUrls.first().contains(QStringLiteral("maven.neoforged.net")));
        QVERIFY(!gated);
        QVERIFY(QFileInfo::exists(QDir(cache.path()).filePath(
            QStringLiteral("neoforge-forge-maven-metadata.xml"))));

        // 锁定官方源但只有镜像内容：策略拦下并标记 gated，不向 BMCLAPI 发出请求。
        FakeNet onlyMirror;
        onlyMirror.put(bmcl(metadataUrl), metadataXml({QStringLiteral("1.20.1-47.1.106")}));
        bool lockedGated = false;
        QString lockedError;
        const auto officialOnly = policyLoaderFetch(
            onlyMirror.catalogFetch(),
            DownloadSourcePolicy::locked(DownloadSource::Official), false, &lockedGated,
            &lockedError);
        QTemporaryDir lockedCache;
        ForgeCatalog blocked;
        QVERIFY(!loadNeoForgeCatalog(QStringLiteral("1.20.1"), officialOnly,
                                     lockedCache.path(), &blocked, &error));
        QVERIFY(lockedGated);
        // 锁定的官方源可以被请求（它正是锁定来源），但不会越权请求 BMCLAPI。
        QVERIFY(onlyMirror.catalogUrls.contains(metadataUrl.toString()));
        QVERIFY(!onlyMirror.catalogUrls.join(QStringLiteral(" ")).contains(QStringLiteral("bmclapi")));

        // 断网：使用缓存并如实说明。
        FakeNet offline;
        ForgeCatalog cached;
        QVERIFY2(loadNeoForgeCatalog(QStringLiteral("1.20.1"), offline.catalogFetch(),
                                     cache.path(), &cached, &error),
                 qPrintable(error));
        QVERIFY(cached.fromCache);
        QCOMPARE(cached.builds.size(), 1);
        QVERIFY(!cached.notes.isEmpty());

        // 既没有网络也没有缓存：说明缺少什么。
        QTemporaryDir empty;
        ForgeCatalog none;
        QVERIFY(!loadNeoForgeCatalog(QStringLiteral("1.20.1"), offline.catalogFetch(),
                                     empty.path(), &none, &error));
        QVERIFY(error.contains(QStringLiteral("元数据")));

        // 不支持的游戏版本：直接说明没有发行版，不发网络请求。
        FakeNet unused;
        ForgeCatalog unsupported;
        QVERIFY(!loadNeoForgeCatalog(QStringLiteral("1.19.4"), unused.catalogFetch(),
                                     empty.path(), &unsupported, &error));
        QVERIFY(error.contains(QStringLiteral("没有适用于 Minecraft 1.19.4")));
        QVERIFY(unused.catalogUrls.isEmpty());
    }

    // .sha1 只向官方源请求（BMCLAPI 未同步）；取不到时改用官方 .asc 签名，
    // 且只接受 PGP 文本。来源策略决定哪些地址被允许。
    void sha1AndSignatureSources()
    {
        const auto build = neoBuild(QStringLiteral("1.20.1"), QStringLiteral("47.1.106"));
        FakeNet net;
        const auto sha1Url = neoforgeInstallerSha1Url(build.gameVersion, build.mavenVersion);
        net.put(sha1Url, QByteArray("0123456789abcdef0123456789abcdef01234567\n"));
        const auto policy = DownloadSourcePolicy::automatic(DownloadSource::BmclApi);
        bool gated = false;
        QString gateError;
        const auto fetch = policyLoaderFetch(net.catalogFetch(), policy, false, &gated,
                                             &gateError);
        QString sha1;
        QString error;
        QVERIFY2(fetchNeoForgeInstallerSha1(build.installerUrl, fetch, &sha1, &error),
                 qPrintable(error));
        QCOMPARE(sha1, QStringLiteral("0123456789abcdef0123456789abcdef01234567"));
        QVERIFY(net.catalogUrls.contains(sha1Url.toString()));
        QVERIFY(!net.catalogUrls.join(QStringLiteral(" ")).contains(QStringLiteral("bmclapi")));

        FakeNet absent;
        const auto absentFetch = policyLoaderFetch(
            absent.catalogFetch(), policy, false, &gated, &gateError);
        QVERIFY(!fetchNeoForgeInstallerSha1(build.installerUrl, absentFetch, &sha1, &error));
        QVERIFY(error.contains(QStringLiteral("SHA1")));

        FakeNet badUrl;
        QVERIFY(!fetchNeoForgeInstallerSha1(
            QUrl(QStringLiteral("https://evil.example/forge-installer.jar")),
            badUrl.catalogFetch(), &sha1, &error));
        QVERIFY(badUrl.catalogUrls.isEmpty());

        // 签名：BMCLAPI 镜像提供 .asc；内容必须像 PGP 分离签名。
        FakeNet sig;
        const QByteArray armored("-----BEGIN PGP SIGNATURE-----\n\nAAAA\n"
                                 "-----END PGP SIGNATURE-----\n");
        sig.put(bmcl(neoforgeInstallerSignatureUrl(build.installerUrl)), armored);
        const auto sigFetch = policyLoaderFetch(sig.catalogFetch(), policy, false, &gated,
                                                &gateError);
        QByteArray got;
        QVERIFY2(fetchNeoForgeInstallerSignature(build.installerUrl, sigFetch, &got, &error),
                 qPrintable(error));
        QCOMPARE(got, armored);
        QVERIFY(sig.catalogUrls.first().contains(QStringLiteral("bmclapi")));

        FakeNet html;
        html.put(bmcl(neoforgeInstallerSignatureUrl(build.installerUrl)),
                 QByteArray("<html>not a signature</html>"));
        const auto htmlFetch = policyLoaderFetch(html.catalogFetch(), policy, false, &gated,
                                                 &gateError);
        QVERIFY(!fetchNeoForgeInstallerSignature(build.installerUrl, htmlFetch, &got, &error));
        QVERIFY(error.contains(QStringLiteral("签名")));
    }

    // 正式安装：按安装器声明预置并校验依赖库，再以 --offline 运行官方安装器；
    // 只在全部产物核对通过后发布；安装器 jar 缓存复用。
    void seedsLibrariesAndRunsInstallerOffline()
    {
        Harness h;
        auto setup = h.setup();
        ForgeInstallResult result;
        QString error;
        QVERIFY2(installForgeBuild(h.build, setup, &result, &error), qPrintable(error));
        QVERIFY(result.ok);
        QCOMPARE(h.installer.calls, 1);
        QCOMPARE(h.installer.extraArguments, QStringList{QStringLiteral("--offline")});
        QCOMPARE(h.installer.arguments,
                 (QStringList{QStringLiteral("--installClient"), h.installer.staging,
                              QStringLiteral("--offline")}));
        QVERIFY(h.installer.staging.startsWith(h.game.root));
        QVERIFY(h.installer.staging != h.game.root);
        // 运行安装器之前依赖库已经按 BMCLAPI 来源预置并通过校验。
        QCOMPARE(h.installer.sawLibraries, QStringList({h.jar.libraries.at(0).path,
                                                         h.jar.libraries.at(1).path}));
        QCOMPARE(result.seededLibraries, 2);
        QCOMPARE(result.downloadedBmclapi, 3);  // 安装器 + 两个声明库均由 BMCLAPI 取得
        QVERIFY(result.sourceSummary.contains(QStringLiteral("BMCLAPI")));
        QVERIFY(result.notes.join(QStringLiteral("\n")).contains(QStringLiteral("--offline")));
        QVERIFY(result.versionDirectory.endsWith(QStringLiteral("1.20.1-forge-47.1.106")));
        // 版本目录、依赖库已发布；暂存目录已清理；未生成 Forge 目录。
        QVERIFY(QFileInfo::exists(QDir(h.game.root).filePath(
            QStringLiteral("versions/1.20.1-forge-47.1.106/1.20.1-forge-47.1.106.json"))));
        for (const auto &lib : h.jar.libraries)
            QVERIFY(QFileInfo::exists(QDir(h.game.root).filePath(QStringLiteral("libraries/")
                                                                 + lib.path)));
        QVERIFY(!QFileInfo::exists(h.installer.staging));
        QStringList issues;
        QVERIFY2(neoforgeProfileReady(h.game.root, QStringLiteral("1.20.1-forge-47.1.106"),
                                      &issues, &error),
                 qPrintable(issues.join(QStringLiteral("；"))));
        h.game.expectForgeUntouched();
        // 安装器来自 BMCLAPI 映射地址，官方 .sha1 已用于校验。
        QVERIFY(h.net.downloadUrls.contains(bmcl(h.build.installerUrl).toString()));
        QVERIFY(result.installerSha1 == QString::fromLatin1(digest(h.jar.bytes)));
    }

    // 安装器内的配置与所选版本不配对：在写入/运行前拒绝，不退回 Forge。
    void rejectsMismatchedInstallerProfileBeforeRunning()
    {
        Harness h;
        h.jar = makeInstallerJar(h.build, false);
        h.net.put(h.build.installerUrl, h.jar.bytes);
        h.net.put(bmcl(h.build.installerUrl), h.jar.bytes);
        h.net.put(neoforgeInstallerSha1Url(h.build.gameVersion, h.build.mavenVersion),
                  digest(h.jar.bytes) + "\n");
        h.installer.versionJson = h.jar.versionJson;
        auto setup = h.setup();
        ForgeInstallResult result;
        QString error;
        QVERIFY(!installForgeBuild(h.build, setup, &result, &error));
        QCOMPARE(h.installer.calls, 0);
        QVERIFY(error.contains(QStringLiteral("不匹配")) || error.contains(QStringLiteral("1.20.4")));
        QVERIFY(!QFileInfo::exists(QDir(h.game.root).filePath(
            QStringLiteral("versions/1.20.1-forge-47.1.106"))));
        QVERIFY(!QFileInfo::exists(QDir(h.game.root).filePath(
            QStringLiteral("versions/1.20.1-forge-47.1.1"))));
        h.game.expectForgeUntouched();
    }

    // 依赖库内容与安装器声明的 SHA1 不符：不运行安装器，不发布会话。
    void failsWhenSeededLibraryIsCorrupt()
    {
        Harness h;
        const auto firstLib = h.jar.libraries.first();
        // 两个来源都被替换为与安装器声明不同的内容：不会发布成“已校验”。
        h.net.put(firstLib.officialUrl, QByteArray("tampered library content"));
        h.net.put(bmcl(firstLib.officialUrl), QByteArray("tampered library content"));
        auto setup = h.setup();
        ForgeInstallResult result;
        QString error;
        QVERIFY(!installForgeBuild(h.build, setup, &result, &error));
        QCOMPARE(h.installer.calls, 0);
        QVERIFY(error.contains(QStringLiteral("依赖库")));
        QVERIFY(!QFileInfo::exists(QDir(h.game.root).filePath(
            QStringLiteral("versions/1.20.1-forge-47.1.106"))));
        h.game.expectForgeUntouched();
    }

    // 安装器失败/被中断：不发布，旧 Forge 实例与原版保持原样；重试成功后发布。
    void installerFailureAndRetryPreserveOtherInstances()
    {
        Harness h;
        const auto vanillaJson = QDir(h.game.root).filePath(
            QStringLiteral("versions/1.20.1/1.20.1.json"));
        const auto before = readFile(vanillaJson);
        h.installer.exitCode = 1;
        h.installer.writeProfile = false;
        h.installer.output = "There was an error during installation";
        auto setup = h.setup();
        ForgeInstallResult result;
        QString error;
        QVERIFY(!installForgeBuild(h.build, setup, &result, &error));
        QCOMPARE(h.installer.calls, 1);
        QVERIFY(error.contains(QStringLiteral("NeoForge 安装器失败")));
        QVERIFY(error.contains(QStringLiteral("There was an error")));
        QVERIFY(!QFileInfo::exists(QDir(h.game.root).filePath(
            QStringLiteral("versions/1.20.1-forge-47.1.106"))));
        QCOMPARE(readFile(vanillaJson), before);
        h.game.expectForgeUntouched();
        QStringList issues;
        QVERIFY(!neoforgeProfileReady(h.game.root, QStringLiteral("1.20.1-forge-47.1.106"),
                                      &issues, &error));

        // 中断（进程未启动）也是失败。
        h.installer.started = false;
        h.installer.exitCode = -1;
        QVERIFY(!installForgeBuild(h.build, setup, &result, &error));
        QCOMPARE(h.installer.calls, 2);
        QVERIFY(error.contains(QStringLiteral("无法启动")));

        // 重试：复用已缓存的安装器，重新运行安装器并发布。
        h.installer.started = true;
        h.installer.exitCode = 0;
        h.installer.writeProfile = true;
        const int installerDownloadsBefore =
            h.net.downloadUrls.count(h.build.installerUrl.toString())
            + h.net.downloadUrls.count(bmcl(h.build.installerUrl).toString());
        QVERIFY2(installForgeBuild(h.build, setup, &result, &error), qPrintable(error));
        QCOMPARE(h.installer.calls, 3);
        const int installerDownloadsAfter =
            h.net.downloadUrls.count(h.build.installerUrl.toString())
            + h.net.downloadUrls.count(bmcl(h.build.installerUrl).toString());
        QCOMPARE(installerDownloadsAfter, installerDownloadsBefore);
        QVERIFY(QFileInfo::exists(QDir(h.game.root).filePath(
            QStringLiteral("versions/1.20.1-forge-47.1.106/1.20.1-forge-47.1.106.json"))));
        QVERIFY2(neoforgeProfileReady(h.game.root, QStringLiteral("1.20.1-forge-47.1.106"),
                                      &issues, &error),
                 qPrintable(issues.join(QStringLiteral("；"))));
        h.game.expectForgeUntouched();
    }

    // 官方 SHA1 不可得时：取官方 .asc 并用注入的公钥验证器核对；验证失败不运行安装器。
    void signatureFallbackWhenSha1Unavailable()
    {
        qputenv("LAUNCHER_SOURCE", "bmclapi");
        Harness h(true);
        h.build.installerSha1.clear();
        auto setup = h.setup();
        ForgeInstallResult result;
        QString error;
        QVERIFY2(installForgeBuild(h.build, setup, &result, &error), qPrintable(error));
        QCOMPARE(h.signatureChecks, 1);
        QCOMPARE(h.lastSignature, h.jar.signature);
        QVERIFY(h.lastSignature.contains("-----BEGIN PGP SIGNATURE-----"));
        QCOMPARE(h.installer.calls, 1);
        QCOMPARE(result.installerSha1, QString::fromLatin1(digest(h.jar.bytes)));
        QVERIFY(result.notes.join(QStringLiteral("\n")).contains(QStringLiteral("PGP")));
        QVERIFY(h.net.downloadUrls.contains(
            bmcl(neoforgeInstallerSignatureUrl(h.build.installerUrl)).toString()));

        // 签名无效：拒绝运行安装器，不发布。
        Harness bad(true);
        bad.build.installerSha1.clear();
        bad.signatureRejects = true;
        auto badSetup = bad.setup();
        ForgeInstallResult badResult;
        QVERIFY(!installForgeBuild(bad.build, badSetup, &badResult, &error));
        QCOMPARE(bad.installer.calls, 0);
        QVERIFY(error.contains(QStringLiteral("签名")));
        QVERIFY(!QFileInfo::exists(QDir(bad.game.root).filePath(
            QStringLiteral("versions/1.20.1-forge-47.1.106"))));
        bad.game.expectForgeUntouched();

        // 既取不到 SHA1 也取不到签名：在运行前拒绝。
        Harness none(true);
        none.build.installerSha1.clear();
        none.net.bodies.remove(neoforgeInstallerSignatureUrl(none.build.installerUrl).toString());
        none.net.bodies.remove(bmcl(neoforgeInstallerSignatureUrl(none.build.installerUrl)).toString());
        auto noneSetup = none.setup();
        ForgeInstallResult noneResult;
        QVERIFY(!installForgeBuild(none.build, noneSetup, &noneResult, &error));
        QCOMPARE(none.installer.calls, 0);
        QVERIFY(error.contains(QStringLiteral("签名")) || error.contains(QStringLiteral("校验")));
    }

    // 统一入口：目录取数、清单、安装分派都走 loader 接缝；不把 Forge 构建当成 NeoForge。
    void sharedLoaderEntryAndNoForgeFallback()
    {
        FakeNet net;
        const auto metadataUrl = bmcl(neoforgeMavenMetadataUrl(QStringLiteral("1.20.1")));
        net.put(metadataUrl, metadataXml({QStringLiteral("1.20.1-47.1.106")}));
        const auto policy = DownloadSourcePolicy::automatic(DownloadSource::BmclApi);
        bool gated = false;
        QString gateError;
        const auto loaderFetch = policyLoaderFetch(net.catalogFetch(), policy, false, &gated,
                                                   &gateError);
        const auto build = neoBuild();
        const auto jar = makeInstallerJar(build);
        net.put(bmcl(build.installerUrl), jar.bytes);
        net.put(neoforgeInstallerSha1Url(build.gameVersion, build.mavenVersion),
                digest(jar.bytes) + "\n");
        for (const auto &lib : jar.libraries) net.put(bmcl(lib.officialUrl), lib.body);

        CatalogCache cache;
        QTemporaryDir cacheDir;
        cache.directory = cacheDir.path();
        const auto catalog = loadLoaderCatalog(LoaderKind::NeoForge, QStringLiteral("1.20.1"),
                                               loaderFetch, cache);
        QCOMPARE(catalog.kind, LoaderKind::NeoForge);
        QVERIFY(catalog.loaded);
        QCOMPARE(catalog.entries.size(), 1);
        QCOMPARE(catalog.entries.first().build, QStringLiteral("47.1.106"));
        QVERIFY(catalog.entries.first().recommended);
        QCOMPARE(catalog.entries.first().requiredJavaMajor, 17);

        GameRoot game;
        InstallPlan plan;
        plan.javaMajor = 17;
        LoaderBuild loaderBuild;
        QString error;
        const CatalogVersion base{CatalogVersion{QStringLiteral("1.20.1"), QStringLiteral("release"),
                                                 QUrl(), QString(), QString()}};
        QVERIFY2(buildLoaderPlan(LoaderSelection{LoaderKind::NeoForge,
                                                 QStringLiteral("47.1.106")},
                                 base, loaderFetch, cache, game.root, {}, &plan,
                                 &loaderBuild, &error),
                 qPrintable(error));
        QCOMPARE(loaderBuild.kind, LoaderKind::NeoForge);
        QCOMPARE(loaderBuild.mavenVersion, QStringLiteral("1.20.1-47.1.106"));
        QCOMPARE(loaderBuild.fullId, QStringLiteral("1.20.1-forge-47.1.106"));
        QCOMPARE(loaderBuild.requiredJavaMajor, 17);
        QVERIFY(plan.notes.join(QStringLiteral("\n")).contains(QStringLiteral("NeoForge")));
        bool hasInstallerCategory = false;
        for (const auto &category : plan.categories)
            if (category.name == QStringLiteral("NeoForge 安装器")) hasInstallerCategory = true;
        QVERIFY(hasInstallerCategory);

        // 选了 Forge 风格的构建：NeoForge 入口拒绝，不拿 Forge 构建或 URL 兜底。
        InstallPlan badPlan;
        LoaderBuild badBuild;
        QVERIFY(!buildLoaderPlan(LoaderSelection{LoaderKind::NeoForge,
                                                 QStringLiteral("47.4.32")},
                                 base, loaderFetch, cache, game.root, {}, &badPlan,
                                 &badBuild, &error));
        QVERIFY(error.contains(QStringLiteral("47.1.x")) || error.contains(QStringLiteral("NeoForge")));
        QVERIFY(badBuild.fullId.isEmpty());

        // 错误的家族选择互不兜底。
        QVERIFY(!resolveForgeLoaderBuild(LoaderSelection{LoaderKind::NeoForge, {}}, base,
                                         loaderFetch, cache, game.root, {}, &badPlan,
                                         &badBuild, &error));
        QVERIFY(!resolveNeoForgeLoaderBuild(LoaderSelection{LoaderKind::Forge, {}}, base,
                                            loaderFetch, cache, game.root, {}, &badPlan,
                                            &badBuild, &error));

        // 安装分派：NeoForge 走自己的安装器流程；需要 Java 时不拿 Forge 的 Java 要求顶替。
        FakeInstaller installer;
        installer.versionJson = jar.versionJson;
        for (const auto &lib : jar.libraries) installer.expectedLibraries << lib.path;
        LoaderInstallContext context;
        context.fetch = net.catalogFetch();
        context.download = net.downloadFetch();
        context.source = DownloadSourcePolicy::automatic(DownloadSource::BmclApi);
        context.gameRoot = game.root;
        context.javaExecutable = QStringLiteral("/opt/java17/bin/java");
        context.javaMajor = 17;
        context.runInstaller = installer.runner();
        LoaderInstallResult installed;
        QVERIFY2(installLoaderBuild(loaderBuild, context, &installed, &error), qPrintable(error));
        QVERIFY(installed.ok);
        QCOMPARE(installer.calls, 1);
        QCOMPARE(installer.extraArguments, QStringList{QStringLiteral("--offline")});
        QCOMPARE(installed.build.kind, LoaderKind::NeoForge);
        QCOMPARE(installed.files, 3);
        QVERIFY(installed.versionDirectory.endsWith(QStringLiteral("1.20.1-forge-47.1.106")));
        QStringList issues;
        QVERIFY2(neoforgeProfileReady(game.root, QStringLiteral("1.20.1-forge-47.1.106"), &issues,
                                      &error),
                 qPrintable(issues.join(QStringLiteral("；"))));
        game.expectForgeUntouched();
        QVERIFY(!net.downloadUrls.join(QStringLiteral(" ")).contains(
            QStringLiteral("maven.minecraftforge.net")));
        QVERIFY(!net.catalogUrls.join(QStringLiteral(" ")).contains(
            QStringLiteral("maven.minecraftforge.net")));

        // 安装器构建种类与 URL 不匹配（NeoForge 构建指着 Forge 的安装器）时拒绝。
        LoaderBuild forged = loaderBuild;
        forged.installerUrl = QUrl(QStringLiteral(
            "https://maven.minecraftforge.net/net/minecraftforge/forge/1.20.1-47.4.32/"
            "forge-1.20.1-47.4.32-installer.jar"));
        LoaderInstallResult rejected;
        QVERIFY(!installForgeLoaderBuild(forged, context, &rejected, &error));
        QVERIFY(error.contains(QStringLiteral("官方 Maven")));
    }

    // 锁定 BMCLAPI：元数据/安装器/声明库/.asc 都只走 BMCLAPI 映射，官方源与 BMCLAPI
    // 不提供的 .sha1 都不发出请求；安装器用官方 .asc 签名核对（签名内容来自镜像）。
    void lockedBmclapiUsesSignatureWithoutOfficialRequests()
    {
        FakeNet net;
        const auto metadataUrl = bmcl(neoforgeMavenMetadataUrl(QStringLiteral("1.20.1")));
        net.put(metadataUrl, metadataXml({QStringLiteral("1.20.1-47.1.106")}));
        const auto build = neoBuild();
        const auto jar = makeInstallerJar(build);
        net.put(bmcl(build.installerUrl), jar.bytes);
        net.put(bmcl(neoforgeInstallerSignatureUrl(build.installerUrl)), jar.signature);
        for (const auto &lib : jar.libraries) net.put(bmcl(lib.officialUrl), lib.body);

        const auto policy = DownloadSourcePolicy::locked(DownloadSource::BmclApi);
        bool gated = false;
        QString gateError;
        const auto loaderFetch = policyLoaderFetch(net.catalogFetch(), policy, false, &gated,
                                                   &gateError);
        QTemporaryDir cacheDir;
        CatalogCache cache;
        cache.directory = cacheDir.path();

        GameRoot game;
        InstallPlan plan;
        plan.javaMajor = 17;
        LoaderBuild loaderBuild;
        QString error;
        const CatalogVersion base{CatalogVersion{QStringLiteral("1.20.1"), QStringLiteral("release"),
                                                 QUrl(), QString(), QString()}};
        QVERIFY2(buildLoaderPlan(LoaderSelection{LoaderKind::NeoForge,
                                                 QStringLiteral("47.1.106")},
                                 base, loaderFetch, cache, game.root, {}, &plan,
                                 &loaderBuild, &error),
                 qPrintable(error));
        QVERIFY(loaderBuild.installerSha1.isEmpty());
        QVERIFY(loaderBuild.notes.join(QStringLiteral("\n")).contains(QStringLiteral("PGP")));
        // 官方 .sha1 分类为 BMCLAPI 不提供：锁定 BMCLAPI 时被策略拦下，不请求官方源；
        // 签名 .asc 走 BMCLAPI 映射，成功。
        QVERIFY(!net.catalogUrls.join(QStringLiteral(" ")).contains(
            QStringLiteral("maven.neoforged.net")));
        QVERIFY(net.catalogUrls.contains(bmcl(neoforgeInstallerSignatureUrl(build.installerUrl))
                                             .toString()));
        QVERIFY(net.catalogUrls.contains(metadataUrl.toString()));

        FakeInstaller installer;
        installer.versionJson = jar.versionJson;
        for (const auto &lib : jar.libraries) installer.expectedLibraries << lib.path;
        LoaderInstallContext context;
        context.fetch = loaderFetch;
        context.download = net.downloadFetch();
        context.source = policy;
        context.gameRoot = game.root;
        context.javaExecutable = QStringLiteral("/opt/java17/bin/java");
        context.javaMajor = 17;
        context.runInstaller = installer.runner();
        int signatureChecks = 0;
        context.verifyInstallerSignature =
            [&](const QString &, const QString &signature, const QString &, QString *verifyError) {
                ++signatureChecks;
                if (signature.toUtf8() != jar.signature) {
                    if (verifyError) *verifyError = QStringLiteral("模拟签名无效");
                    return false;
                }
                return true;
            };
        LoaderInstallResult installed;
        QVERIFY2(installLoaderBuild(loaderBuild, context, &installed, &error), qPrintable(error));
        QCOMPARE(signatureChecks, 1);
        QVERIFY(installed.ok);
        QCOMPARE(installer.calls, 1);
        QCOMPARE(installer.extraArguments, QStringList{QStringLiteral("--offline")});
        QCOMPARE(installer.sawLibraries, QStringList({jar.libraries.at(0).path,
                                                       jar.libraries.at(1).path}));
        // 没有任何下载请求指向官方发布主机；全部经 BMCLAPI 映射或缓存复用。
        QVERIFY(!net.downloadUrls.isEmpty());
        for (const auto &url : net.downloadUrls) {
            QVERIFY2(url.contains(QStringLiteral("bmclapi2.bangbang93.com")), qPrintable(url));
        }
        QVERIFY(installed.versionDirectory.endsWith(QStringLiteral("1.20.1-forge-47.1.106")));
        game.expectForgeUntouched();
    }

    // 已安装的版本层能被识别为 NeoForge（含 1.20.1 早期 forge 制品与 1.21.1 新制品），
    // 也能继续识别 Forge，避免界面上把两者混淆。
    void detectsNeoForgeAndForgeLoaderLayers()
    {
        QTemporaryDir temp;
        const auto root = temp.filePath("game");
        writeFile(QDir(root).filePath(QStringLiteral("versions/1.20.1/1.20.1.json")),
                  QByteArray(R"({"id":"1.20.1","type":"release","mainClass":"net.minecraft.client.main.Main",)"
                             R"("libraries":[],"arguments":{"game":[],"jvm":[]}})"));
        const QJsonObject neoLegacy{
            {QStringLiteral("id"), QStringLiteral("1.20.1-forge-47.1.106")},
            {QStringLiteral("inheritsFrom"), QStringLiteral("1.20.1")},
            {QStringLiteral("mainClass"), QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher")},
            {QStringLiteral("arguments"),
             QJsonObject{{QStringLiteral("game"),
                          QJsonArray{QStringLiteral("--fml.forgeVersion"),
                                     QStringLiteral("47.1.106"),
                                     QStringLiteral("--launchTarget"),
                                     QStringLiteral("forgeclient")}},
                         {QStringLiteral("jvm"), QJsonArray{}}}},
            {QStringLiteral("libraries"),
             QJsonArray{QJsonObject{{QStringLiteral("name"),
                                     QStringLiteral("net.neoforged.fancymodloader:loader:47.2.2")}}}}};
        const auto legacyDir = QDir(root).filePath(QStringLiteral("versions/1.20.1-forge-47.1.106"));
        writeFile(QDir(legacyDir).filePath(QStringLiteral("1.20.1-forge-47.1.106.json")),
                  QJsonDocument(neoLegacy).toJson());
        mcmeta::LayeredVersion legacy;
        QString error;
        QVERIFY2(mcmeta::resolveVersion(legacyDir, &legacy, &error), qPrintable(error));
        QCOMPARE(legacy.loaderName, QStringLiteral("NeoForge"));
        QCOMPARE(legacy.loaderVersion, QStringLiteral("47.1.106"));

        const QJsonObject neoModern{
            {QStringLiteral("id"), QStringLiteral("neoforge-21.1.209")},
            {QStringLiteral("inheritsFrom"), QStringLiteral("1.21.1")},
            {QStringLiteral("mainClass"), QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher")},
            {QStringLiteral("arguments"),
             QJsonObject{{QStringLiteral("game"),
                          QJsonArray{QStringLiteral("--fml.neoForgeVersion"),
                                     QStringLiteral("21.1.209")}},
                         {QStringLiteral("jvm"), QJsonArray{}}}},
            {QStringLiteral("libraries"),
             QJsonArray{QJsonObject{{QStringLiteral("name"),
                                     QStringLiteral("net.neoforged.fancymodloader:loader:4.0.41")}}}}};
        writeFile(QDir(root).filePath(QStringLiteral("versions/1.21.1/1.21.1.json")),
                  QByteArray(R"({"id":"1.21.1","type":"release","mainClass":"net.minecraft.client.main.Main",)"
                             R"("libraries":[],"arguments":{"game":[],"jvm":[]}})"));
        const auto modernDir = QDir(root).filePath(QStringLiteral("versions/neoforge-21.1.209"));
        writeFile(QDir(modernDir).filePath(QStringLiteral("neoforge-21.1.209.json")),
                  QJsonDocument(neoModern).toJson());
        mcmeta::LayeredVersion modern;
        QVERIFY2(mcmeta::resolveVersion(modernDir, &modern, &error), qPrintable(error));
        QCOMPARE(modern.loaderName, QStringLiteral("NeoForge"));
        QCOMPARE(modern.loaderVersion, QStringLiteral("21.1.209"));

        const QJsonObject forge{
            {QStringLiteral("id"), QStringLiteral("1.20.1-forge-47.4.32")},
            {QStringLiteral("inheritsFrom"), QStringLiteral("1.20.1")},
            {QStringLiteral("mainClass"), QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher")},
            {QStringLiteral("arguments"),
             QJsonObject{{QStringLiteral("game"),
                          QJsonArray{QStringLiteral("--fml.forgeVersion"),
                                     QStringLiteral("47.4.32")}},
                         {QStringLiteral("jvm"), QJsonArray{}}}},
            {QStringLiteral("libraries"),
             QJsonArray{QJsonObject{{QStringLiteral("name"),
                                     QStringLiteral("net.minecraftforge:fmlloader:1.20.1-47.4.32")}}}}};
        const auto forgeDir = QDir(root).filePath(QStringLiteral("versions/1.20.1-forge-47.4.32"));
        writeFile(QDir(forgeDir).filePath(QStringLiteral("1.20.1-forge-47.4.32.json")),
                  QJsonDocument(forge).toJson());
        mcmeta::LayeredVersion forgeLayer;
        QVERIFY2(mcmeta::resolveVersion(forgeDir, &forgeLayer, &error), qPrintable(error));
        QCOMPARE(forgeLayer.loaderName, QStringLiteral("Forge"));
        QCOMPARE(forgeLayer.loaderVersion, QStringLiteral("47.4.32"));
    }
};

QTEST_MAIN(TestNeoForge)
#include "tst_neoforge.moc"
