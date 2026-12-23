// 工单 28：OptiFine 组合安装与冲突拦截的统一入口测试。
// 兼容/冲突/依据不足/手动接续都经过同一个公开安装入口与同一套发布方依据；
// 不联网、不启动真实安装器（Forge 安装器注入假实现；OptiFine 使用按官方布局
// 生成的合成安装包夹具，不含任何上游二进制）。
#include "catalog.h"
#include "forgeinstall.h"
#include "forgemeta.h"
#include "install.h"
#include "java.h"
#include "loader.h"
#include "neoforgeinstall.h"
#include "neoforgemeta.h"
#include "optifinecompat.h"
#include "optifineinstall.h"
#include "optifinemeta.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

namespace {

QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

void writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("测试文件写入失败");
}

QByteArray digest(const QByteArray &data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex();
}

QByteArray optifineFixture(const QString &name)
{
    return readFile(QStringLiteral(FIXTURES "/optifine/") + name);
}

QByteArray forgeFixture(const QString &name)
{
    return readFile(QStringLiteral(FIXTURES "/forge/") + name);
}

QString syntheticI6Path()
{
    return QStringLiteral(FIXTURES "/optifine/OptiFine_1.20.1_HD_U_I6.synthetic.jar");
}

QString syntheticI5Path()
{
    return QStringLiteral(FIXTURES "/optifine/OptiFine_1.20.1_HD_U_I5.synthetic.jar");
}

QString syntheticPreviewPath()
{
    return QStringLiteral(FIXTURES "/optifine/OptiFine_1.20.2_HD_U_I7_pre1.synthetic.jar");
}

QByteArray syntheticLibraryBytes()
{
    return readFile(QStringLiteral(FIXTURES
                                   "/optifine/OptiFine-1.20.1_HD_U_I6.library.synthetic.jar"));
}

QString makeFakeJava(const QTemporaryDir &temp, int major = 17)
{
    const auto home = QDir(temp.path()).filePath(QStringLiteral("java"));
    const auto bin = QDir(home).filePath(QStringLiteral("bin"));
    QDir().mkpath(bin);
#ifdef Q_OS_WIN
    const auto executable = QDir(bin).filePath(QStringLiteral("java.exe"));
#else
    const auto executable = QDir(bin).filePath(QStringLiteral("java"));
#endif
    writeFile(executable, QByteArrayLiteral("#!/bin/sh\nexit 0\n"));
    QFile::setPermissions(executable, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner
                                          | QFile::ReadGroup | QFile::ExeGroup | QFile::ReadOther
                                          | QFile::ExeOther);
    writeFile(QDir(home).filePath(QStringLiteral("release")),
              QByteArrayLiteral("JAVA_VERSION=\"") + QByteArray::number(major)
                  + QByteArrayLiteral(".0.21.1\"\nOS_ARCH=\"x86_64\"\n"));
    return executable;
}

// 与原版 1.20.1 一致的最小准备状态：版本描述、客户端 jar 与既有实例数据。
bool writeVanillaRoot(const QString &root, const QByteArray &jarBytes = QByteArrayLiteral("vanilla client jar"))
{
    QJsonObject client{{QStringLiteral("sha1"), QString::fromLatin1(digest(jarBytes))},
                       {QStringLiteral("size"), jarBytes.size()}};
    const QJsonObject json{
        {QStringLiteral("id"), QStringLiteral("1.20.1")},
        {QStringLiteral("type"), QStringLiteral("release")},
        {QStringLiteral("mainClass"), QStringLiteral("net.minecraft.client.main.Main")},
        {QStringLiteral("downloads"), QJsonObject{{QStringLiteral("client"), client}}},
        {QStringLiteral("libraries"), QJsonArray{}},
        {QStringLiteral("arguments"),
         QJsonObject{{QStringLiteral("game"), QJsonArray{}},
                     {QStringLiteral("jvm"), QJsonArray{}}}},
        {QStringLiteral("javaVersion"),
         QJsonObject{{QStringLiteral("component"), QStringLiteral("java-runtime-gamma")},
                     {QStringLiteral("majorVersion"), 17}}},
    };
    writeFile(QDir(root).filePath(QStringLiteral("versions/1.20.1/1.20.1.json")),
              QJsonDocument(json).toJson(QJsonDocument::Indented));
    writeFile(QDir(root).filePath(QStringLiteral("versions/1.20.1/1.20.1.jar")), jarBytes);
    return true;
}

// 假 Forge 安装器：写出与官方安装器相同形状的版本描述与依赖库，不启动进程。
struct ForgeFakeInstaller {
    QString mavenVersion = QStringLiteral("1.20.1-47.2.18");
    QString profileId = QStringLiteral("1.20.1-forge-47.2.18");
    QString libraryPath = QStringLiteral(
        "net/minecraftforge/forge/1.20.1-47.2.18/forge-1.20.1-47.2.18-universal.jar");
    QByteArray library = QByteArrayLiteral("forge universal jar bytes");
    QString installerJar;
    QString java;
    int calls = 0;
    int exitCode = 0;

    QJsonObject profile() const
    {
        const QJsonObject artifact{
            {QStringLiteral("path"), libraryPath},
            {QStringLiteral("sha1"), QString::fromLatin1(digest(library))},
            {QStringLiteral("size"), library.size()},
            {QStringLiteral("url"), QStringLiteral("https://maven.minecraftforge.net/") + libraryPath}};
        const QJsonObject entry{
            {QStringLiteral("name"), QStringLiteral("net.minecraftforge:forge:") + mavenVersion},
            {QStringLiteral("downloads"), QJsonObject{{QStringLiteral("artifact"), artifact}}}};
        return QJsonObject{
            {QStringLiteral("id"), profileId},
            {QStringLiteral("inheritsFrom"), QStringLiteral("1.20.1")},
            {QStringLiteral("type"), QStringLiteral("release")},
            {QStringLiteral("mainClass"), QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher")},
            {QStringLiteral("arguments"),
             QJsonObject{{QStringLiteral("game"), QJsonArray{}},
                         {QStringLiteral("jvm"), QJsonArray{}}}},
            {QStringLiteral("libraries"), QJsonArray{entry}},
        };
    }

    ForgeInstallerRunner runner()
    {
        return [this](const QString &javaExecutable, const QString &jar, const QString &staging,
                      const QStringList &extraArguments,
                      const std::function<void(const QString &)> &phase) -> ForgeInstallerRun {
            ++calls;
            java = javaExecutable;
            installerJar = jar;
            if (phase) phase(QStringLiteral("正在运行官方安装器…"));
            writeFile(QDir(staging).filePath(QStringLiteral("libraries/") + libraryPath), library);
            writeFile(QDir(staging).filePath(QStringLiteral("versions/") + profileId + '/'
                                             + profileId + QStringLiteral(".json")),
                      QJsonDocument(profile()).toJson(QJsonDocument::Indented));
            ForgeInstallerRun run;
            run.arguments = QStringList{QStringLiteral("--installClient"), staging}
                            + extraArguments;
            run.output = QByteArrayLiteral("fake installer finished");
            run.exitCode = exitCode;
            return run;
        };
    }
};

// 假 OptiFine 官方安装器：按官方安装器写出的结构生成独立版本目录、已打补丁的 OptiFine
// 库与 launchwrapper 库；不启动进程，不包含任何上游字节。
struct OptiFineFakeInstaller {
    int calls = 0;
    OptiFineInstallerRun run;
    int exitCode = 0;

