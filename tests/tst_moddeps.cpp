#include "moddeps.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

namespace {

void put16(QByteArray &out, quint16 value)
{
    for (int index = 0; index < 2; ++index) out.append(char((value >> (8 * index)) & 0xff));
}

void put32(QByteArray &out, quint32 value)
{
    for (int index = 0; index < 4; ++index) out.append(char((value >> (8 * index)) & 0xff));
}

struct ZipFile {
    QByteArray name;
    QByteArray content;
};

// 测试只生成未压缩的小 JAR；读取路径与真实 ZIP 相同（中央目录、本地头与路径校验）。
QByteArray buildZip(const QList<ZipFile> &files)
{
    QByteArray bodies;
    QByteArray directory;
    for (const auto &file : files) {
        const quint32 localOffset = quint32(bodies.size());
        put32(bodies, 0x04034b50);
        put16(bodies, 20);
        put16(bodies, 0);
        put16(bodies, 0);
        put16(bodies, 0);
        put16(bodies, 0);
        put32(bodies, 0);
        put32(bodies, quint32(file.content.size()));
        put32(bodies, quint32(file.content.size()));
        put16(bodies, quint16(file.name.size()));
        put16(bodies, 0);
        bodies += file.name;
        bodies += file.content;

        put32(directory, 0x02014b50);
        put16(directory, 20);
        put16(directory, 20);
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0);
        put32(directory, 0);
        put32(directory, quint32(file.content.size()));
        put32(directory, quint32(file.content.size()));
        put16(directory, quint16(file.name.size()));
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0);
        put32(directory, 0);
        put32(directory, localOffset);
        directory += file.name;
    }
    QByteArray archive = bodies + directory;
    put32(archive, 0x06054b50);
    put16(archive, 0);
    put16(archive, 0);
    put16(archive, quint16(files.size()));
    put16(archive, quint16(files.size()));
    put32(archive, quint32(directory.size()));
    put32(archive, quint32(bodies.size()));
    put16(archive, 0);
    return archive;
}

QString fixtureDir()
{
    static const QString anchor =
        QFINDTESTDATA("fixtures/moddeps/modrinth-fabric-api-1.20.1.json");
    return QFileInfo(anchor).absolutePath();
}

QByteArray fixture(const QString &name)
{
    QFile file(fixtureDir() + '/' + name);
    if (!file.open(QIODevice::ReadOnly)) qFatal("缺少夹具：%s", qPrintable(name));
    return file.readAll();
}

QString sha1(const QByteArray &bytes)
{
    return QString::fromLatin1(
        QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

void writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("写入失败：%s", qPrintable(path));
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QByteArray modJson(const QString &id, const QString &version,
                   const QJsonObject &depends = {}, const QJsonObject &breaks = {},
                   const QJsonObject &conflicts = {}, const QJsonArray &jars = {})
{
    QJsonObject object;
    object.insert(QStringLiteral("schemaVersion"), 1);
    object.insert(QStringLiteral("id"), id);
    object.insert(QStringLiteral("version"), version);
    object.insert(QStringLiteral("name"), id);
    if (!depends.isEmpty()) object.insert(QStringLiteral("depends"), depends);
    if (!breaks.isEmpty()) object.insert(QStringLiteral("breaks"), breaks);
    if (!conflicts.isEmpty()) object.insert(QStringLiteral("conflicts"), conflicts);
    if (!jars.isEmpty()) object.insert(QStringLiteral("jars"), jars);
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QByteArray jarWith(const QByteArray &metadata, const QList<ZipFile> &extra = {})
{
    QList<ZipFile> files{ZipFile{QByteArrayLiteral("fabric.mod.json"), metadata}};
    files += extra;
    return buildZip(files);
}

// 真实 Fabric API fabric.mod.json（0.92.13+1.20.1）与 AppleSkin 声明作为夹具；
// 测试 JAR 只是把它们包进 ZIP，不提交任何上游二进制。
QByteArray fabricApiJar(const QList<ZipFile> &nested = {})
{
    return jarWith(fixture("fabric-api-fabric.mod.json"), nested);
}

QByteArray appleSkinJar()
{
    return jarWith(fixture("appleskin-fabric.mod.json"));
}

struct Env {
    QTemporaryDir temp;
    QString gameRoot;
    QString gameVersionDir;
    QString fabricVersionDir;
    QString modsDir;
    QString cacheDir;
    int javaMajor = 17;
    QString javaVersion = QStringLiteral("17.0.21.1");

    Env()
    {
        gameRoot = temp.filePath("game");
        gameVersionDir = gameRoot + "/versions/1.20.1";
        fabricVersionDir = gameRoot + "/versions/fabric-loader-0.20.1-1.20.1";
        modsDir = temp.filePath("instance/mods");
        cacheDir = temp.filePath("cache");
        QDir().mkpath(modsDir);
        writeFile(gameVersionDir + "/1.20.1.json", R"({"id":"1.20.1"})");
        writeFile(fabricVersionDir + "/fabric-loader-0.20.1-1.20.1.json", R"({
            "id":"fabric-loader-0.20.1-1.20.1",
            "inheritsFrom":"1.20.1",
            "mainClass":"net.fabricmc.loader.impl.launch.knot.KnotClient",
            "libraries":[{"name":"net.fabricmc:fabric-loader:0.20.1"}]
        })");
    }

    ModDependencyTarget target() const
    {
        return ModDependencyTarget{modsDir, fabricVersionDir, {}, javaMajor, javaVersion};
    }

    ModDependencyTarget vanillaTarget() const
    {
        return ModDependencyTarget{modsDir, gameVersionDir, {}, javaMajor, javaVersion};
    }
};

// 可控的 Modrinth API 与 CDN：不联网；可注入失败与错误内容。
class FakeSource {
public:
    QByteArray response;
    QHash<QString, QByteArray> bodies;
    QSet<QString> failDownloads;
    bool failApi = false;
    QString apiError = QStringLiteral("HTTP 503");
    // 模拟一次中断的下载：第一次请求只返回前缀并失败，随后应按 Range/If-Range 续传。
    bool interruptOnce = false;
    qint64 interruptAt = 0;
    mutable bool interrupted = false;
    QByteArray validator = "etag-resume-1";
    mutable int apiRequests = 0;
    mutable int downloadRequests = 0;
    mutable QStringList requestedUrls;
    mutable QList<DownloadResume> resumes;

    ModDependencySetup setup(const QString &cacheDir,
                             const DownloadSourcePolicy &policy =
                                 DownloadSourcePolicy::automatic(DownloadSource::Official)) const
    {
        ModDependencySetup result;
        result.fetch = [this](const QUrl &url, QByteArray *body, QString *error) {
            ++apiRequests;
            requestedUrls << url.toString();
            if (failApi) {
                *error = apiError;
                return false;
            }
            if (url.host() != QStringLiteral("api.modrinth.com")
                || !url.path().startsWith(QStringLiteral("/v2/project/fabric-api/version"))) {
                *error = QStringLiteral("意外的取数地址：%1").arg(url.toString());
                return false;
            }
            if (response.isEmpty()) {
                *error = QStringLiteral("没有响应");
                return false;
            }
            *body = response;
            return true;
        };
        result.download = [this](const QUrl &url, const DownloadResume &resume,
                                 DownloadResponse *downloadResponse, QString *error) {
            ++downloadRequests;
            requestedUrls << url.toString();
            resumes.append(resume);
            downloadResponse->body.clear();
            downloadResponse->partial = false;
            downloadResponse->validator.clear();
            downloadResponse->totalSize = -1;
            if (failDownloads.contains(url.toString()) || !bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404");
                return false;
            }
            const auto content = bodies.value(url.toString());
            if (interruptOnce && !interrupted) {
                interrupted = true;
                *error = QStringLiteral("连接中断");
                downloadResponse->body = content.left(int(qMin(interruptAt, qint64(content.size()))));
                downloadResponse->validator = validator;
                downloadResponse->totalSize = content.size();
                return false;
            }
            if (resume.offset > 0) {
                if (resume.offset > content.size()) {
                    *error = QStringLiteral("HTTP 416");
                    return false;
                }
                downloadResponse->body = content.mid(int(resume.offset));
                downloadResponse->partial = true;
                downloadResponse->validator = validator;
                downloadResponse->totalSize = content.size();
                return true;
            }
            downloadResponse->body = content;
            downloadResponse->validator = validator;
            downloadResponse->totalSize = content.size();
            return true;
        };
        result.cacheDirectory = cacheDir;
        result.sourcePolicy = policy;
        return result;
    }
};

// 把真实 Modrinth 响应里某个版本的 Fabric API 文件替换成测试 JAR 的 SHA1/大小/地址。
QByteArray rewriteResponse(const QByteArray &fixtureResponse, const QByteArray &jar,
                          const QString &versionId, const QString &fileName)
{
    const auto array = QJsonDocument::fromJson(fixtureResponse).array();
    QJsonArray rewritten;
    for (const auto &value : array) {
        auto object = value.toObject();
        if (object.value(QStringLiteral("id")).toString() == versionId) {
            auto files = object.value(QStringLiteral("files")).toArray();
            auto file = files.at(0).toObject();
            const auto digest = sha1(jar);
            file.insert(QStringLiteral("sha1"), digest);
            file.insert(QStringLiteral("hashes"),
                        QJsonObject{{QStringLiteral("sha1"), digest},
                                    {QStringLiteral("sha512"), QString(128, QLatin1Char('0'))}});
            file.insert(QStringLiteral("size"), jar.size());
            file.insert(QStringLiteral("filename"), fileName);
            file.insert(QStringLiteral("url"),
                        QStringLiteral("https://cdn.modrinth.com/data/P7dR8mSH/versions/%1/%2")
                            .arg(versionId, fileName));
            files[0] = file;
            object.insert(QStringLiteral("files"), files);
        }
        rewritten.append(object);
    }
    return QJsonDocument(rewritten).toJson(QJsonDocument::Compact);
}

FakeSource fabricSource(Env &env, const QByteArray &apiJar = {},
                        const QString &versionId = QStringLiteral("yrEIcolH"),
                        const QString &fileName = QStringLiteral("fabric-api-0.92.13+1.20.1.jar"))
{
    FakeSource source;
    const auto jar = apiJar.isEmpty() ? fabricApiJar() : apiJar;
    source.response = rewriteResponse(fixture("modrinth-fabric-api-1.20.1.json"), jar, versionId,
                                      fileName);
    const auto url = QStringLiteral("https://cdn.modrinth.com/data/P7dR8mSH/versions/%1/%2")
                         .arg(versionId, fileName);
    source.bodies.insert(url, jar);
    return source;
}

QList<ZipFile> nestedJarFile(const QString &name, const QByteArray &metadata)
{
    return {ZipFile{QByteArrayLiteral("META-INF/jars/") + name.toUtf8(), jarWith(metadata)}};
}

}  // namespace

class ModDepsTests : public QObject {
    Q_OBJECT

private slots:
    void versionPredicatesFollowFabricRules()
    {
        QString error;
        QVERIFY(fabricVersionSatisfies(QStringLiteral("1.20.1"), QStringLiteral(">=1.20 <1.20.2-"),
                                       &error));
        QVERIFY(error.isEmpty());
        QVERIFY(!fabricVersionSatisfies(QStringLiteral("1.20.2"), QStringLiteral(">=1.20 <1.20.2-"),
                                        &error));
        QVERIFY(fabricVersionSatisfies(QStringLiteral("0.92.13+1.20.1"),
                                       QStringLiteral(">=0.90.0"), &error));
        QVERIFY(fabricVersionSatisfies(QStringLiteral("0.92.13+1.20.1"),
                                       QStringLiteral(">=0.16.10"), &error));
        QVERIFY(error.isEmpty());
        QVERIFY(!fabricVersionSatisfies(QStringLiteral("0.14.0"), QStringLiteral(">=0.16.10"),
                                        &error));
        // 构建元数据不参与比较。
        QCOMPARE(fabricVersionCompare(QStringLiteral("0.92.13+1.20.1"),
                                      QStringLiteral("0.92.13+1.20.2")),
                 0);
        QCOMPARE(fabricVersionCompare(QStringLiteral("1.20"), QStringLiteral("1.20.1")), -1);
        QVERIFY(fabricVersionSatisfies(QStringLiteral("17.0.21.1"), QStringLiteral(">=17"),
                                       &error));
        QVERIFY(!fabricVersionSatisfies(QStringLiteral("16"), QStringLiteral(">=17"), &error));
        // 精确版本、~、^、x 通配符与数组 OR。
        QVERIFY(fabricVersionSatisfies(QStringLiteral("1.20.1"), QStringLiteral("1.20.1"), &error));
        QVERIFY(!fabricVersionSatisfies(QStringLiteral("1.20.1"), QStringLiteral("1.20.2"), &error));
        QVERIFY(fabricVersionSatisfies(QStringLiteral("1.20.1"), QStringLiteral("~1.20"), &error));
        QVERIFY(!fabricVersionSatisfies(QStringLiteral("1.21"), QStringLiteral("~1.20"), &error));
        QVERIFY(fabricVersionSatisfies(QStringLiteral("0.92.13"), QStringLiteral("^0.92"), &error));
        QVERIFY(!fabricVersionSatisfies(QStringLiteral("1.20.1"), QStringLiteral("^0.92"), &error));
        QVERIFY(fabricVersionSatisfies(QStringLiteral("1.20.4"), QStringLiteral("1.20.x"), &error));
        QVERIFY(!fabricVersionSatisfies(QStringLiteral("1.21"), QStringLiteral("1.20.x"), &error));
        QVERIFY(fabricVersionSatisfies(QStringLiteral("1.20.1"),
                                       QStringLiteral(">=1.20 >=1.20.1"), &error));
        // 非法约束：范围运算符与通配符/非语义化版本组合要能区分出来。
        QVERIFY(!fabricVersionSatisfies(QStringLiteral("1.20.1"), QStringLiteral(">=1.20.x"),
                                        &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!fabricVersionSatisfies(QStringLiteral("1.20.1"), QStringLiteral(">foo"),
                                        &error));
        QVERIFY(!error.isEmpty());
    }

    void readsRealModMetadataAndRejectsIncompleteDeclarations()
    {
        QTemporaryDir temp;
        const auto appleJar = temp.filePath("appleskin.jar");
        writeFile(appleJar, appleSkinJar());
        ModJarInfo info;
        QString error;
        QVERIFY2(readModJarMetadata(appleJar, &info, &error), qPrintable(error));
        QCOMPARE(info.id, QStringLiteral("appleskin"));
        QCOMPARE(info.name, QStringLiteral("AppleSkin"));
        QCOMPARE(info.version, QStringLiteral("2.5.2+mc1.20.1"));
        QCOMPARE(info.depends.value(QStringLiteral("fabricloader")),
                 QStringList{QStringLiteral(">=0.14.21")});
        QCOMPARE(info.depends.value(QStringLiteral("fabric-api")), QStringList{QStringLiteral("*")});
        QCOMPARE(info.sha1, sha1(appleSkinJar()));

        const auto apiJar = temp.filePath("fabric-api.jar");
        writeFile(apiJar, fabricApiJar());
        QVERIFY2(readModJarMetadata(apiJar, &info, &error), qPrintable(error));
        QCOMPARE(info.id, QStringLiteral("fabric-api"));
        QCOMPARE(info.version, QStringLiteral("0.92.13+1.20.1"));
        QVERIFY(info.provides.contains(QStringLiteral("fabric")));
        QCOMPARE(info.depends.value(QStringLiteral("minecraft")),
                 QStringList{QStringLiteral(">=1.20 <1.20.2-")});

        const auto missingJar = temp.filePath("not-a-mod.jar");
        writeFile(missingJar, buildZip({{QByteArrayLiteral("readme.txt"), QByteArrayLiteral("x")}}));
        QVERIFY(!readModJarMetadata(missingJar, &info, &error));
        QVERIFY2(error.contains(QStringLiteral("fabric.mod.json")), qPrintable(error));
        QVERIFY(!info.metadataValid);

        const auto brokenJar = temp.filePath("broken.jar");
        writeFile(brokenJar, jarWith(QByteArrayLiteral("{not json")));
        QVERIFY(!readModJarMetadata(brokenJar, &info, &error));
        QVERIFY(!info.metadataValid);

        const auto badSchema = temp.filePath("bad-schema.jar");
        writeFile(badSchema, jarWith(QByteArrayLiteral(R"({"schemaVersion":2,"id":"x-mod","version":"1"})")));
        QVERIFY(!readModJarMetadata(badSchema, &info, &error));

        const auto badDepends = temp.filePath("bad-depends.jar");
        writeFile(badDepends, jarWith(QByteArrayLiteral(
                           R"({"schemaVersion":1,"id":"x-mod","version":"1","depends":{"fabric-api":42}})") ));
        QVERIFY(!readModJarMetadata(badDepends, &info, &error));

        const auto quiltOnly = temp.filePath("quilt-only.jar");
        writeFile(quiltOnly, buildZip({{QByteArrayLiteral("quilt.mod.json"),
                                        QByteArrayLiteral(R"({"schema_version":1})")}}));
        QVERIFY(!readModJarMetadata(quiltOnly, &info, &error));
        QVERIFY2(error.contains(QStringLiteral("quilt.mod.json")), qPrintable(error));
    }

    void previewSeparatesLoaderGameJavaModAndApi()
    {
        Env env;
        const auto jar = env.temp.filePath("appleskin.jar");
        writeFile(jar, appleSkinJar());
        auto source = fabricSource(env);
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {jar});
        QVERIFY2(preview.ok, qPrintable(preview.error));
        QVERIFY(!preview.hasBlocking());
        QVERIFY(preview.installable());
        QCOMPARE(preview.gameVersion, QStringLiteral("1.20.1"));
        QCOMPARE(preview.loaderName, QStringLiteral("Fabric Loader"));
        QCOMPARE(preview.loaderVersion, QStringLiteral("0.20.1"));

        QCOMPARE(preview.chosenMods.size(), 1);
        QCOMPARE(preview.chosenMods.at(0).info.id, QStringLiteral("appleskin"));
        QCOMPARE(preview.chosenMods.at(0).action, QStringLiteral("add"));
        QVERIFY(!preview.chosenMods.at(0).blocking);

        QMap<QString, ModDependencyEntry> byId;
        for (const auto &entry : preview.entries) byId.insert(entry.id, entry);
        QVERIFY(byId.contains(QStringLiteral("fabricloader")));
        QCOMPARE(byId.value(QStringLiteral("fabricloader")).role, QStringLiteral("loader"));
        QCOMPARE(byId.value(QStringLiteral("fabricloader")).state, QStringLiteral("satisfied"));
        QCOMPARE(byId.value(QStringLiteral("fabricloader")).version, QStringLiteral("0.20.1"));
        QCOMPARE(byId.value(QStringLiteral("minecraft")).role, QStringLiteral("game"));
        QCOMPARE(byId.value(QStringLiteral("minecraft")).state, QStringLiteral("satisfied"));
        QCOMPARE(byId.value(QStringLiteral("java")).role, QStringLiteral("java"));
        QCOMPARE(byId.value(QStringLiteral("java")).state, QStringLiteral("satisfied"));

        const auto api = byId.value(QStringLiteral("fabric-api"));
        QCOMPARE(api.role, QStringLiteral("api"));
        QCOMPARE(api.state, QStringLiteral("missing"));
        QVERIFY(api.installable);
        QVERIFY(!api.blocking);
        QCOMPARE(api.version, QStringLiteral("0.92.13+1.20.1"));
        QCOMPARE(api.fileName, QStringLiteral("fabric-api-0.92.13+1.20.1.jar"));
        QCOMPARE(api.size, fabricApiJar().size());
        QCOMPARE(api.sha1, sha1(fabricApiJar()));
        QVERIFY(api.url.toString().startsWith(QStringLiteral("https://cdn.modrinth.com/data/P7dR8mSH/versions/")));
        // 只查询了 Modrinth 的官方项目；没有请求任何未知来源。
        QCOMPARE(source.apiRequests, 1);
        QVERIFY(source.requestedUrls.first().contains(QStringLiteral("api.modrinth.com/v2/project/fabric-api/version")));
        QVERIFY(source.requestedUrls.first().contains(QStringLiteral("game_versions")));
        QCOMPARE(preview.modsToAdd(), 1);
        QCOMPARE(preview.dependenciesToDownload(), 1);
        QCOMPARE(preview.downloadBytes(), fabricApiJar().size());

        const auto text = modDependencyPreviewText(preview);
        QVERIFY2(text.contains(QStringLiteral("Fabric Loader")), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("Fabric API")), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("已满足")), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("待下载")), qPrintable(text));
    }

    void confirmAddsChosenModAndApiThenReplaysAsAlreadySatisfied()
    {
        Env env;
        const auto jar = env.temp.filePath("appleskin.jar");
        writeFile(jar, appleSkinJar());
        auto source = fabricSource(env);
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {jar});
        QVERIFY2(preview.ok && !preview.hasBlocking(), qPrintable(preview.error));

        const auto result = app.confirm(preview);
        QVERIFY2(result.ok, qPrintable(result.error));
        QCOMPARE(result.added, 2);
        QCOMPARE(result.downloaded, 1);
        QVERIFY(QFileInfo(env.modsDir + "/appleskin.jar").isFile());
        QVERIFY(QFileInfo(env.modsDir + "/fabric-api-0.92.13+1.20.1.jar").isFile());
        QCOMPARE(readFile(env.modsDir + "/appleskin.jar"), appleSkinJar());
        QCOMPARE(readFile(env.modsDir + "/fabric-api-0.92.13+1.20.1.jar"), fabricApiJar());
        QCOMPARE(QDir(env.modsDir).entryList(QDir::Files | QDir::Hidden).size(), 2);

        // 再次重放：所选模组已存在、Fabric API 已由实例满足，不再查 Modrinth 或下载。
        const int apiBefore = source.apiRequests;
        const int downloadBefore = source.downloadRequests;
        const auto second = app.preview(env.target(), {jar});
        QVERIFY2(second.ok, qPrintable(second.error));
        QVERIFY2(!second.hasBlocking(), qPrintable(modDependencyPreviewText(second)));
        QVERIFY(!second.hasChanges());
        QCOMPARE(second.chosenMods.at(0).action, QStringLiteral("already-present"));
        QMap<QString, ModDependencyEntry> byId;
        for (const auto &entry : second.entries) byId.insert(entry.id, entry);
        QCOMPARE(byId.value(QStringLiteral("fabric-api")).state, QStringLiteral("satisfied"));
        QCOMPARE(byId.value(QStringLiteral("fabric-api")).version,
                 QStringLiteral("0.92.13+1.20.1"));
        QCOMPARE(source.apiRequests, apiBefore);
        QCOMPARE(source.downloadRequests, downloadBefore);
        const auto noop = app.confirm(second);
        QVERIFY2(noop.ok, qPrintable(noop.error));
        QCOMPARE(noop.added, 0);
        QCOMPARE(noop.downloaded, 0);
        QCOMPARE(QDir(env.modsDir).entryList(QDir::Files | QDir::Hidden).size(), 2);
    }

    void duplicateDependenciesDownloadOnce()
    {
        Env env;
        const auto a = env.temp.filePath("mod-a.jar");
        const auto b = env.temp.filePath("mod-b.jar");
        writeFile(a, jarWith(modJson(QStringLiteral("test-mod-a"), QStringLiteral("1.0.0"),
                                     QJsonObject{{QStringLiteral("fabric-api"), QStringLiteral(">=0.90.0")}})));
        writeFile(b, jarWith(modJson(QStringLiteral("test-mod-b"), QStringLiteral("1.0.0"),
                                     QJsonObject{{QStringLiteral("fabric"), QStringLiteral("*")}})));
        auto source = fabricSource(env);
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {a, b});
        QVERIFY2(preview.ok && !preview.hasBlocking(), qPrintable(preview.error));
        // 两个模组分别声明 fabric-api 与旧别名 fabric，只解析为一个前置库、一次下载。
        int apiEntries = 0;
        for (const auto &entry : preview.entries) {
            if (entry.id == QStringLiteral("fabric-api")) {
                ++apiEntries;
                QCOMPARE(entry.requiredBy.size(), 2);
                QCOMPARE(entry.state, QStringLiteral("missing"));
            }
        }
        QCOMPARE(apiEntries, 1);
        QCOMPARE(preview.dependenciesToDownload(), 1);
        QCOMPARE(source.downloadRequests, 0);  // 预览只查官方版本元数据，不下载任何 JAR
        const auto result = app.confirm(preview);
        QVERIFY2(result.ok, qPrintable(result.error));
        QCOMPARE(result.added, 3);
        QCOMPARE(result.downloaded, 1);
        QCOMPARE(source.downloadRequests, 1);  // 确认只取得选中的一个候选
        QCOMPARE(QDir(env.modsDir).entryList(QDir::Files | QDir::Hidden).size(), 3);
    }

    void existingCompatibleDependencyIsReusedWithoutNetwork()
    {
        Env env;
        writeFile(env.modsDir + "/fabric-api-0.92.13+1.20.1.jar", fabricApiJar());
        const auto jar = env.temp.filePath("appleskin.jar");
        writeFile(jar, appleSkinJar());
        FakeSource source;
        source.failApi = true;  // 已满足时不应访问网络。
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {jar});
        QVERIFY2(preview.ok, qPrintable(preview.error));
        QVERIFY2(!preview.hasBlocking(), qPrintable(modDependencyPreviewText(preview)));
        QCOMPARE(preview.dependenciesToDownload(), 0);
        QCOMPARE(source.apiRequests, 0);
        QCOMPARE(source.downloadRequests, 0);
        QMap<QString, ModDependencyEntry> byId;
        for (const auto &entry : preview.entries) byId.insert(entry.id, entry);
        const auto api = byId.value(QStringLiteral("fabric-api"));
        QCOMPARE(api.state, QStringLiteral("satisfied"));
        QCOMPARE(api.version, QStringLiteral("0.92.13+1.20.1"));
        QVERIFY(api.source.contains(QStringLiteral("fabric-api-0.92.13+1.20.1.jar")));
        const auto result = app.confirm(preview);
        QVERIFY2(result.ok, qPrintable(result.error));
        QCOMPARE(result.added, 1);
        QCOMPARE(result.downloaded, 0);
        QCOMPARE(result.reused, 1);
    }

    void installedIncompatibleApiIsConflictAndNeverOverwritten()
    {
        Env env;
        const auto oldJar = env.modsDir + "/fabric-api-0.90.0+1.20.1.jar";
        QByteArray oldMetadata = fixture("fabric-api-fabric.mod.json");
        oldMetadata.replace("0.92.13+1.20.1", "0.90.0+1.20.1");
        writeFile(oldJar, jarWith(oldMetadata));
        const auto oldBytes = readFile(oldJar);
        const auto jar = env.temp.filePath("appleskin.jar");
        writeFile(jar, appleSkinJar());
        // AppleSkin 只要求任意版本，已安装的旧版本能满足；另用一个要求较新版本的模组触发冲突。
        const auto strict = env.temp.filePath("strict.jar");
        writeFile(strict, jarWith(modJson(QStringLiteral("strict-mod"), QStringLiteral("1.0.0"),
                                          QJsonObject{{QStringLiteral("fabric-api"),
                                                       QStringLiteral(">=0.92.0")}})));
        auto source = fabricSource(env);
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {strict});
        QVERIFY2(preview.ok, qPrintable(preview.error));
        QVERIFY(preview.hasBlocking());
        QVERIFY(!preview.installable());
        ModDependencyEntry api;
        for (const auto &entry : preview.entries)
            if (entry.id == QStringLiteral("fabric-api")) api = entry;
        QCOMPARE(api.state, QStringLiteral("conflict"));
        QCOMPARE(api.blocking, true);
        QCOMPARE(api.version, QStringLiteral("0.90.0+1.20.1"));
        QVERIFY2(api.note.contains(QStringLiteral("不会覆盖")), qPrintable(api.note));
        QCOMPARE(source.apiRequests, 0);  // 已有文件冲突，不去下载猜测版本
        const auto result = app.confirm(preview);
        QVERIFY(!result.ok);
        QVERIFY2(result.error.contains(QStringLiteral("不会覆盖")), qPrintable(result.error));
        QCOMPARE(readFile(oldJar), oldBytes);
        QVERIFY(!QFileInfo::exists(env.modsDir + "/strict.jar"));
    }

    void conflictingConstraintsAreReportedWithoutGuessing()
    {
        Env env;
        const auto a = env.temp.filePath("needs-new.jar");
        const auto b = env.temp.filePath("needs-old.jar");
        writeFile(a, jarWith(modJson(QStringLiteral("mod-new"), QStringLiteral("1.0.0"),
                                     QJsonObject{{QStringLiteral("fabric-api"), QStringLiteral(">=0.93.0")}})));
        writeFile(b, jarWith(modJson(QStringLiteral("mod-old"), QStringLiteral("1.0.0"),
                                     QJsonObject{{QStringLiteral("fabric-api"), QStringLiteral("<=0.92.12")}})));
        auto source = fabricSource(env);
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {a, b});
        QVERIFY2(preview.ok, qPrintable(preview.error));
        QVERIFY(preview.hasBlocking());
        ModDependencyEntry api;
        for (const auto &entry : preview.entries)
            if (entry.id == QStringLiteral("fabric-api")) api = entry;
        QCOMPARE(api.state, QStringLiteral("conflict"));
        QVERIFY(api.blocking);
        QVERIFY2(api.note.contains(QStringLiteral("不会猜测版本")), qPrintable(api.note));
        QCOMPARE(api.requiredBy.size(), 2);
        QVERIFY(api.fileName.isEmpty());
        QCOMPARE(source.downloadRequests, 0);  // 没有候选满足约束，不下载任何版本
        const auto result = app.confirm(preview);
        QVERIFY(!result.ok);
        QVERIFY(QDir(env.modsDir).entryList(QDir::Files | QDir::Hidden).isEmpty());
    }

    void unknownDependencyIsListedAsUnresolvedWithoutGuessing()
    {
        Env env;
        const auto jar = env.temp.filePath("needs-unknown.jar");
        writeFile(jar, jarWith(modJson(QStringLiteral("unknown-mod"), QStringLiteral("1.0.0"),
                                       QJsonObject{{QStringLiteral("some-unknown-lib"),
                                                    QStringLiteral(">=2.0")}})));
        auto source = fabricSource(env);
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {jar});
        QVERIFY2(preview.ok, qPrintable(preview.error));
        QVERIFY(preview.hasBlocking());
        ModDependencyEntry unknown;
        for (const auto &entry : preview.entries)
            if (entry.id == QStringLiteral("some-unknown-lib")) unknown = entry;
        QCOMPARE(unknown.state, QStringLiteral("unresolved"));
        QVERIFY(unknown.blocking);
        QCOMPARE(unknown.role, QStringLiteral("mod"));
        QVERIFY(unknown.requiredBy.contains(QStringLiteral("unknown-mod")));
        QCOMPARE(unknown.constraints, QStringList{QStringLiteral("unknown-mod: >=2.0")});
        QVERIFY(unknown.fileName.isEmpty());
        QCOMPARE(source.apiRequests, 0);  // 未知来源不会去 Modrinth 猜
        const auto result = app.confirm(preview);
        QVERIFY(!result.ok);
        QVERIFY(QDir(env.modsDir).entryList(QDir::Files | QDir::Hidden).isEmpty());
    }

    void incompleteDeclarationsAreListedAndBlockInstall()
    {
        Env env;
        const auto noMetadata = env.temp.filePath("no-metadata.jar");
        writeFile(noMetadata, buildZip({{QByteArrayLiteral("assets/x.txt"), QByteArrayLiteral("x")}}));
        const auto badConstraint = env.temp.filePath("bad-constraint.jar");
        writeFile(badConstraint, jarWith(modJson(QStringLiteral("bad-mod"), QStringLiteral("1.0.0"),
                                                 QJsonObject{{QStringLiteral("fabric-api"),
                                                              QStringLiteral(">=1.20.x")}})));
        auto source = fabricSource(env);
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {noMetadata, badConstraint});
        QVERIFY2(preview.ok, qPrintable(preview.error));
        QVERIFY(preview.hasBlocking());
        QCOMPARE(preview.chosenMods.size(), 2);
        QCOMPARE(preview.chosenMods.at(0).action, QStringLiteral("invalid"));
        QCOMPARE(preview.chosenMods.at(1).action, QStringLiteral("invalid"));
        QVERIFY(preview.chosenMods.at(0).blocking);
        QVERIFY2(preview.chosenMods.at(0).note.contains(QStringLiteral("fabric.mod.json")),
                 qPrintable(preview.chosenMods.at(0).note));
        QVERIFY2(preview.chosenMods.at(1).note.contains(QStringLiteral("版本约束")),
                 qPrintable(preview.chosenMods.at(1).note));
        const auto result = app.confirm(preview);
        QVERIFY(!result.ok);
        QVERIFY(QDir(env.modsDir).entryList(QDir::Files | QDir::Hidden).isEmpty());
    }

    void environmentMismatchesAreDistinguishedFromMissingDependencies()
    {
        Env env;
        // 游戏版本与 Java 要求不满足；Fabric Loader 要求也不满足。
        const auto jar = env.temp.filePath("wrong-env.jar");
        writeFile(jar, jarWith(modJson(QStringLiteral("wrong-env-mod"), QStringLiteral("1.0.0"),
                                       QJsonObject{{QStringLiteral("fabricloader"), QStringLiteral(">=0.99.0")},
                                                   {QStringLiteral("minecraft"), QStringLiteral("1.19.4")},
                                                   {QStringLiteral("java"), QStringLiteral(">=21")}})));
        auto source = fabricSource(env);
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {jar});
        QVERIFY2(preview.ok, qPrintable(preview.error));
        QVERIFY(preview.hasBlocking());
        QMap<QString, ModDependencyEntry> byId;
        for (const auto &entry : preview.entries) byId.insert(entry.id, entry);
        QCOMPARE(byId.value(QStringLiteral("fabricloader")).state, QStringLiteral("incompatible"));
        QCOMPARE(byId.value(QStringLiteral("minecraft")).state, QStringLiteral("incompatible"));
        QCOMPARE(byId.value(QStringLiteral("java")).state, QStringLiteral("incompatible"));
        QVERIFY(byId.value(QStringLiteral("fabricloader")).blocking);
        QVERIFY(byId.value(QStringLiteral("minecraft")).note.contains(QStringLiteral("1.19.4")));
        QVERIFY(byId.value(QStringLiteral("java")).note.contains(QStringLiteral(">=21")));
        const auto result = app.confirm(preview);
        QVERIFY(!result.ok);
        QVERIFY(result.error.contains(QStringLiteral("Fabric Loader")));

        // 原版实例没有 Fabric Loader：所选 Fabric 模组列为缺少加载器，而不是静默安装原版模组。
        const auto vanilla = app.preview(env.vanillaTarget(), {jar});
        QVERIFY2(vanilla.ok, qPrintable(vanilla.error));
        QVERIFY(vanilla.hasBlocking());
        for (const auto &entry : vanilla.entries) {
            if (entry.id == QStringLiteral("fabricloader")) {
                QCOMPARE(entry.state, QStringLiteral("missing"));
                QCOMPARE(entry.role, QStringLiteral("loader"));
                QVERIFY(entry.blocking);
                QVERIFY(entry.note.contains(QStringLiteral("Fabric Loader")));
            }
        }
        QVERIFY(!app.confirm(vanilla).ok);
    }

    void duplicateSelectionsAndSameIdVersionsAreHandled()
    {
        Env env;
        const auto a = env.temp.filePath("mod-a.jar");
        const auto aCopy = env.temp.filePath("mod-a-copy.jar");
        const auto aV2 = env.temp.filePath("mod-a-v2.jar");
        writeFile(a, jarWith(modJson(QStringLiteral("test-mod-a"), QStringLiteral("1.0.0"))));
        writeFile(aCopy, readFile(a));
        writeFile(aV2, jarWith(modJson(QStringLiteral("test-mod-a"), QStringLiteral("2.0.0"))));
        FakeSource source;
        ModDependencyApp app(source.setup(env.cacheDir));
        // 同一路径重复 + 同内容不同文件名：只处理一次。
        const auto same = app.preview(env.target(), {a, a, aCopy});
        QVERIFY2(same.ok, qPrintable(same.error));
        QCOMPARE(same.chosenMods.size(), 1);
        QVERIFY(!same.notes.isEmpty());
        QVERIFY(!same.hasBlocking());
        // 同 id 不同版本：冲突，不覆盖也不猜测选哪一个。
        const auto different = app.preview(env.target(), {a, aV2});
        QVERIFY2(different.ok, qPrintable(different.error));
        QVERIFY(different.hasBlocking());
        QCOMPARE(different.chosenMods.size(), 2);
        QCOMPARE(different.chosenMods.at(1).action, QStringLiteral("conflict"));
        QVERIFY(different.chosenMods.at(1).note.contains(QStringLiteral("test-mod-a")));
        QVERIFY(!app.confirm(different).ok);
        QVERIFY(QDir(env.modsDir).entryList(QDir::Files | QDir::Hidden).isEmpty());
    }

    void sameFileNameExistingDifferentContentIsConflict()
    {
        Env env;
        const auto existing = env.modsDir + "/appleskin.jar";
        writeFile(existing, QByteArrayLiteral("old file that must be preserved"));
        const auto oldBytes = readFile(existing);
        const auto jar = env.temp.filePath("appleskin.jar");
        writeFile(jar, appleSkinJar());
        auto source = fabricSource(env);
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {jar});
        QVERIFY2(preview.ok, qPrintable(preview.error));
        QVERIFY(preview.hasBlocking());
        QCOMPARE(preview.chosenMods.at(0).action, QStringLiteral("conflict"));
        QVERIFY(preview.chosenMods.at(0).note.contains(QStringLiteral("不会覆盖")));
        const auto result = app.confirm(preview);
        QVERIFY(!result.ok);
        QCOMPARE(readFile(existing), oldBytes);
        QCOMPARE(QDir(env.modsDir).entryList(QDir::Files | QDir::Hidden).size(), 1);
    }

    void downloadFailureOrHashMismatchLeavesModsUntouched()
    {
        Env env;
        const auto jar = env.temp.filePath("appleskin.jar");
        writeFile(jar, appleSkinJar());
        auto source = fabricSource(env);
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {jar});
        QVERIFY2(preview.ok && !preview.hasBlocking(), qPrintable(preview.error));

        // 预览已把候选 JAR 放入缓存；删掉缓存并让下载失败，确认阶段必须整体失败且不写任何文件。
        QDir(env.cacheDir + "/files").removeRecursively();
        QString apiUrl;
        for (const auto &entry : preview.entries)
            if (entry.id == QStringLiteral("fabric-api")) apiUrl = entry.url.toString();
        QVERIFY(!apiUrl.isEmpty());
        source.failDownloads.insert(apiUrl);
        ModDependencyApp failing(source.setup(env.cacheDir));
        const auto result = failing.confirm(preview);
        QVERIFY2(!result.ok, qPrintable(modDependencyInstallText(result)));
        QVERIFY2(result.error.contains(QStringLiteral("未写入任何文件")), qPrintable(result.error));
        QVERIFY(QDir(env.modsDir).entryList(QDir::Files | QDir::Hidden).isEmpty());

        // 下载内容哈希不符同样拒绝。
        source.failDownloads.clear();
        source.bodies.insert(apiUrl, QByteArrayLiteral("tampered bytes"));
        ModDependencyApp tampered(source.setup(env.cacheDir));
        const auto second = tampered.confirm(preview);
        QVERIFY(!second.ok);
        QVERIFY2(second.error.contains(QStringLiteral("SHA1")) || second.error.contains(QStringLiteral("大小")),
                 qPrintable(second.error));
        QVERIFY(QDir(env.modsDir).entryList(QDir::Files | QDir::Hidden).isEmpty());
    }

    void modrinthFailureIsReportedAsUnresolved()
    {
        Env env;
        const auto jar = env.temp.filePath("appleskin.jar");
        writeFile(jar, appleSkinJar());
        FakeSource source;
        source.failApi = true;
        source.apiError = QStringLiteral("HTTP 503");
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {jar});
        QVERIFY2(preview.ok, qPrintable(preview.error));
        QVERIFY(preview.hasBlocking());
        ModDependencyEntry api;
        for (const auto &entry : preview.entries)
            if (entry.id == QStringLiteral("fabric-api")) api = entry;
        QCOMPARE(api.state, QStringLiteral("unresolved"));
        QVERIFY(api.blocking);
        QVERIFY2(api.note.contains(QStringLiteral("Modrinth")), qPrintable(api.note));
        QVERIFY(!app.confirm(preview).ok);
    }

    void nestedModulesAndBreaksAreResolved()
    {
        Env env;
        // Fabric API 夹具的声明包含 53 个嵌套模块；这里只放一个，另加一个只依赖该模块的模组。
        const auto nested = nestedJarFile(
            QStringLiteral("fabric-api-base-0.92.13.jar"),
            modJson(QStringLiteral("fabric-api-base"), QStringLiteral("0.4.32+1802ada577")));
        const auto apiJar = fabricApiJar(nested);
        auto source = fabricSource(env, apiJar);
        const auto jar = env.temp.filePath("submodule-mod.jar");
        writeFile(jar, jarWith(modJson(QStringLiteral("submodule-mod"), QStringLiteral("1.0.0"),
                                       QJsonObject{{QStringLiteral("fabric-api"), QStringLiteral("*")},
                                                   {QStringLiteral("fabric-api-base"), QStringLiteral(">=0.4")}})));
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {jar});
        QVERIFY2(preview.ok && !preview.hasBlocking(), qPrintable(preview.error));
        QMap<QString, ModDependencyEntry> byId;
        for (const auto &entry : preview.entries) byId.insert(entry.id, entry);
        QCOMPARE(byId.value(QStringLiteral("fabric-api")).state, QStringLiteral("missing"));
        QVERIFY(byId.value(QStringLiteral("fabric-api")).verifyAtConfirm);
        // 预览没有下载候选 JAR，没有明确子模块依据时保守列为待核实，不冒充已满足。
        QCOMPARE(byId.value(QStringLiteral("fabric-api-base")).state, QStringLiteral("verify"));
        QCOMPARE(byId.value(QStringLiteral("fabric-api-base")).blocking, false);
        QVERIFY(byId.value(QStringLiteral("fabric-api-base")).verifyAtConfirm);
        QVERIFY(byId.value(QStringLiteral("fabric-api-base")).note.contains(QStringLiteral("未下载")));
        QCOMPARE(preview.pendingVerificationCount(), 2);
        QCOMPARE(preview.dependenciesToDownload(), 1);
        QVERIFY(preview.installable());
        QCOMPARE(source.downloadRequests, 0);
        const auto result = app.confirm(preview);
        QVERIFY2(result.ok, qPrintable(result.error));
        QCOMPARE(result.added, 2);
        QCOMPARE(result.downloaded, 1);
        QCOMPARE(source.downloadRequests, 1);

        // breaks：同时添加两个声明不兼容的模组时列出双方并阻止，不写文件。
        Env env2;
        const auto first = env2.temp.filePath("first.jar");
        const auto second = env2.temp.filePath("second.jar");
        writeFile(first, jarWith(modJson(QStringLiteral("first-mod"), QStringLiteral("1.0.0"), {},
                                         QJsonObject{{QStringLiteral("second-mod"), QStringLiteral("*")}})));
        writeFile(second, jarWith(modJson(QStringLiteral("second-mod"), QStringLiteral("1.0.0"))));
        FakeSource source2;
        ModDependencyApp app2(source2.setup(env2.cacheDir));
        const auto conflict = app2.preview(env2.target(), {first, second});
        QVERIFY2(conflict.ok, qPrintable(conflict.error));
        QVERIFY(conflict.hasBlocking());
        bool foundConflict = false;
        for (const auto &entry : conflict.entries) {
            if (entry.role == QStringLiteral("conflict") && entry.id == QStringLiteral("second-mod")) {
                foundConflict = true;
                QCOMPARE(entry.state, QStringLiteral("conflict"));
                QVERIFY(entry.blocking);
                QVERIFY(entry.requiredBy.contains(QStringLiteral("first-mod")));
            }
        }
        QVERIFY(foundConflict);
        QVERIFY(!app2.confirm(conflict).ok);
        QVERIFY(QDir(env2.modsDir).entryList(QDir::Files | QDir::Hidden).isEmpty());
    }

    void sourceLockGatesModrinthAndAllowsExistingLocalFiles()
    {
        Env env;
        const auto jar = env.temp.filePath("appleskin.jar");
        writeFile(jar, appleSkinJar());
        auto source = fabricSource(env);
        const auto lockedPolicy = DownloadSourcePolicy::locked(DownloadSource::BmclApi);
        ModDependencyApp locked(source.setup(env.cacheDir, lockedPolicy));
        const auto blocked = locked.preview(env.target(), {jar});
        QVERIFY2(blocked.ok, qPrintable(blocked.error));
        QVERIFY(blocked.hasBlocking());
        ModDependencyEntry api;
        for (const auto &entry : blocked.entries)
            if (entry.id == QStringLiteral("fabric-api")) api = entry;
        QCOMPARE(api.state, QStringLiteral("blocked"));
        QVERIFY(api.blocking);
        QVERIFY2(api.note.contains(QStringLiteral("BMCLAPI")), qPrintable(api.note));
        QVERIFY2(api.note.contains(QStringLiteral("不会静默")), qPrintable(api.note));
        // 锁定时不会向 Modrinth 发出任何请求，也不会写入文件。
        QCOMPARE(source.apiRequests, 0);
        QCOMPARE(source.downloadRequests, 0);
        const auto blockedInstall = locked.confirm(blocked);
        QVERIFY(!blockedInstall.ok);
        QVERIFY(blockedInstall.error.contains(QStringLiteral("不会静默")));
        QVERIFY(QDir(env.modsDir).entryList(QDir::Files | QDir::Hidden).isEmpty());

        // 手动放置到实例 mods 目录的有效 Fabric API 属于本地补件，锁定时仍可复用。
        writeFile(env.modsDir + "/fabric-api-0.92.13+1.20.1.jar", fabricApiJar());
        const auto local = locked.preview(env.target(), {jar});
        QVERIFY2(local.ok, qPrintable(local.error));
        QVERIFY(!local.hasBlocking());
        QCOMPARE(source.apiRequests, 0);
        QCOMPARE(source.downloadRequests, 0);
        for (const auto &entry : local.entries) {
            if (entry.id == QStringLiteral("fabric-api"))
                QCOMPARE(entry.state, QStringLiteral("satisfied"));
        }
        const auto localInstall = locked.confirm(local);
        QVERIFY2(localInstall.ok, qPrintable(localInstall.error));
        QVERIFY(QFileInfo(env.modsDir + "/appleskin.jar").isFile());

        // 自动模式与「仅官方源」允许从官方 Modrinth 项目取得 Fabric API。
        Env env2;
        const auto jar2 = env2.temp.filePath("appleskin.jar");
        writeFile(jar2, appleSkinJar());
        auto source2 = fabricSource(env2);
        ModDependencyApp official(source2.setup(
            env2.cacheDir, DownloadSourcePolicy::locked(DownloadSource::Official)));
        const auto allowed = official.preview(env2.target(), {jar2});
        QVERIFY2(allowed.ok, qPrintable(allowed.error));
        QVERIFY(!allowed.hasBlocking());
        QCOMPARE(source2.apiRequests, 1);
    }

    void interruptedDownloadResumesWithValidatorAndPublishesVerifiedCache()
    {
        Env env;
        const auto jar = env.temp.filePath("appleskin.jar");
        writeFile(jar, appleSkinJar());
        auto source = fabricSource(env);
        source.interruptOnce = true;
        source.interruptAt = 1024;
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {jar});
        QVERIFY2(preview.ok && !preview.hasBlocking(), qPrintable(preview.error));
        QCOMPARE(source.downloadRequests, 0);  // 预览不下载 JAR
        QVERIFY(!QFileInfo::exists(env.cacheDir + "/files"));
        // 确认才获取选中的候选：第一次请求在 1024 字节后中断，第二次带 Range 与 If-Range validator 续传。
        const auto result = app.confirm(preview);
        QVERIFY2(result.ok, qPrintable(result.error));
        QCOMPARE(source.downloadRequests, 2);
        QCOMPARE(source.resumes.size(), 2);
        QCOMPARE(source.resumes.at(0).offset, qint64(0));
        QVERIFY(source.resumes.at(0).validator.isEmpty());
        QCOMPARE(source.resumes.at(1).offset, qint64(1024));
        QCOMPARE(source.resumes.at(1).validator, QByteArray("etag-resume-1"));
        // 缓存只发布通过 SHA1/大小核对的完整 JAR，不留下 .part / .validator。
        const auto cacheFiles = QDir(env.cacheDir + "/files").entryList(QDir::Files | QDir::Hidden);
        QCOMPARE(cacheFiles.size(), 1);
        QVERIFY(cacheFiles.first().endsWith(QStringLiteral(".jar")));
        QCOMPARE(readFile(env.cacheDir + "/files/" + cacheFiles.first()), fabricApiJar());
        QCOMPARE(result.added, 2);
        QCOMPARE(result.downloaded, 1);
        QCOMPARE(readFile(env.modsDir + "/fabric-api-0.92.13+1.20.1.jar"), fabricApiJar());
    }

    void previewNeverDownloadsJarsAndConfirmFetchesOnlyTheSelectedCandidate()
    {
        Env env;
        const auto jar = env.temp.filePath("appleskin.jar");
        writeFile(jar, appleSkinJar());
        auto source = fabricSource(env);
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {jar});
        QVERIFY2(preview.ok && !preview.hasBlocking(), qPrintable(preview.error));
        // 官方版本列表有 29 个候选；预览只做元数据查询，不下载任何 JAR。
        QCOMPARE(source.apiRequests, 1);
        QCOMPARE(source.downloadRequests, 0);
        QVERIFY(!QFileInfo::exists(env.cacheDir + "/files"));
        ModDependencyEntry api;
        for (const auto &entry : preview.entries)
            if (entry.id == QStringLiteral("fabric-api")) api = entry;
        QCOMPARE(api.state, QStringLiteral("missing"));
        QVERIFY(api.installable);
        QVERIFY(api.verifyAtConfirm);
        QCOMPARE(api.version, QStringLiteral("0.92.13+1.20.1"));
        QCOMPARE(api.fileName, QStringLiteral("fabric-api-0.92.13+1.20.1.jar"));
        QCOMPARE(api.sha1, sha1(fabricApiJar()));
        QCOMPARE(api.size, fabricApiJar().size());
        QVERIFY2(api.note.contains(QStringLiteral("未下载 JAR")), qPrintable(api.note));
        QVERIFY2(api.note.contains(QStringLiteral("全部通过才写入实例")), qPrintable(api.note));
        const auto text = modDependencyPreviewText(preview);
        QVERIFY2(text.contains(QStringLiteral("待安装前核对")), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("预览不下载 JAR")), qPrintable(text));

        // 确认只获取预览选定的这一个候选，校验声明后才写入实例。
        const auto result = app.confirm(preview);
        QVERIFY2(result.ok, qPrintable(result.error));
        QCOMPARE(source.downloadRequests, 1);
        QCOMPARE(result.added, 2);
        QCOMPARE(result.downloaded, 1);
        QVERIFY(QFileInfo(env.modsDir + "/appleskin.jar").isFile());
        QVERIFY(QFileInfo(env.modsDir + "/fabric-api-0.92.13+1.20.1.jar").isFile());
    }

    void confirmRejectsBadCandidateDeclarationIdentityAndConflicts()
    {
        struct Case {
            QString name;
            QByteArray metadata;
            QString expectedError;
        };
        const QJsonObject goodDepends{
            {QStringLiteral("fabricloader"), QStringLiteral(">=0.16.10")},
            {QStringLiteral("java"), QStringLiteral(">=17")},
            {QStringLiteral("minecraft"), QStringLiteral(">=1.20 <1.20.2-")},
        };
        QJsonObject badLoader = goodDepends;
        badLoader.insert(QStringLiteral("fabricloader"), QStringLiteral(">=0.99.0"));
        QJsonObject extraDependency = goodDepends;
        extraDependency.insert(QStringLiteral("some-missing-lib"), QStringLiteral("*"));
        QJsonObject breaksObject;
        breaksObject.insert(QStringLiteral("schemaVersion"), 1);
        breaksObject.insert(QStringLiteral("id"), QStringLiteral("fabric-api"));
        breaksObject.insert(QStringLiteral("name"), QStringLiteral("Fabric API"));
        breaksObject.insert(QStringLiteral("version"), QStringLiteral("0.92.13+1.20.1"));
        breaksObject.insert(QStringLiteral("depends"), goodDepends);
        breaksObject.insert(QStringLiteral("breaks"),
                            QJsonObject{{QStringLiteral("appleskin"), QStringLiteral("*")}});
        const QVector<Case> cases{
            {QStringLiteral("错误包身份"),
             modJson(QStringLiteral("not-fabric"), QStringLiteral("0.92.13+1.20.1"), goodDepends),
             QStringLiteral("包身份")},
            {QStringLiteral("内部加载器声明不符"),
             modJson(QStringLiteral("fabric-api"), QStringLiteral("0.92.13+1.20.1"), badLoader),
             QStringLiteral("内部声明")},
            {QStringLiteral("缺少必要依赖"),
             modJson(QStringLiteral("fabric-api"), QStringLiteral("0.92.13+1.20.1"), extraDependency),
             QStringLiteral("还依赖未满足")},
            {QStringLiteral("声明与所选模组不兼容"),
             QJsonDocument(breaksObject).toJson(QJsonDocument::Compact),
             QStringLiteral("不兼容")},
        };
        for (const auto &testCase : cases) {
            Env env;
            const auto keep = env.modsDir + "/keep-existing.jar";
            writeFile(keep, QByteArrayLiteral("original file that must survive"));
            const auto keepBytes = readFile(keep);
            const auto apple = env.temp.filePath("appleskin.jar");
            writeFile(apple, appleSkinJar());
            auto badJar = jarWith(testCase.metadata);
            auto source = fabricSource(env, badJar);
            ModDependencyApp app(source.setup(env.cacheDir));
            const auto preview = app.preview(env.target(), {apple});
            QVERIFY2(preview.ok, qPrintable(testCase.name + QStringLiteral("：") + preview.error));
            // 预览只按 Modrinth 元数据选择，不知道 JAR 内部声明有误，因此不阻塞。
            QVERIFY2(!preview.hasBlocking(), qPrintable(testCase.name + QStringLiteral("：") + modDependencyPreviewText(preview)));
            const auto result = app.confirm(preview);
            QVERIFY2(!result.ok, qPrintable(testCase.name));
            QVERIFY2(result.error.contains(testCase.expectedError),
                     qPrintable(testCase.name + QStringLiteral("：") + result.error));
            QVERIFY2(result.error.contains(QStringLiteral("未写入任何文件")),
                     qPrintable(testCase.name + QStringLiteral("：") + result.error));
            QCOMPARE(source.downloadRequests, 1);  // 只取得选中的一个候选，不回头下载其它版本
            // 原有文件保留，未写入所选模组或候选 JAR；坏缓存不留下。
            QCOMPARE(readFile(keep), keepBytes);
            QCOMPARE(QDir(env.modsDir).entryList(QDir::Files | QDir::Hidden),
                     QStringList{QStringLiteral("keep-existing.jar")});
            QVERIFY(QDir(env.cacheDir + "/files").entryList(QDir::Files | QDir::Hidden).isEmpty());
        }
    }

    void unverifiedSubmoduleWithoutCandidateEvidenceBlocksConfirm()
    {
        Env env;
        const auto keep = env.modsDir + "/keep-existing.jar";
        writeFile(keep, QByteArrayLiteral("original file that must survive"));
        const auto keepBytes = readFile(keep);
        // 候选 JAR 没有内嵌 fabric-api-base，预览只能保守列为待核实，确认后核对失败。
        auto source = fabricSource(env, fabricApiJar());
        const auto jar = env.temp.filePath("submodule-mod.jar");
        writeFile(jar, jarWith(modJson(QStringLiteral("submodule-mod"), QStringLiteral("1.0.0"),
                                       QJsonObject{{QStringLiteral("fabric-api"), QStringLiteral("*")},
                                                   {QStringLiteral("fabric-api-base"), QStringLiteral(">=0.4")}})));
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {jar});
        QVERIFY2(preview.ok, qPrintable(preview.error));
        QVERIFY(!preview.hasBlocking());
        ModDependencyEntry base;
        for (const auto &entry : preview.entries)
            if (entry.id == QStringLiteral("fabric-api-base")) base = entry;
        QCOMPARE(base.state, QStringLiteral("verify"));
        QVERIFY(base.verifyAtConfirm);
        QCOMPARE(base.blocking, false);
        const auto result = app.confirm(preview);
        QVERIFY(!result.ok);
        QVERIFY2(result.error.contains(QStringLiteral("无法核实待定依赖")), qPrintable(result.error));
        QVERIFY2(result.error.contains(QStringLiteral("fabric-api-base")), qPrintable(result.error));
        QCOMPARE(source.downloadRequests, 1);
        QCOMPARE(readFile(keep), keepBytes);
        QCOMPARE(QDir(env.modsDir).entryList(QDir::Files | QDir::Hidden),
                 QStringList{QStringLiteral("keep-existing.jar")});
        QVERIFY(QDir(env.cacheDir + "/files").entryList(QDir::Files | QDir::Hidden).isEmpty());
    }

    void previewReadsVerifiedLocalCacheAndResolvesSubmoduleWithoutDownload()
    {
        Env env;
        // 本地已有通过 SHA1/大小核对的完整候选缓存（含内嵌模块）；预览读取它，不访问下载。
        const auto nested = nestedJarFile(
            QStringLiteral("fabric-api-base-0.92.13.jar"),
            modJson(QStringLiteral("fabric-api-base"), QStringLiteral("0.4.32+1802ada577")));
        const auto apiJar = fabricApiJar(nested);
        const auto cachedPath = env.cacheDir + "/files/" + sha1(apiJar) + ".jar";
        writeFile(cachedPath, apiJar);
        auto source = fabricSource(env, apiJar);
        const auto jar = env.temp.filePath("submodule-mod.jar");
        writeFile(jar, jarWith(modJson(QStringLiteral("submodule-mod"), QStringLiteral("1.0.0"),
                                       QJsonObject{{QStringLiteral("fabric-api"), QStringLiteral("*")},
                                                   {QStringLiteral("fabric-api-base"), QStringLiteral(">=0.4")}})));
        ModDependencyApp app(source.setup(env.cacheDir));
        const auto preview = app.preview(env.target(), {jar});
        QVERIFY2(preview.ok && !preview.hasBlocking(), qPrintable(preview.error));
        QCOMPARE(source.downloadRequests, 0);
        QMap<QString, ModDependencyEntry> byId;
        for (const auto &entry : preview.entries) byId.insert(entry.id, entry);
        QVERIFY(byId.value(QStringLiteral("fabric-api")).note.contains(QStringLiteral("本地已验证缓存")));
        QCOMPARE(byId.value(QStringLiteral("fabric-api-base")).state, QStringLiteral("satisfied"));
        QCOMPARE(byId.value(QStringLiteral("fabric-api-base")).version,
                 QStringLiteral("0.4.32+1802ada577"));
        const auto result = app.confirm(preview);
        QVERIFY2(result.ok, qPrintable(result.error));
        QCOMPARE(source.downloadRequests, 0);
        QCOMPARE(result.added, 2);
        QCOMPARE(readFile(env.modsDir + "/fabric-api-0.92.13+1.20.1.jar"), apiJar);
    }

    void invalidTargetIsReportedBeforeScanning()
    {
        ModDependencyApp app;
        ModDependencyTarget target;
        const auto empty = app.preview(target, {QStringLiteral("/tmp/x.jar")});
        QVERIFY(!empty.ok);
        QVERIFY(!empty.error.isEmpty());
        QVERIFY(!app.confirm(empty).ok);

        Env env;
        auto target2 = env.target();
        target2.versionDirectory = env.temp.filePath("missing-version");
        const auto bad = app.preview(target2, {QStringLiteral("/tmp/x.jar")});
        QVERIFY(!bad.ok);
        QVERIFY2(bad.error.contains(QStringLiteral("版本")), qPrintable(bad.error));

        auto target3 = env.target();
        target3.modsDirectory.clear();
        const auto noMods = app.preview(target3, {QStringLiteral("/tmp/x.jar")});
        QVERIFY(!noMods.ok);
        QVERIFY2(noMods.error.contains(QStringLiteral("mods")), qPrintable(noMods.error));
    }
};

QTEST_MAIN(ModDepsTests)
#include "tst_moddeps.moc"