    OptiFineInstallerRunner runner()
    {
        return [this](const OptiFineInstallerInvocation &invocation,
                      const std::function<void(const QString &)> &) -> OptiFineInstallerRun {
            ++calls;
            const QDir mc(invocation.minecraftDirectory);
            const auto id = QStringLiteral("1.20.1-OptiFine_HD_U_I6");
            QDir().mkpath(mc.filePath(QStringLiteral("versions/") + id));
            const QJsonObject profile{
                {QStringLiteral("id"), id},
                {QStringLiteral("inheritsFrom"), QStringLiteral("1.20.1")},
                {QStringLiteral("type"), QStringLiteral("release")},
                {QStringLiteral("mainClass"), QStringLiteral("net.minecraft.launchwrapper.Launch")},
                {QStringLiteral("libraries"),
                 QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("optifine:OptiFine:1.20.1_HD_U_I6")}},
                            QJsonObject{{QStringLiteral("name"), QStringLiteral("optifine:launchwrapper-of:2.3")}}}},
                {QStringLiteral("arguments"),
                 QJsonObject{{QStringLiteral("game"),
                              QJsonArray{QStringLiteral("--tweakClass"),
                                         QStringLiteral("optifine.OptiFineTweaker")}},
                             {QStringLiteral("jvm"), QJsonArray{}}}},
            };
            writeFile(mc.filePath(QStringLiteral("versions/") + id + '/' + id + QStringLiteral(".json")),
                      QJsonDocument(profile).toJson(QJsonDocument::Indented));
            QFile::copy(mc.filePath(QStringLiteral("versions/1.20.1/1.20.1.jar")),
                        mc.filePath(QStringLiteral("versions/") + id + '/' + id + QStringLiteral(".jar")));
            writeFile(mc.filePath(QStringLiteral("libraries/optifine/OptiFine/1.20.1_HD_U_I6/"
                                                 "OptiFine-1.20.1_HD_U_I6.jar")),
                      syntheticLibraryBytes());
            writeFile(mc.filePath(QStringLiteral("libraries/optifine/launchwrapper-of/2.3/"
                                                 "launchwrapper-of-2.3.jar")),
                      optifineFixture(QStringLiteral("launchwrapper-of-2.3.synthetic.jar")));
            writeFile(mc.filePath(QStringLiteral("launcher_profiles.json")),
                      QByteArrayLiteral("{\"profiles\":{},\"settings\":{},\"version\":3}\n"));
            OptiFineInstallerRun result;
            result.exitCode = exitCode;
            result.output = QByteArrayLiteral("fake OptiFine installer finished");
            return result;
        };
    }
};

// 统一入口的一次完整安装所需的最小原始游戏：版本描述、依赖库、资源与 Forge 元数据。
struct InstallSample {
    QTemporaryDir temp;
    QString gameRoot = temp.filePath(QStringLiteral("managed"));
    QString java = makeFakeJava(temp);
    CatalogVersion version;
    QHash<QString, QByteArray> fetchBodies;
    QHash<QString, QByteArray> downloadBodies;
    mutable int fetchCalls = 0;
    mutable int downloadCalls = 0;
    QString clientUrl;
    QString libraryUrl;
    QString assetUrl;

    explicit InstallSample(const QString &gameVersion = QStringLiteral("1.20.1"))
    {
        const QByteArray clientBytes = "client-bytes";
        const QByteArray libraryBytes = "library-bytes";
        const QByteArray assetBytes = "asset-bytes";
        const auto clientSha = QString::fromLatin1(digest(clientBytes));
        const auto librarySha = QString::fromLatin1(digest(libraryBytes));
        const auto assetSha = QString::fromLatin1(digest(assetBytes));
        const auto assetDir = assetSha.left(2);
        const auto indexBody = QJsonDocument(QJsonObject{
            {QStringLiteral("objects"),
             QJsonObject{{QStringLiteral("sound/test.ogg"),
                          QJsonObject{{QStringLiteral("hash"), assetSha},
                                      {QStringLiteral("size"), assetBytes.size()}}}}}}).toJson();
        const auto indexSha = QString::fromLatin1(digest(indexBody));
        clientUrl = QStringLiteral("https://piston-data.mojang.com/v1/objects/c/client.jar");
        libraryUrl = QStringLiteral("https://libraries.minecraft.net/a/b/1/b-1.jar");
        const auto indexUrl =
            QStringLiteral("https://piston-meta.mojang.com/v1/packages/i/5.json");
        const auto versionUrl =
            QStringLiteral("https://piston-meta.mojang.com/v1/packages/v/%1.json").arg(gameVersion);
        assetUrl = QStringLiteral("https://resources.download.minecraft.net/%1/%2")
                       .arg(assetDir, assetSha);
        const auto versionBody = QJsonDocument(QJsonObject{
            {QStringLiteral("id"), gameVersion},
            {QStringLiteral("type"), QStringLiteral("release")},
            {QStringLiteral("mainClass"), QStringLiteral("net.minecraft.client.main.Main")},
            {QStringLiteral("javaVersion"), QJsonObject{{QStringLiteral("majorVersion"), 17}}},
            {QStringLiteral("arguments"),
             QJsonObject{{QStringLiteral("game"), QJsonArray{}},
                         {QStringLiteral("jvm"), QJsonArray{}}}},
            {QStringLiteral("downloads"),
             QJsonObject{{QStringLiteral("client"),
                          QJsonObject{{QStringLiteral("url"), clientUrl},
                                      {QStringLiteral("sha1"), clientSha},
                                      {QStringLiteral("size"), clientBytes.size()}}}}},
            {QStringLiteral("libraries"),
             QJsonArray{QJsonObject{
                 {QStringLiteral("name"), QStringLiteral("a:b:1")},
                 {QStringLiteral("downloads"),
                  QJsonObject{{QStringLiteral("artifact"),
                               QJsonObject{{QStringLiteral("path"), QStringLiteral("a/b/1/b-1.jar")},
                                           {QStringLiteral("url"), libraryUrl},
                                           {QStringLiteral("sha1"), librarySha},
                                           {QStringLiteral("size"), libraryBytes.size()}}}}}}}},
            {QStringLiteral("assetIndex"),
             QJsonObject{{QStringLiteral("id"), QStringLiteral("5")},
                         {QStringLiteral("url"), indexUrl},
                         {QStringLiteral("sha1"), indexSha},
                         {QStringLiteral("size"), indexBody.size()}}},
        }).toJson();
        version.id = gameVersion;
        version.type = QStringLiteral("release");
        version.url = QUrl(versionUrl);
        version.sha1 = QString::fromLatin1(digest(versionBody));
        fetchBodies.insert(versionUrl, versionBody);
        fetchBodies.insert(indexUrl, indexBody);
        fetchBodies.insert(forgeMavenMetadataUrl().toString(),
                           forgeFixture(QStringLiteral("maven-metadata-optifine.xml")));
        fetchBodies.insert(forgePromotionsUrl().toString(),
                           forgeFixture(QStringLiteral("promotions_slim.json")));
        downloadBodies.insert(clientUrl, clientBytes);
        downloadBodies.insert(libraryUrl, libraryBytes);
        downloadBodies.insert(assetUrl, assetBytes);
        for (const auto &maven : {QStringLiteral("1.20.1-47.2.18"),
                                  QStringLiteral("1.20.1-47.4.32"),
                                  QStringLiteral("1.20.2-48.1.0")}) {
            const auto url = forgeInstallerUrl(maven);
            const auto body = QByteArrayLiteral("forge installer bytes for ") + maven.toLatin1();
            downloadBodies.insert(url.toString(), body);
            fetchBodies.insert(url.toString() + QStringLiteral(".sha1"),
                               digest(body) + '\n');
        }
    }

    CatalogFetch fetch() const
    {
        return [this](const QUrl &url, QByteArray *body, QString *error) {
            ++fetchCalls;
            if (!fetchBodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = fetchBodies.value(url.toString());
            return true;
        };
    }

    DownloadFetch download() const
    {
        return [this](const QUrl &url, const DownloadResume &resume, DownloadResponse *response,
                      QString *error) {
            ++downloadCalls;
            if (!downloadBodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            const auto content = downloadBodies.value(url.toString());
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

    InstallRequest request(const QString &forgeBuild, const QString &optiFineBuild,
                           const QString &packagePath) const
    {
        InstallRequest request;
        request.version = version;
        request.cache = CatalogCache{temp.filePath(QStringLiteral("catalog"))};
        request.fetch = fetch();
        request.download = download();
        request.source = DownloadSource::Official;
        request.gameRoot = gameRoot;
        request.javaRoot = temp.filePath(QStringLiteral("java-root"));
        request.systemJava = java;
        request.loader.kind = LoaderKind::Forge;
        request.loader.build = forgeBuild;
        request.optifine.enabled = true;
        request.optifine.build = optiFineBuild;
        request.optifine.packagePath = packagePath;
        return request;
    }

    static InstallResult run(InstallRequest request, ForgeFakeInstaller *installer)
    {
        request.forgeInstaller = installer->runner();
        auto future = installVersion(request);
        future.waitForFinished();
        return future.result();
    }
};

// 已就绪的 NeoForge 47.1.56（1.20.1）：组合安装的 Forge 兼容路径会直接复用；
// 同时提供官方 Maven 元数据与安装器 SHA1 sidecar，供加载器解析使用。
void prepareReadyNeoForge(InstallSample &sample)
{
    const auto profileId = QStringLiteral("1.20.1-forge-47.1.56");
    const QByteArray library = QByteArrayLiteral("ready neoforge library bytes");
    const auto libraryPath = QStringLiteral(
        "net/neoforged/forge/1.20.1-47.1.56/forge-1.20.1-47.1.56-universal.jar");
    writeFile(sample.gameRoot + QStringLiteral("/libraries/") + libraryPath, library);
    const QJsonObject artifact{
        {QStringLiteral("path"), libraryPath},
        {QStringLiteral("sha1"), QString::fromLatin1(digest(library))},
        {QStringLiteral("size"), library.size()},
        {QStringLiteral("url"), QStringLiteral("https://maven.neoforged.net/releases/") + libraryPath}};
    const QJsonObject profile{
        {QStringLiteral("id"), profileId},
        {QStringLiteral("inheritsFrom"), QStringLiteral("1.20.1")},
        {QStringLiteral("type"), QStringLiteral("release")},
        {QStringLiteral("mainClass"), QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher")},
        {QStringLiteral("arguments"),
         QJsonObject{{QStringLiteral("game"), QJsonArray{}}, {QStringLiteral("jvm"), QJsonArray{}}}},
        {QStringLiteral("libraries"),
         QJsonArray{QJsonObject{{QStringLiteral("name"),
                                 QStringLiteral("net.neoforged:forge:1.20.1-47.1.56")},
                                {QStringLiteral("downloads"),
                                 QJsonObject{{QStringLiteral("artifact"), artifact}}}}}},
    };
    writeFile(sample.gameRoot + QStringLiteral("/versions/") + profileId + '/' + profileId
                  + QStringLiteral(".json"),
              QJsonDocument(profile).toJson(QJsonDocument::Indented));
    sample.fetchBodies.insert(
        neoforgeMavenMetadataUrl(QStringLiteral("1.20.1")).toString(),
        QByteArray("<metadata><versioning><versions><version>1.20.1-47.1.56</version>"
                   "</versions></versioning></metadata>"));
    sample.fetchBodies.insert(
        neoforgeInstallerUrl(QStringLiteral("1.20.1"), QStringLiteral("1.20.1-47.1.56")).toString()
            + QStringLiteral(".sha1"),
        QByteArray("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n"));
}

} // namespace

class TestOptiFineCombo : public QObject {
    Q_OBJECT

private slots:
    // 只有发布方文档记载的精确 Forge 组合放行；已知冲突与依据不足分别说明原因。
    void documentedForgePairIsExactAndOthersExplainWhyNot()
    {
        const auto i6 = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"));
        const auto i5 = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I5"));
        QVERIFY(i6.isValid());
        QVERIFY(i5.isValid());

        const auto standalone = evaluateOptiFineCombination(
            QStringLiteral("1.20.1"), QString(), QString(), i6);
        QVERIFY(standalone.installable());
        QVERIFY(standalone.summary.contains(QStringLiteral("独立安装")));
        QVERIFY(standalone.evidence.join(QStringLiteral(" ")).contains("optifine.net/downloads"));

        const auto pair = evaluateOptiFineCombination(
            QStringLiteral("1.20.1"), QStringLiteral("forge"), QStringLiteral("47.2.18"), i6);
        QVERIFY2(pair.installable(), qPrintable(pair.summary));
        QVERIFY(pair.reason.contains(QStringLiteral("47.2.18")));
        QVERIFY(pair.evidence.join(QStringLiteral(" ")).contains(
            QStringLiteral("compatible with Forge 47.2.18")));
        // Maven 风格构建号也按同一精确构建核对。
        const auto prefixed = evaluateOptiFineCombination(
            QStringLiteral("1.20.1"), QStringLiteral("forge"), QStringLiteral("1.20.1-47.2.18"), i6);
        QVERIFY(prefixed.installable());

        // 官方推荐 Forge 47.4.32 没有被 OptiFine 发布方标注为配套：不能当成兼容。
        const auto undocumented = evaluateOptiFineCombination(
            QStringLiteral("1.20.1"), QStringLiteral("forge"), QStringLiteral("47.4.32"), i6);
        QCOMPARE(undocumented.status, OptiFineCompatibilityStatus::Insufficient);
        QVERIFY(!undocumented.installable());
        QVERIFY(undocumented.summary.contains(QStringLiteral("依据不足")));
        QVERIFY(undocumented.reason.contains(QStringLiteral("47.2.18")));
        QVERIFY(undocumented.alternatives.join(QStringLiteral("；")).contains(
            QStringLiteral("Forge 47.2.18 + OptiFine HD U I6")));

        // 官方文档为 I5 标注的是 Forge 47.0.35；与 47.2.18 配对没有兼容依据，按
        // 依据不足拦截（不是"已知冲突"：发布方只写了 Forge>47.0.3 时抗锯齿被禁用，
        // 这是功能限制，官方配套的 I6+47.2.18 同样受此限制）。
        const auto undocumentedI5 = evaluateOptiFineCombination(
            QStringLiteral("1.20.1"), QStringLiteral("forge"), QStringLiteral("47.2.18"), i5);
        QCOMPARE(undocumentedI5.status, OptiFineCompatibilityStatus::Insufficient);
        QVERIFY(!undocumentedI5.installable());
        QVERIFY(undocumentedI5.reason.contains(QStringLiteral("47.0.35")));
        QVERIFY(undocumentedI5.reason.contains(QStringLiteral("抗锯齿")));
        const auto i5Alternatives = undocumentedI5.alternatives.join(QStringLiteral("；"));
        QVERIFY2(i5Alternatives.contains(QStringLiteral("Forge 47.2.18 + OptiFine HD U I6")),
                 qPrintable(i5Alternatives));
        QVERIFY2(i5Alternatives.contains(QStringLiteral("Forge 47.0.35 + OptiFine HD U I5")),
                 qPrintable(i5Alternatives));

        // 官方标注的 I6 + Forge 47.2.18 放行，但保留 Forge 高于 47.0.3 时抗锯齿被禁用的提示
        // （真实运行日志里 OptiFine Config 也打印 "Forge version above 47.0.3, antialiasing disabled"）。
        QVERIFY(pair.reason.contains(QStringLiteral("抗锯齿")));
        QVERIFY(pair.reason.contains(QStringLiteral("ELS")));

        // I5 在它自己的官方配套 Forge 47.0.35 上放行，并同样保留抗锯齿提示。
        const auto i5Pair = evaluateOptiFineCombination(
            QStringLiteral("1.20.1"), QStringLiteral("forge"), QStringLiteral("47.0.35"), i5);
        QVERIFY(i5Pair.installable());
        QVERIFY(i5Pair.reason.contains(QStringLiteral("抗锯齿")));

        // 47.0.4 高于 47.0.3 且不是文档配套：按依据不足拦截。
        const auto i5Edge = evaluateOptiFineCombination(
            QStringLiteral("1.20.1"), QStringLiteral("forge"), QStringLiteral("47.0.4"), i5);
        QCOMPARE(i5Edge.status, OptiFineCompatibilityStatus::Insufficient);

        // 其他加载器没有发布方兼容依据。
        for (const auto &loader : {QStringLiteral("fabric"), QStringLiteral("quilt"),
                                   QStringLiteral("liteloader"), QStringLiteral("legacyfabric")}) {
            const auto other = evaluateOptiFineCombination(
                QStringLiteral("1.20.1"), loader, QStringLiteral("1.0"), i6);
            QCOMPARE(other.status, OptiFineCompatibilityStatus::Insufficient);
            QVERIFY(!other.installable());
            QVERIFY(other.reason.contains(QStringLiteral("没有")));
            QVERIFY(other.alternatives.join(QStringLiteral("；")).contains(
                QStringLiteral("独立安装 OptiFine HD U I6")));
            QVERIFY(other.alternatives.join(QStringLiteral("；")).contains(
                QStringLiteral("Forge 47.2.18 + OptiFine HD U I6")));
        }

        // NeoForge 47.1.56 + I6：官方更新日志明确记载兼容，按兼容组合处理；
        // 组合安装复用 Forge 兼容模组路径，但尚未在本机实机验证，原因中如实说明。
        const auto neo = evaluateOptiFineCombination(
            QStringLiteral("1.20.1"), QStringLiteral("neoforge"), QStringLiteral("47.1.56"), i6);
        QVERIFY2(neo.installable(), qPrintable(neo.summary));
        QVERIFY(neo.summary.contains(QStringLiteral("NeoForge 47.1.56")));
        QVERIFY(neo.reason.contains(QStringLiteral("NeoForge 47.1.56")));
        QVERIFY(neo.reason.contains(QStringLiteral("尚未实机验证")));
        QVERIFY(neo.evidence.join(QStringLiteral(" ")).contains(
            QStringLiteral("compatible with NeoForge 47.1.56")));
        QVERIFY(neo.alternatives.join(QStringLiteral("；")).contains(
            QStringLiteral("独立安装 OptiFine HD U I6")));
        // Maven 写法同样按精确构建核对。
        const auto neoPrefixed = evaluateOptiFineCombination(
            QStringLiteral("1.20.1"), QStringLiteral("neoforge"),
            QStringLiteral("1.20.1-47.1.56"), i6);
        QVERIFY(neoPrefixed.installable());

        // 更新日志记载的配套是 47.1.56；其它 NeoForge 构建没有依据，说明差异。
        const auto neoOther = evaluateOptiFineCombination(
            QStringLiteral("1.20.1"), QStringLiteral("neoforge"), QStringLiteral("47.1.106"), i6);
        QCOMPARE(neoOther.status, OptiFineCompatibilityStatus::Insufficient);
        QVERIFY(!neoOther.installable());
        QVERIFY(neoOther.reason.contains(QStringLiteral("47.1.56")));
        QVERIFY(neoOther.reason.contains(QStringLiteral("47.1.106")));

        // 官方更新日志写明 `not compatible with Forge` 的其它构建：1.20 I5 pre3 等。
        const QList<QPair<QString, QString>> knownForgeConflicts{
            {QStringLiteral("1.20"), QStringLiteral("HD_U_I5_pre3")},
            {QStringLiteral("1.17.1"), QStringLiteral("HD_U_G9")},
            {QStringLiteral("1.17"), QStringLiteral("HD_U_G9_pre26")},
            {QStringLiteral("1.14.4"), QStringLiteral("HD_U_F2")},
            {QStringLiteral("1.14.3"), QStringLiteral("HD_U_F1")},
        };
        for (const auto &conflict : knownForgeConflicts) {
            const auto build = optiFineBuild(conflict.first, conflict.second);
            QVERIFY(build.isValid());
            const auto verdict = evaluateOptiFineCombination(
                conflict.first, QStringLiteral("forge"), QStringLiteral("47.1.0"), build);
            QCOMPARE(verdict.status, OptiFineCompatibilityStatus::Conflict);
            QVERIFY(!verdict.installable());
            QVERIFY2(verdict.reason.contains(QStringLiteral("not compatible with Forge")),
                     qPrintable(verdict.reason));
            QVERIFY(verdict.evidence.join(QStringLiteral(" ")).contains(
                QStringLiteral("not compatible with Forge")));
            QVERIFY(verdict.alternatives.join(QStringLiteral("；")).contains(
                QStringLiteral("独立安装")));
        }

        // 游戏版本不匹配不进入配对逻辑。
        const auto preview = optiFineBuild(QStringLiteral("1.20.2"), QStringLiteral("HD_U_I7_pre1"));
        const auto mismatch = evaluateOptiFineCombination(
            QStringLiteral("1.20.1"), QString(), QString(), preview);
        QCOMPARE(mismatch.status, OptiFineCompatibilityStatus::Insufficient);
        QVERIFY(mismatch.reason.contains(QStringLiteral("1.20.2")));
        QVERIFY(mismatch.reason.contains(QStringLiteral("1.20.1")));
        QVERIFY(mismatch.reason.contains(QStringLiteral("不一致")));
    }

    // 官方下载页目录 + 已知冲突表：每个发行版都能给出选择理由；预览版写明不兼容 Forge。
    void catalogChoicesShowReasonsAndPreviewConflict()
    {
        QHash<QString, QByteArray> bodies;
        bodies.insert(optiFineDownloadsUrl().toString(),
                      optifineFixture(QStringLiteral("downloads.html")));
        const CatalogFetch fetch = [bodies](const QUrl &url, QByteArray *body, QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404");
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
        QTemporaryDir temp;
        OptiFineCatalog catalog;
        QString error;
        QVERIFY2(loadOptiFineCatalog(QStringLiteral("1.20.1"), fetch, temp.path(), &catalog, &error),
                 qPrintable(error));
        QVERIFY(catalog.builds.size() >= 2);
        const auto choices = evaluateOptiFineChoices(catalog, QStringLiteral("forge"),
                                                     QStringLiteral("47.2.18"));
        QVERIFY(choices.size() >= 2);
        const OptiFineCompatibility *i6 = nullptr;
        const OptiFineCompatibility *i5 = nullptr;
        for (const auto &choice : choices) {
            if (choice.optiFine.build == QStringLiteral("HD_U_I6")) i6 = &choice;
            if (choice.optiFine.build == QStringLiteral("HD_U_I5")) i5 = &choice;
        }
        QVERIFY(i6);
        QVERIFY(i5);
        QVERIFY(i6->installable());
        QCOMPARE(i5->status, OptiFineCompatibilityStatus::Insufficient);
        const auto i5Alternatives = i5->alternatives.join(QStringLiteral("；"));
        QVERIFY2(i5Alternatives.contains(QStringLiteral("Forge 47.2.18 + OptiFine HD U I6")),
                 qPrintable(i5Alternatives));
        QVERIFY2(i5Alternatives.contains(QStringLiteral("Forge 47.0.35 + OptiFine HD U I5")),
                 qPrintable(i5Alternatives));

        // 独立安装时两个发行版都可用，理由来自官方下载页。
        const auto standalone = evaluateOptiFineChoices(catalog, QString(), QString());
        for (const auto &choice : standalone) QVERIFY(choice.installable());

        // 1.20.2 预览版的官方更新日志写明不兼容 Forge。
        OptiFineCatalog previewCatalog;
        QVERIFY2(loadOptiFineCatalog(QStringLiteral("1.20.2"), fetch, temp.path(), &previewCatalog,
                                     &error),
                 qPrintable(error));
        const auto previewChoices = evaluateOptiFineChoices(previewCatalog, QStringLiteral("forge"),
                                                            QStringLiteral("48.1.0"));
        QVERIFY(!previewChoices.isEmpty());
        for (const auto &choice : previewChoices) {
            QCOMPARE(choice.status, OptiFineCompatibilityStatus::Conflict);
            QVERIFY(choice.evidence.join(QStringLiteral(" ")).contains(
                QStringLiteral("not compatible with Forge")));
            QVERIFY(choice.alternatives.join(QStringLiteral("；")).contains(
                QStringLiteral("独立安装")));
        }
    }

    // 合成官方安装包：带 Forge 模组入口的才可用于组合；独立安装包仍按原规则检查。
    void packageRecognisesForgeModEntry()
    {
        OptiFinePackage package;
        QString error;
        QVERIFY2(inspectOptiFinePackage(syntheticI6Path(), &package, &error), qPrintable(error));
        QVERIFY(package.supported);
        QVERIFY(package.forgeMod);
        QCOMPARE(package.forgeModLoader, QStringLiteral("javafml"));
        QCOMPARE(package.fullId, QStringLiteral("1.20.1-OptiFine_HD_U_I6"));
        QCOMPARE(package.gameVersion, QStringLiteral("1.20.1"));
        QCOMPARE(package.build, QStringLiteral("HD_U_I6"));
        // 预览版安装包没有 Forge 模组入口，不能用于 Forge 组合。
        OptiFinePackage preview;
        QVERIFY2(inspectOptiFinePackage(
                     QStringLiteral(FIXTURES "/optifine/OptiFine_1.20.2_HD_U_I7_pre1.synthetic.jar"),
                     &preview, &error),
                 qPrintable(error));
        QVERIFY(preview.supported);
        QVERIFY(!preview.forgeMod);
    }

    // 放置 OptiFine 模组只新增/复用一个文件：不覆盖不同内容，不放第二个 OptiFine，
    // 不改动实例已有存档、配置与其他模组。
    void placingModPreservesInstanceAndRejectsConflicts()
    {
        QTemporaryDir temp;
        const auto instance = temp.filePath(QStringLiteral("instance"));
        const auto mods = instance + QStringLiteral("/mods");
        writeFile(instance + QStringLiteral("/saves/world/level.dat"),
                  QByteArrayLiteral("existing save bytes"));
        writeFile(instance + QStringLiteral("/config/forge-client.toml"),
                  QByteArrayLiteral("client config\n"));
        writeFile(mods + QStringLiteral("/other-mod.jar"), QByteArrayLiteral("other mod"));
        const auto jar = optifineFixture(QStringLiteral("OptiFine_1.20.1_HD_U_I6.synthetic.jar"));
        const auto sha1 = QString::fromLatin1(digest(jar));
        const auto fileName = QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar");

        QString placed;
        QString error;
        QVERIFY2(placeOptiFineMod(syntheticI6Path(), sha1, jar.size(), mods, fileName, &placed,
                                  &error),
                 qPrintable(error));
        QCOMPARE(placed, mods + '/' + fileName);
        QCOMPARE(readFile(placed), jar);
        QCOMPARE(readFile(mods + QStringLiteral("/other-mod.jar")), QByteArrayLiteral("other mod"));
        QCOMPARE(readFile(instance + QStringLiteral("/saves/world/level.dat")),
                 QByteArrayLiteral("existing save bytes"));
        QCOMPARE(readFile(instance + QStringLiteral("/config/forge-client.toml")),
                 QByteArrayLiteral("client config\n"));
        QVERIFY(QDir(mods).entryList(QDir::Files | QDir::Hidden).filter(QStringLiteral(".part"))
                    .isEmpty());

        // 再次放置同一份内容：复用，不重写、不报错。
        QString again;
        QVERIFY2(placeOptiFineMod(syntheticI6Path(), sha1, jar.size(), mods, fileName, &again,
                                  &error),
                 qPrintable(error));
        QCOMPARE(again, placed);

        // 已有另一个 OptiFine 安装包：即使目标文件本身已存在，也拒绝继续并保留原内容。
        const auto other = mods + QStringLiteral("/OptiFine_1.20.1_HD_U_I5.jar");
        writeFile(other, QByteArrayLiteral("other optifine"));
        QString blocked;
        QVERIFY(!placeOptiFineMod(syntheticI6Path(), sha1, jar.size(), mods, fileName, &blocked,
                                  &error));
        QVERIFY(error.contains(QStringLiteral("另一个 OptiFine")));
        QCOMPARE(readFile(other), QByteArrayLiteral("other optifine"));
        QVERIFY(QFileInfo::exists(placed));

        // 新目录里只有另一个 OptiFine 文件：拒绝写入且不新增任何文件。
        QTemporaryDir temp2;
        const auto mods3 = temp2.filePath(QStringLiteral("mods"));
        writeFile(mods3 + QStringLiteral("/OptiFine_1.20.1_HD_U_I5.jar"),
                  QByteArrayLiteral("other optifine"));
        writeFile(mods3 + QStringLiteral("/other-mod.jar"), QByteArrayLiteral("other mod"));
        const auto before = QDir(mods3).entryList(QDir::Files | QDir::Hidden);
        QVERIFY(!placeOptiFineMod(syntheticI6Path(), sha1, jar.size(), mods3, fileName, &blocked,
                                  &error));
        QVERIFY(error.contains(QStringLiteral("另一个 OptiFine")));
        QCOMPARE(QDir(mods3).entryList(QDir::Files | QDir::Hidden), before);
        QVERIFY(!QFileInfo::exists(mods3 + '/' + fileName));

        // 同名但内容不同：写入前停止，保留现有文件。
        QTemporaryDir temp3;
        const auto mods4 = temp3.filePath(QStringLiteral("mods"));
        writeFile(mods4 + '/' + fileName, QByteArrayLiteral("different official-looking jar"));
        const auto targetBefore = readFile(mods4 + '/' + fileName);
        QVERIFY(!placeOptiFineMod(syntheticI6Path(), sha1, jar.size(), mods4, fileName, &blocked,
                                  &error));
        QVERIFY(error.contains(QStringLiteral("未覆盖")));
        QCOMPARE(readFile(mods4 + '/' + fileName), targetBefore);
        QVERIFY(QDir(mods4).entryList(QDir::Files | QDir::Hidden).filter(QStringLiteral(".part"))
                    .isEmpty());
    }

    // 组合安装函数：核对原版/安装包/Forge 入口，隔离运行官方安装器，缓存并放置 OptiFine 库。
    void forgeModInstallValidatesPackageAndPlacesAtomically()
    {
        QTemporaryDir temp;
        const auto gameRoot = temp.filePath(QStringLiteral("game"));
        QVERIFY(writeVanillaRoot(gameRoot));
        const auto instance = temp.filePath(QStringLiteral("instance"));
        const auto mods = instance + QStringLiteral("/mods");
        writeFile(instance + QStringLiteral("/saves/world/level.dat"),
                  QByteArrayLiteral("existing save"));
        writeFile(mods + QStringLiteral("/other-mod.jar"), QByteArrayLiteral("other mod"));
        const auto i6 = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I6"));
        const auto i5 = optiFineBuild(QStringLiteral("1.20.1"), QStringLiteral("HD_U_I5"));
        const auto java = makeFakeJava(temp);

        OptiFineForgeInstallRequest request;
        request.gameRoot = gameRoot;
        request.modsDirectory = mods;
        request.javaExecutable = java;
        request.build = i6;
        request.packagePath = syntheticI6Path();
        request.cacheDirectory = QDir(gameRoot).filePath(QStringLiteral(".launcher/cache"));
        OptiFineFakeInstaller ofInstaller;
        request.runInstaller = ofInstaller.runner();
        OptiFineForgeInstallResult result;
        QString error;
        QVERIFY2(installOptiFineForForge(request, &result, &error), qPrintable(error));
        QVERIFY(result.ok);
        QVERIFY(result.placed);
        QCOMPARE(result.fullId, QStringLiteral("1.20.1-OptiFine_HD_U_I6"));
        QCOMPARE(result.fileName, QStringLiteral("OptiFine-1.20.1_HD_U_I6.jar"));
        QCOMPARE(result.modPath, mods + QStringLiteral("/OptiFine-1.20.1_HD_U_I6.jar"));
        QCOMPARE(readFile(result.modPath), syntheticLibraryBytes());
        // 官方安装器在隔离目录产出独立 OptiFine 版本与已打补丁的 OptiFine 库。
        QCOMPARE(ofInstaller.calls, 1);
        QVERIFY(result.installerPackagePath.endsWith(
            QStringLiteral("OptiFine_1.20.1_HD_U_I6.synthetic.jar")));
        QVERIFY(QFileInfo::exists(result.libraryPath));
        QVERIFY(result.libraryPath.contains(
            QStringLiteral("libraries/optifine/OptiFine/1.20.1_HD_U_I6/")));
        QVERIFY(QFileInfo::exists(result.versionDirectory + QStringLiteral(
                                                      "/1.20.1-OptiFine_HD_U_I6.json")));
        QVERIFY(result.packagePath.contains(
            QStringLiteral(".launcher/cache/optifine/OptiFine-1.20.1_HD_U_I6.jar")));
        QCOMPARE(result.packageSha1, QString::fromLatin1(digest(syntheticLibraryBytes())));
        QCOMPARE(result.packageBytes, qint64(syntheticLibraryBytes().size()));
        const auto notes = result.notes.join(QStringLiteral("\n"));
        QVERIFY2(notes.contains(QStringLiteral("官方 OptiFine 安装器")), qPrintable(notes));
        QVERIFY(notes.contains(QStringLiteral("ModDirTransformerDiscoverer")));
        QVERIFY(notes.contains(QStringLiteral("Forge 入口")));
        QCOMPARE(readFile(instance + QStringLiteral("/saves/world/level.dat")),
                 QByteArrayLiteral("existing save"));
        QCOMPARE(readFile(mods + QStringLiteral("/other-mod.jar")), QByteArrayLiteral("other mod"));
        // 下载到的安装器包没有直接放进 mods/（它会被 Forge 排除出模组扫描且缺已补丁类）。
        QVERIFY(!QFileInfo::exists(mods + QStringLiteral("/OptiFine_1.20.1_HD_U_I6.jar")));

        // 构建不符：I6 包不能用于 I5 组合，在运行安装器、写入任何文件前拒绝。
        {
            QTemporaryDir fresh;
            const auto root = fresh.filePath(QStringLiteral("game"));
            QVERIFY(writeVanillaRoot(root));
            const auto freshMods = fresh.filePath(QStringLiteral("instance/mods"));
            OptiFineFakeInstaller freshInstaller;
            OptiFineForgeInstallRequest wrong = request;
            wrong.gameRoot = root;
            wrong.modsDirectory = freshMods;
            wrong.build = i5;
            wrong.runInstaller = freshInstaller.runner();
            OptiFineForgeInstallResult rejected;
            QVERIFY(!installOptiFineForForge(wrong, &rejected, &error));
            QVERIFY(error.contains(QStringLiteral("HD_U_I6")));
            QVERIFY(error.contains(QStringLiteral("HD_U_I5")));
            QCOMPARE(freshInstaller.calls, 0);
            QVERIFY(!QFileInfo::exists(freshMods + QStringLiteral("/OptiFine-1.20.1_HD_U_I6.jar")));
            QVERIFY(!QFileInfo::exists(root + QStringLiteral("/versions/1.20.1-OptiFine_HD_U_I6")));
        }

        // 缺少安装包也没有缓存：保留选择并给出官网指引，不运行安装器、不写任何文件。
        {
            QTemporaryDir fresh;
            const auto root = fresh.filePath(QStringLiteral("game"));
            QVERIFY(writeVanillaRoot(root));
            const auto freshMods = fresh.filePath(QStringLiteral("instance/mods"));
            OptiFineFakeInstaller freshInstaller;
            OptiFineForgeInstallRequest missing = request;
            missing.gameRoot = root;
            missing.modsDirectory = freshMods;
            missing.packagePath.clear();
            missing.runInstaller = freshInstaller.runner();
            OptiFineForgeInstallResult rejected;
            QVERIFY(!installOptiFineForForge(missing, &rejected, &error));
            QVERIFY2(error.contains(QStringLiteral("官方下载页")),
                     qPrintable(error + QStringLiteral(" | result=") + rejected.error));
            QVERIFY(error.contains(QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar")));
            QCOMPARE(freshInstaller.calls, 0);
            QVERIFY(QDir(freshMods).entryList(QDir::Files).isEmpty());
            QVERIFY(!QFileInfo::exists(root + QStringLiteral("/versions/1.20.1-OptiFine_HD_U_I6")));
        }

        // 已有另一个 OptiFine 模组：在运行安装器与写入任何文件前停止，原模组与存档保持原样。
        {
            QTemporaryDir fresh;
            const auto root = fresh.filePath(QStringLiteral("game"));
            QVERIFY(writeVanillaRoot(root));
            const auto freshMods = fresh.filePath(QStringLiteral("instance/mods"));
            writeFile(freshMods + QStringLiteral("/OptiFine_1.20.1_HD_U_I5.jar"),
                      QByteArrayLiteral("existing optifine mod"));
            writeFile(fresh.filePath(QStringLiteral("instance/saves/world/level.dat")),
                      QByteArrayLiteral("save"));
            OptiFineFakeInstaller freshInstaller;
            OptiFineForgeInstallRequest conflicted = request;
            conflicted.gameRoot = root;
            conflicted.modsDirectory = freshMods;
            conflicted.runInstaller = freshInstaller.runner();
            OptiFineForgeInstallResult rejected;
            QVERIFY(!installOptiFineForForge(conflicted, &rejected, &error));
            QVERIFY(error.contains(QStringLiteral("另一个 OptiFine")));
            QCOMPARE(freshInstaller.calls, 0);
            QCOMPARE(QDir(freshMods).entryList(QDir::Files | QDir::Hidden),
                     (QStringList{QStringLiteral("OptiFine_1.20.1_HD_U_I5.jar")}));
            QCOMPARE(readFile(fresh.filePath(QStringLiteral("instance/saves/world/level.dat"))),
                     QByteArrayLiteral("save"));
            QVERIFY(!QFileInfo::exists(root + QStringLiteral("/versions/1.20.1-OptiFine_HD_U_I6")));
        }
    }

    // 统一入口：已知冲突、依据不足、缺少安装包与错误文件都在写入任何文件前拦截。
    void installEntryBlocksBeforeWritingAnyFile()
    {
        // 依据不足（未记载组合）：Forge 47.2.18 + OptiFine I5；给出两个有依据的替代。
        {
            InstallSample sample;
            ForgeFakeInstaller installer;
            const auto result = InstallSample::run(
                sample.request(QStringLiteral("47.2.18"), QStringLiteral("HD_U_I5"), syntheticI5Path()),
                &installer);
            QVERIFY(!result.ok);
            QVERIFY2(result.error.contains(QStringLiteral("依据不足")), qPrintable(result.error));
            QVERIFY(result.error.contains(QStringLiteral("47.0.35")));
            QVERIFY(result.error.contains(QStringLiteral("抗锯齿")));
            QVERIFY(result.error.contains(QStringLiteral("Forge 47.2.18 + OptiFine HD U I6")));
            QVERIFY(result.error.contains(QStringLiteral("Forge 47.0.35 + OptiFine HD U I5")));
            QVERIFY(!QFileInfo::exists(sample.gameRoot + QStringLiteral("/versions")));
            QCOMPARE(installer.calls, 0);
            QCOMPARE(sample.downloadCalls, 0);
        }
        // 已知冲突：1.20.2 预览版 OptiFine I7 pre1 的官方更新日志写明 not compatible with Forge。
        {
            InstallSample sample(QStringLiteral("1.20.2"));
            ForgeFakeInstaller installer;
            const auto result = InstallSample::run(
                sample.request(QStringLiteral("48.1.0"), QStringLiteral("HD_U_I7_pre1"),
                               syntheticPreviewPath()),
                &installer);
            QVERIFY(!result.ok);
            QVERIFY2(result.error.contains(QStringLiteral("已知冲突")), qPrintable(result.error));
            QVERIFY(result.error.contains(QStringLiteral("not compatible with Forge")));
            QVERIFY(result.error.contains(QStringLiteral("独立安装")));
            QVERIFY(!QFileInfo::exists(sample.gameRoot + QStringLiteral("/versions")));
            QCOMPARE(installer.calls, 0);
            QCOMPARE(sample.downloadCalls, 0);
        }
        // 依据不足：默认推荐的 Forge 47.4.32 + OptiFine I6（未指定构建时解析到推荐构建）。
        {
            InstallSample sample;
            ForgeFakeInstaller installer;
            auto request = sample.request(QString(), QStringLiteral("HD_U_I6"), syntheticI6Path());
            const auto result = InstallSample::run(request, &installer);
            QVERIFY(!result.ok);
            QVERIFY2(result.error.contains(QStringLiteral("依据不足")), qPrintable(result.error));
            QVERIFY(result.error.contains(QStringLiteral("47.4.32")));
            QVERIFY(result.error.contains(QStringLiteral("47.2.18")));
            QVERIFY(!QFileInfo::exists(sample.gameRoot + QStringLiteral("/versions")));
            QCOMPARE(installer.calls, 0);
        }
        // 手动接续：还没有本地安装包时保留选择并给出官网地址与期望文件名。
        {
            InstallSample sample;
            ForgeFakeInstaller installer;
            const auto result = InstallSample::run(
                sample.request(QStringLiteral("47.2.18"), QStringLiteral("HD_U_I6"), QString()),
                &installer);
            QVERIFY(!result.ok);
            QVERIFY2(result.error.contains(QStringLiteral("尚未取得 OptiFine 安装包")),
                     qPrintable(result.error));
            QVERIFY(result.error.contains(QStringLiteral("https://optifine.net/downloads")));
            QVERIFY(result.error.contains(QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar")));
            QVERIFY(result.error.contains(QStringLiteral("已选的游戏、加载器与 OptiFine 版本会保留")));
            QVERIFY(!QFileInfo::exists(sample.gameRoot + QStringLiteral("/versions")));
            QCOMPARE(installer.calls, 0);
            QCOMPARE(sample.downloadCalls, 0);
        }
        // 选错文件：I6 组合给了 I5 安装包，原实例不变。
        {
            InstallSample sample;
            ForgeFakeInstaller installer;
            const auto result = InstallSample::run(
                sample.request(QStringLiteral("47.2.18"), QStringLiteral("HD_U_I6"), syntheticI5Path()),
                &installer);
            QVERIFY(!result.ok);
            QVERIFY2(result.error.contains(QStringLiteral("HD_U_I5")), qPrintable(result.error));
            QVERIFY(result.error.contains(QStringLiteral("HD_U_I6")));
            QVERIFY(!QFileInfo::exists(sample.gameRoot + QStringLiteral("/versions")));
            QCOMPARE(installer.calls, 0);
        }
        // 其他加载器组合没有依据：Fabric 即便能读到加载器也不会写入 OptiFine。
        {
            InstallSample sample;
            ForgeFakeInstaller installer;
            auto request = sample.request(QStringLiteral("47.2.18"), QStringLiteral("HD_U_I6"),
                                          syntheticI6Path());
            request.loader.kind = LoaderKind::Fabric;
            request.loader.build = QStringLiteral("0.20.1");
            const auto result = InstallSample::run(request, &installer);
            QVERIFY(!result.ok);
            QVERIFY(!QFileInfo::exists(sample.gameRoot + QStringLiteral("/versions")));
            QCOMPARE(installer.calls, 0);
        }
    }

    // 统一入口：官方标注的 Forge 47.2.18 + OptiFine I6 一次安装完成，组件与清单一致。
    void installEntryCompletesDocumentedForgePairAndPlacesMod()
    {
        InstallSample sample;
        const auto instance = sample.temp.filePath(QStringLiteral("instance-forge"));
        writeFile(instance + QStringLiteral("/saves/world/level.dat"),
                  QByteArrayLiteral("existing save bytes"));
        writeFile(instance + QStringLiteral("/mods/other-mod.jar"),
                  QByteArrayLiteral("other mod"));
        writeFile(instance + QStringLiteral("/config/forge-client.toml"),
                  QByteArrayLiteral("renderDistance:12\n"));

        ForgeFakeInstaller installer;
        OptiFineFakeInstaller ofInstaller;
        auto request = sample.request(QStringLiteral("47.2.18"), QStringLiteral("HD_U_I6"),
                                      syntheticI6Path());
        request.modsDirectory = instance + QStringLiteral("/mods");
        request.optifineInstaller = ofInstaller.runner();
        const auto result = InstallSample::run(request, &installer);
        QVERIFY2(result.ok, qPrintable(result.error));
        QVERIFY(result.loaderInstalled);
        QCOMPARE(result.loader.kind, LoaderKind::Forge);
        QCOMPARE(result.loaderBuild.build, QStringLiteral("47.2.18"));
        QCOMPARE(result.loaderBuild.fullId, QStringLiteral("1.20.1-forge-47.2.18"));
        QVERIFY(result.optiFineInstalled);
        QVERIFY(!result.optiFineStandalone);
        QCOMPARE(result.optiFineBuild, QStringLiteral("HD_U_I6"));
        QCOMPARE(result.optiFineFullId, QStringLiteral("1.20.1-OptiFine_HD_U_I6"));
        QVERIFY(result.optiFineModPlaced);
        QCOMPARE(result.optiFineModPath,
                 instance + QStringLiteral("/mods/OptiFine-1.20.1_HD_U_I6.jar"));
        QCOMPARE(result.optiFineVersionDirectory,
                 sample.gameRoot + QStringLiteral("/versions/1.20.1-OptiFine_HD_U_I6"));
        QVERIFY(result.modPlacements.isEmpty());
        QVERIFY(QFileInfo::exists(result.optiFineModPath));
        QCOMPARE(readFile(result.optiFineModPath), syntheticLibraryBytes());
        QCOMPARE(ofInstaller.calls, 1);
        QVERIFY2(result.optiFineModSource.contains(
                     QStringLiteral(".launcher/cache/optifine/OptiFine-1.20.1_HD_U_I6.jar")),
                 qPrintable(result.optiFineModSource));
        QCOMPARE(installer.calls, 1);
        QVERIFY(installer.installerJar.endsWith(
            QStringLiteral("forge-1.20.1-47.2.18-installer.jar")));
        QVERIFY2(installer.installerJar.contains(QStringLiteral(".launcher/cache/")),
                 qPrintable(installer.installerJar));

        // 最终生效的组件：Forge 版本目录与依赖库就绪，OptiFine 模组位于该实例的 mods/；
        // 共享游戏目录没有 mods/，不会污染其他实例；原存档、配置与其他模组不变。
        QStringList issues;
        QString error;
        QVERIFY2(forgeProfileReady(sample.gameRoot, QStringLiteral("1.20.1-forge-47.2.18"),
                                   &issues, &error),
                 qPrintable(issues.join(QStringLiteral("；"))));
        QVERIFY(!QFileInfo::exists(sample.gameRoot + QStringLiteral("/mods")));
        QCOMPARE(readFile(instance + QStringLiteral("/saves/world/level.dat")),
                 QByteArrayLiteral("existing save bytes"));
        QCOMPARE(readFile(instance + QStringLiteral("/mods/other-mod.jar")),
                 QByteArrayLiteral("other mod"));
        QCOMPARE(readFile(instance + QStringLiteral("/config/forge-client.toml")),
                 QByteArrayLiteral("renderDistance:12\n"));
        QCOMPARE(result.versionDirectory,
                 sample.gameRoot + QStringLiteral("/versions/1.20.1-forge-47.2.18"));

        const auto categories = [&result](const QString &name) {
            for (const auto &category : result.plan.categories)
                if (category.name == name) return category;
            return InstallCategory{};
        };
        const auto packageCategory = categories(QStringLiteral("OptiFine 安装包（Forge 模组）"));
        QCOMPARE(packageCategory.count, 1);
        QCOMPARE(packageCategory.bytes, qint64(syntheticLibraryBytes().size()));
        QCOMPARE(categories(QStringLiteral("OptiFine 模组放置")).count, 1);
        QCOMPARE(categories(QStringLiteral("OptiFine 安装产物")).count, 4);
        const auto notes = result.notes.join(QStringLiteral("\n"));
        QVERIFY2(notes.contains(QStringLiteral("组合组件：Forge 47.2.18 + OptiFine HD_U_I6")),
                 qPrintable(notes));
        QVERIFY(notes.contains(QStringLiteral("官方 OptiFine 安装器")));
        QVERIFY(notes.contains(QStringLiteral("ModDirTransformerDiscoverer")));
        QVERIFY(notes.contains(QStringLiteral("Forge 入口")));

        // 重放：第二次安装全部复用，模组已存在且内容一致，不覆盖、不重复下载。
        // 重放：已通过核对的 OptiFine 独立安装与库被复用，不重复运行官方安装器；
        // 模组已存在且内容一致，不覆盖、不重复下载。
        const auto second = InstallSample::run(request, &installer);
        QVERIFY2(second.ok, qPrintable(second.error));
        QVERIFY(second.optiFineModPlaced);
        QVERIFY(second.notes.join(QStringLiteral("\n")).contains(QStringLiteral("复用现有产物")));
        QCOMPARE(readFile(second.optiFineModPath), syntheticLibraryBytes());
        QCOMPARE(ofInstaller.calls, 1);
    }

    // 统一入口：官方更新日志记载的 NeoForge 47.1.56 + OptiFine I6 按兼容组合安装，
    // 官方 OptiFine 库放入该实例 mods/；失败时 NeoForge 与原实例内容保持不变。
    void installEntryCompletesDocumentedNeoForgePairAndPreservesOldOnFailure()
    {
        {
            InstallSample sample;
            prepareReadyNeoForge(sample);
            const auto instance = sample.temp.filePath(QStringLiteral("instance-neoforge"));
            writeFile(instance + QStringLiteral("/saves/world/level.dat"),
                      QByteArrayLiteral("existing save bytes"));
            writeFile(instance + QStringLiteral("/mods/other-mod.jar"),
                      QByteArrayLiteral("other mod"));
            writeFile(instance + QStringLiteral("/config/neoforge-client.toml"),
                      QByteArrayLiteral("renderDistance:12\n"));

            ForgeFakeInstaller forgeInstaller;
            OptiFineFakeInstaller ofInstaller;
            auto request = sample.request(QStringLiteral("47.1.56"), QStringLiteral("HD_U_I6"),
                                          syntheticI6Path());
            request.loader.kind = LoaderKind::NeoForge;
            request.loader.build = QStringLiteral("47.1.56");
            request.modsDirectory = instance + QStringLiteral("/mods");
            request.optifineInstaller = ofInstaller.runner();
            const auto result = InstallSample::run(request, &forgeInstaller);
            QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
            QVERIFY(result.loaderInstalled);
            QCOMPARE(result.loader.kind, LoaderKind::NeoForge);
            QCOMPARE(result.loaderBuild.build, QStringLiteral("47.1.56"));
            QCOMPARE(result.loaderBuild.fullId, QStringLiteral("1.20.1-forge-47.1.56"));
            QCOMPARE(forgeInstaller.calls, 0);  // 已就绪的 NeoForge 版本直接复用
            QVERIFY(result.optiFineInstalled);
            QVERIFY(!result.optiFineStandalone);
            QCOMPARE(result.optiFineBuild, QStringLiteral("HD_U_I6"));
            QVERIFY(result.optiFineModPlaced);
            QCOMPARE(result.optiFineModPath,
                     instance + QStringLiteral("/mods/OptiFine-1.20.1_HD_U_I6.jar"));
            QCOMPARE(readFile(result.optiFineModPath), syntheticLibraryBytes());
            QCOMPARE(ofInstaller.calls, 1);
            QStringList issues;
            QString error;
            QVERIFY2(neoforgeProfileReady(sample.gameRoot,
                                          QStringLiteral("1.20.1-forge-47.1.56"), &issues,
                                          &error),
                     qPrintable(issues.join(QStringLiteral("；"))));
            QVERIFY(!QFileInfo::exists(sample.gameRoot + QStringLiteral("/mods")));
            QCOMPARE(readFile(instance + QStringLiteral("/saves/world/level.dat")),
                     QByteArrayLiteral("existing save bytes"));
            QCOMPARE(readFile(instance + QStringLiteral("/mods/other-mod.jar")),
                     QByteArrayLiteral("other mod"));
            QCOMPARE(readFile(instance + QStringLiteral("/config/neoforge-client.toml")),
                     QByteArrayLiteral("renderDistance:12\n"));
            const auto notes = result.notes.join(QStringLiteral("\n"));
            QVERIFY2(notes.contains(
                         QStringLiteral("组合组件：NeoForge 47.1.56 + OptiFine HD_U_I6")),
                     qPrintable(notes));
            QVERIFY2(notes.contains(QStringLiteral("NeoForge 兼容组合")), qPrintable(notes));
        }
        {
            // 失败保留：NeoForge 已就绪，但 OptiFine 安装器失败；旧实例与 NeoForge 不变。
            InstallSample sample;
            prepareReadyNeoForge(sample);
            const auto instance = sample.temp.filePath(QStringLiteral("instance-neoforge-fail"));
            writeFile(instance + QStringLiteral("/saves/world/level.dat"),
                      QByteArrayLiteral("existing save bytes"));
            writeFile(instance + QStringLiteral("/mods/other-mod.jar"),
                      QByteArrayLiteral("other mod"));
            ForgeFakeInstaller forgeInstaller;
            OptiFineFakeInstaller ofInstaller;
            ofInstaller.exitCode = 1;
            auto request = sample.request(QStringLiteral("47.1.56"), QStringLiteral("HD_U_I6"),
                                          syntheticI6Path());
            request.loader.kind = LoaderKind::NeoForge;
            request.loader.build = QStringLiteral("47.1.56");
            request.modsDirectory = instance + QStringLiteral("/mods");
            request.optifineInstaller = ofInstaller.runner();
            const auto result = InstallSample::run(request, &forgeInstaller);
            QVERIFY(!result.ok);
            QVERIFY(result.loaderInstalled);
            QVERIFY(!result.optiFineInstalled);
            QVERIFY2(result.error.contains(QStringLiteral("NeoForge 已安装")),
                     qPrintable(result.error));
            QVERIFY2(result.error.contains(QStringLiteral("OptiFine 组合未就绪")),
                     qPrintable(result.error));
            QCOMPARE(forgeInstaller.calls, 0);
            QCOMPARE(ofInstaller.calls, 1);
            QStringList issues;
            QString error;
            QVERIFY2(neoforgeProfileReady(sample.gameRoot,
                                          QStringLiteral("1.20.1-forge-47.1.56"), &issues,
                                          &error),
                     qPrintable(issues.join(QStringLiteral("；"))));
            QVERIFY(!QFileInfo::exists(instance
                                       + QStringLiteral("/mods/OptiFine-1.20.1_HD_U_I6.jar")));
            QCOMPARE(readFile(instance + QStringLiteral("/saves/world/level.dat")),
                     QByteArrayLiteral("existing save bytes"));
            QCOMPARE(readFile(instance + QStringLiteral("/mods/other-mod.jar")),
                     QByteArrayLiteral("other mod"));
        }
    }
};

QTEST_GUILESS_MAIN(TestOptiFineCombo)
#include "tst_optifinecombo.moc"
