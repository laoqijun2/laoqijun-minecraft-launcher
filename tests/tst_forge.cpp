#include "forgemeta.h"

#include "forgeinstall.h"
#include "install.h"
#include "loader.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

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

QByteArray fixture(const QString &name)
{
    return readFile(QStringLiteral(FIXTURES "/forge/") + name);
}

// 一个被 Forge 安装器写出的版本描述：继承原版、替换主类、追加依赖库。
QJsonObject forgeProfileJson(const QString &profileId, const QString &libraryPath,
                             const QByteArray &libraryBody)
{
    const QJsonObject artifact{
        {"path", libraryPath},
        {"sha1", QString::fromLatin1(digest(libraryBody))},
        {"size", libraryBody.size()},
        {"url", QStringLiteral("https://maven.minecraftforge.net/") + libraryPath}};
    QJsonObject library{{"name", QStringLiteral("net.minecraftforge:forge:1.20.1-47.4.32")},
                        {"downloads", QJsonObject{{"artifact", artifact}}}};
    return QJsonObject{
        {"id", profileId},
        {"inheritsFrom", QStringLiteral("1.20.1")},
        {"type", QStringLiteral("release")},
        {"mainClass", QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher")},
        {"arguments", QJsonObject{{"game", QJsonArray{}}, {"jvm", QJsonArray{}}}},
        {"libraries", QJsonArray{library}},
    };
}

QJsonObject forgeProfileJsonForLibraries(
    const QString &profileId, const QList<QPair<QString, QByteArray>> &libraries)
{
    QJsonArray entries;
    for (int index = 0; index < libraries.size(); ++index) {
        const auto &library = libraries.at(index);
        const QJsonObject artifact{
            {"path", library.first},
            {"sha1", QString::fromLatin1(digest(library.second))},
            {"size", library.second.size()},
            {"url", QStringLiteral("https://maven.minecraftforge.net/") + library.first}};
        entries.append(QJsonObject{
            {"name", QStringLiteral("net.example:lib%1:1.0").arg(index)},
            {"downloads", QJsonObject{{"artifact", artifact}}}});
    }
    return QJsonObject{
        {"id", profileId},
        {"inheritsFrom", QStringLiteral("1.20.1")},
        {"type", QStringLiteral("release")},
        {"mainClass", QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher")},
        {"arguments", QJsonObject{{"game", QJsonArray{}}, {"jvm", QJsonArray{}}}},
        {"libraries", entries},
    };
}

struct FakeDownloader {
    QHash<QString, QByteArray> bodies;
    mutable QStringList requested;
    mutable int calls = 0;

    CatalogFetch catalogFetch() const
    {
        return [this](const QUrl &url, QByteArray *body, QString *error) {
            ++calls;
            requested << url.toString();
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
    }

    DownloadFetch fetch() const
    {
        return [this](const QUrl &url, const DownloadResume &resume,
                      DownloadResponse *response, QString *error) mutable {
            ++calls;
            requested << url.toString();
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            const auto content = bodies.value(url.toString());
            const auto offset = resume.offset;
            if (offset > 0) {
                if (offset >= content.size()) {
                    *error = QStringLiteral("HTTP 416");
                    return false;
                }
                response->body = content.mid(offset);
                response->partial = true;
            } else {
                response->body = content;
                response->partial = false;
            }
            response->totalSize = content.size();
            return true;
        };
    }
};

class FakeInstaller {
public:
    QStringList arguments;
    QString workingDirectory;
    QString installerJar;
    QString java;
    int exitCode = 0;
    QByteArray output = "installer finished";
    bool writeProfile = true;
    bool writeLibrary = true;
    bool started = true;
    int calls = 0;

    ForgeInstallerRunner runner()
    {
        return [this](const QString &javaExecutable, const QString &jar,
                      const QString &staging, const QStringList &extraArguments,
                      const std::function<void(const QString &)> &phase) -> ForgeInstallerRun {
            ++calls;
            java = javaExecutable;
            installerJar = jar;
            workingDirectory = staging;
            if (phase) phase(QStringLiteral("正在运行官方安装器…"));
            ForgeInstallerRun run;
            run.arguments = QStringList{QStringLiteral("--installClient"), staging}
                + extraArguments;
            arguments = run.arguments;
            if (writeProfile) writeStaged(staging);
            run.output = output;
            run.exitCode = exitCode;
            run.started = started;
            return run;
        };
    }

    // 模拟官方安装器的产物：versions/<profile>/<profile>.json 与依赖库。
    QByteArray library = "forge universal jar bytes";
    // 版本描述里的依赖库路径相对 libraries 根，与官方安装器写出的格式一致。
    QString libraryPath = QStringLiteral(
        "net/minecraftforge/forge/1.20.1-47.4.32/forge-1.20.1-47.4.32-universal.jar");
    QString profileId = QStringLiteral("1.20.1-forge-47.4.32");

    void writeStaged(const QString &staging) const
    {
        if (writeLibrary)
            writeFile(QDir(staging).filePath(QStringLiteral("libraries/") + libraryPath), library);
        const auto profile = forgeProfileJson(profileId, libraryPath, library);
        writeFile(QDir(staging).filePath(QStringLiteral("versions/") + profileId + '/'
                                         + profileId + QStringLiteral(".json")),
                  QJsonDocument(profile).toJson(QJsonDocument::Indented));
    }
};

// 一个已安装的原版 1.20.1：只有版本描述与客户端 jar，Forge 安装器需要它们。
struct VanillaStaging {
    QTemporaryDir temp;
    QString gameRoot;

    VanillaStaging()
    {
        gameRoot = temp.filePath("game");
        const auto versionJson = QByteArray(R"({"id":"1.20.1","type":"release"})");
        writeFile(QDir(gameRoot).filePath(QStringLiteral("versions/1.20.1/1.20.1.json")),
                  versionJson);
        writeFile(QDir(gameRoot).filePath(QStringLiteral("versions/1.20.1/1.20.1.jar")),
                  QByteArray("vanilla client jar"));
    }
};

QString vanillaRoot(const QString &parent)
{
    const auto root = QDir(parent).filePath(QStringLiteral("managed"));
    writeFile(QDir(root).filePath(QStringLiteral("versions/1.20.1/1.20.1.json")),
              QByteArray(R"({"id":"1.20.1"})"));
    writeFile(QDir(root).filePath(QStringLiteral("versions/1.20.1/1.20.1.jar")),
              QByteArray("vanilla client jar"));
    return root;
}

ForgeBuild sampleBuild()
{
    ForgeBuild build;
    build.gameVersion = QStringLiteral("1.20.1");
    build.build = QStringLiteral("47.4.32");
    build.mavenVersion = QStringLiteral("1.20.1-47.4.32");
    build.fullId = QStringLiteral("1.20.1-forge-47.4.32");
    build.installerUrl = forgeInstallerUrl(build.mavenVersion);
    build.installerSha1 = QStringLiteral("f0cc7ca229a7df939e17357ebf8078401879bd29");
    build.requiredJavaMajor = 17;
    return build;
}

} // namespace

class TestForge : public QObject {
    Q_OBJECT

private slots:
    // 官方 Maven 元数据：只保留与游戏版本精确配对的构建。
    void mavenMetadataListsOnlyMatchingBuilds()
    {
        ForgeCatalog catalog;
        QString error;
        QVERIFY2(parseForgeMavenMetadata(fixture(QStringLiteral("maven-metadata.xml")),
                                         QStringLiteral("1.20.1"), &catalog, &error),
                 qPrintable(error));
        QCOMPARE(catalog.gameVersion, QStringLiteral("1.20.1"));
        QCOMPARE(catalog.builds.size(), 5);
        QCOMPARE(catalog.builds.first().build, QStringLiteral("47.4.32"));
        // 界面按构建号从新到旧列出，不依赖 Maven 目录的排列顺序。
        QCOMPARE(catalog.builds.at(1).build, QStringLiteral("47.4.0"));
        QCOMPARE(catalog.builds.last().build, QStringLiteral("47.1.0"));
        QCOMPARE(catalog.builds.first().mavenVersion, QStringLiteral("1.20.1-47.4.32"));
        QCOMPARE(catalog.builds.first().fullId, QStringLiteral("1.20.1-forge-47.4.32"));
        QVERIFY(catalog.builds.first().installerUrl.isValid());
        for (const auto &build : catalog.builds) {
            QCOMPARE(build.gameVersion, QStringLiteral("1.20.1"));
            QVERIFY(build.installerUrl.toString().contains(QStringLiteral("1.20.1-")));
        }
    }

    void mavenMetadataWithoutMatchingBuildFails()
    {
        ForgeCatalog catalog;
        QString error;
        QVERIFY(!parseForgeMavenMetadata(fixture(QStringLiteral("maven-metadata.xml")),
                                        QStringLiteral("1.20.4"), &catalog, &error));
        QVERIFY(error.contains(QStringLiteral("1.20.4")));
        QVERIFY(catalog.builds.isEmpty());
    }

    // 构建号与游戏版本不匹配时在写入前拒绝。
    void mavenVersionRejectsMismatchedPairing()
    {
        QString error;
        QCOMPARE(forgeMavenVersion(QStringLiteral("1.20.1"), QStringLiteral("47.4.32"), &error),
                 QStringLiteral("1.20.1-47.4.32"));
        QVERIFY(error.isEmpty());
        // 玩家也可能直接粘贴 Maven 版本号。
        QCOMPARE(forgeMavenVersion(QStringLiteral("1.20.1"),
                                   QStringLiteral("1.20.1-47.4.32"), &error),
                 QStringLiteral("1.20.1-47.4.32"));
        QVERIFY(forgeMavenVersion(QStringLiteral("1.20.1"),
                                  QStringLiteral("1.12.2-14.23.5.2860"), &error)
                    .isEmpty());
        QVERIFY(error.contains(QStringLiteral("1.12.2")));
        QVERIFY(forgeMavenVersion(QStringLiteral("1.20.1"), QStringLiteral("../evil"), &error)
                    .isEmpty());
        QVERIFY(forgeMavenVersion(QStringLiteral("1.20.1"), QString(), &error).isEmpty());
    }

    // 只接受官方 Maven 上的安装器地址。
    void installerUrlMustBeOfficial()
    {
        const auto url = forgeInstallerUrl(QStringLiteral("1.20.1-47.4.32"));
        QCOMPARE(url.toString(), QStringLiteral(
                     "https://maven.minecraftforge.net/net/minecraftforge/forge/1.20.1-47.4.32/"
                     "forge-1.20.1-47.4.32-installer.jar"));
        QVERIFY(forgeInstallerUrlTrusted(url));
        QVERIFY(!forgeInstallerUrlTrusted(QUrl(QStringLiteral(
            "http://maven.minecraftforge.net/net/minecraftforge/forge/1.20.1-47.4.32/"
            "forge-1.20.1-47.4.32-installer.jar"))));
        QVERIFY(!forgeInstallerUrlTrusted(QUrl(QStringLiteral(
            "https://evil.example/net/minecraftforge/forge/1.20.1-47.4.32/"
            "forge-1.20.1-47.4.32-installer.jar"))));
        QVERIFY(!forgeInstallerUrlTrusted(QUrl(QStringLiteral(
            "https://maven.minecraftforge.net/net/minecraftforge/forge/1.20.1-47.4.32/../x.jar"))));
        QVERIFY(forgeInstallerSha1Url(QStringLiteral("1.20.1-47.4.32"))
                    .toString()
                    .endsWith(QStringLiteral("-installer.jar.sha1")));
    }

    // Java 要求先按已知事实提示，安装计划会用版本描述覆盖。
    void javaHintsFollowKnownMinecraftRequirements()
    {
        QCOMPARE(forgeJavaMajorHint(QStringLiteral("1.20.1")), 17);
        QCOMPARE(forgeJavaMajorHint(QStringLiteral("1.16.5")), 8);
        QCOMPARE(forgeJavaMajorHint(QStringLiteral("1.12.2")), 8);
        QCOMPARE(forgeJavaMajorHint(QStringLiteral("1.21")), 21);
        QCOMPARE(forgeJavaMajorHint(QStringLiteral("24w14potato")), 0);
        QVERIFY(!forgeUsesModernInstaller(QStringLiteral("1.12.2")));
        QVERIFY(forgeUsesModernInstaller(QStringLiteral("1.20.1")));
    }

    // 官方推荐与最新构建号来自 promotions_slim.json。
    void promotionsMarkRecommendedAndLatest()
    {
        ForgeCatalog catalog;
        QVERIFY(parseForgeMavenMetadata(fixture(QStringLiteral("maven-metadata.xml")),
                                        QStringLiteral("1.20.1"), &catalog));
        QVERIFY(markForgePromotions(fixture(QStringLiteral("promotions_slim.json")), &catalog));
        QCOMPARE(catalog.recommendedBuild, QStringLiteral("47.4.32"));
        QCOMPARE(catalog.latestBuild, QStringLiteral("47.4.32"));
        const auto *build = catalog.build(QStringLiteral("47.4.32"));
        QVERIFY(build);
        QVERIFY(build->recommended);
        QVERIFY(build->latest);
        QVERIFY(!catalog.build(QStringLiteral("47.2.0"))->recommended);
    }

    // 官方 .sha1 校验值：只接受 40 位十六进制。
    void installerSha1IsValidated()
    {
        QString error;
        QCOMPARE(parseForgeInstallerSha1(
                     QByteArray("f0cc7ca229a7df939e17357ebf8078401879bd29\n"), &error),
                 QStringLiteral("f0cc7ca229a7df939e17357ebf8078401879bd29"));
        QVERIFY(error.isEmpty());
        QVERIFY(parseForgeInstallerSha1(QByteArray("<html>not found</html>"), &error).isEmpty());
        QVERIFY(!error.isEmpty());
        QVERIFY(parseForgeInstallerSha1(QByteArray("abc123"), &error).isEmpty());
    }

    // 安装器的官方 .sha1 通过官方 Maven 地址取得；不可信地址与坏内容都拒绝。
    void installerSha1IsFetchedFromOfficialSidecar()
    {
        const auto build = sampleBuild();
        FakeDownloader downloader;
        downloader.bodies.insert(build.installerUrl.toString() + QStringLiteral(".sha1"),
                                 QByteArray("f0cc7ca229a7df939e17357ebf8078401879bd29\n"));
        QString sha1;
        QString error;
        QVERIFY2(fetchForgeInstallerSha1(build.installerUrl, downloader.catalogFetch(), &sha1,
                                         &error),
                 qPrintable(error));
        QCOMPARE(sha1, QStringLiteral("f0cc7ca229a7df939e17357ebf8078401879bd29"));

        QVERIFY(!fetchForgeInstallerSha1(
            QUrl(QStringLiteral("https://evil.example/forge-installer.jar")),
            downloader.catalogFetch(), &sha1, &error));
        QVERIFY(!error.isEmpty());

        FakeDownloader broken;
        broken.bodies.insert(build.installerUrl.toString() + QStringLiteral(".sha1"),
                             QByteArray("<html>not found</html>"));
        QVERIFY(!fetchForgeInstallerSha1(build.installerUrl, broken.catalogFetch(), &sha1, &error));
        QVERIFY(!error.isEmpty());
    }

    // 元数据取自官方地址并落到缓存；断网时回落到缓存，错误说明原因。
    void catalogLoadsFromOfficialAndFallsBackToCache()
    {
        QTemporaryDir temp;
        FakeDownloader downloader;
        downloader.bodies.insert(forgeMavenMetadataUrl().toString(),
                                 fixture(QStringLiteral("maven-metadata.xml")));
        downloader.bodies.insert(forgePromotionsUrl().toString(),
                                 fixture(QStringLiteral("promotions_slim.json")));
        ForgeCatalog catalog;
        QString error;
        QVERIFY2(loadForgeCatalog(QStringLiteral("1.20.1"), downloader.catalogFetch(), temp.path(),
                                  &catalog, &error),
                 qPrintable(error));
        QCOMPARE(catalog.builds.size(), 5);
        QCOMPARE(catalog.recommendedBuild, QStringLiteral("47.4.32"));
        QVERIFY(catalog.fromCache == false);
        QVERIFY(QFileInfo(QDir(temp.path()).filePath(QStringLiteral("forge-maven-metadata.xml")))
                    .isFile());

        // 断网：请求全部失败，但缓存的元数据仍能列出构建。
        FakeDownloader offline;
        ForgeCatalog cached;
        QVERIFY2(loadForgeCatalog(QStringLiteral("1.20.1"), offline.catalogFetch(), temp.path(),
                                  &cached, &error),
                 qPrintable(error));
        QCOMPARE(cached.builds.size(), 5);
        QVERIFY(cached.fromCache);
        QVERIFY(!cached.notes.isEmpty());

        // 既没有网络也没有缓存：说明缺少什么，不伪造清单。
        QTemporaryDir empty;
        ForgeCatalog failed;
        QVERIFY(!loadForgeCatalog(QStringLiteral("1.20.1"), offline.catalogFetch(), empty.path(),
                                  &failed, &error));
        QVERIFY(!error.isEmpty());
    }

    // 安装：只把官方安装器运行在隔离的暂存目录，成功后才发布到游戏目录。
    void installRunsOfficialInstallerInStagingAndPromotes()
    {
        VanillaStaging vanilla;
        QTemporaryDir cache;
        FakeDownloader downloader;
        const QByteArray installerBody = "official installer jar bytes";
        auto build = sampleBuild();
        build.installerSha1 = QString::fromLatin1(digest(installerBody));
        downloader.bodies.insert(build.installerUrl.toString(), installerBody);

        FakeInstaller installer;
        ForgeInstallSetup setup;
        setup.gameRoot = vanilla.gameRoot;
        setup.cacheDirectory = cache.path();
        setup.javaExecutable = QStringLiteral("/opt/java17/bin/java");
        setup.javaMajor = 17;
        setup.download = downloader.fetch();
        setup.runInstaller = installer.runner();

        ForgeInstallResult result;
        QString error;
        QVERIFY2(installForgeBuild(build, setup, &result, &error), qPrintable(error));
        QVERIFY(result.ok);
        QCOMPARE(installer.calls, 1);
        QCOMPARE(installer.java, setup.javaExecutable);
        QVERIFY(installer.installerJar.endsWith(
            QStringLiteral("forge-1.20.1-47.4.32-installer.jar")));
        const QStringList expectedArguments{QStringLiteral("--installClient"),
                                            installer.workingDirectory};
        QCOMPARE(installer.arguments, expectedArguments);
        QVERIFY(installer.workingDirectory != vanilla.gameRoot);
        QVERIFY(installer.workingDirectory.startsWith(vanilla.gameRoot));
        // 安装器跑完就离开暂存目录：暂存目录不留在游戏目录里被误当成安装结果。
        QVERIFY(!QFileInfo::exists(installer.workingDirectory));
        // 版本目录与依赖库已经发布到游戏目录。
        const auto profileDir = QDir(vanilla.gameRoot)
                                    .filePath(QStringLiteral("versions/") + installer.profileId);
        QVERIFY(QFileInfo(QDir(profileDir).filePath(installer.profileId + QStringLiteral(".json")))
                    .isFile());
        QVERIFY(QFileInfo(QDir(vanilla.gameRoot).filePath(QStringLiteral("libraries/") + installer.libraryPath)).isFile());
        QCOMPARE(result.versionDirectory, profileDir);
        QCOMPARE(result.profileId, installer.profileId);
        QVERIFY(result.installerExitCode == 0);
        QVERIFY(!result.installerOutput.isEmpty());
        QStringList issues;
        QVERIFY2(forgeProfileReady(vanilla.gameRoot, installer.profileId, &issues, &error),
                 qPrintable(issues.join(QStringLiteral("；"))));
    }

    // 共享依赖库同大小但内容不同：不能按大小当成同一份复用，必须失败且保留旧库与旧版本。
    // 相同内容才复用成功。
    void conflictingSharedLibraryRefusesAndSameContentReuses()
    {
        VanillaStaging vanilla;
        QTemporaryDir cache;
        FakeDownloader downloader;
        const QByteArray installerBody = "official installer jar bytes";
        auto build = sampleBuild();
        build.installerSha1 = QString::fromLatin1(digest(installerBody));
        downloader.bodies.insert(build.installerUrl.toString(), installerBody);

        FakeInstaller first;
        ForgeInstallSetup setup;
        setup.gameRoot = vanilla.gameRoot;
        setup.cacheDirectory = cache.path();
        setup.javaExecutable = QStringLiteral("/opt/java17/bin/java");
        setup.javaMajor = 17;
        setup.download = downloader.fetch();
        setup.runInstaller = first.runner();
        ForgeInstallResult result;
        QString error;
        QVERIFY2(installForgeBuild(build, setup, &result, &error), qPrintable(error));
        const auto profilePath = QDir(vanilla.gameRoot)
                                     .filePath(QStringLiteral("versions/") + first.profileId + '/'
                                               + first.profileId + QStringLiteral(".json"));
        const auto libraryPath =
            QDir(vanilla.gameRoot).filePath(QStringLiteral("libraries/") + first.libraryPath);
        const auto oldProfile = readFile(profilePath);
        const auto oldLibrary = first.library;
        QStringList issues;
        QVERIFY2(forgeProfileReady(vanilla.gameRoot, first.profileId, &issues, &error),
                 qPrintable(issues.join(QStringLiteral("；"))));

        // 与旧库大小相同、内容不同：旧的 Forge 版本与库都必须保持不变。
        QByteArray changed = oldLibrary;
        changed[0] = changed[0] == 'f' ? 'F' : 'f';
        QCOMPARE(changed.size(), oldLibrary.size());
        QVERIFY(changed != oldLibrary);
        FakeInstaller second;
        second.library = changed;
        setup.runInstaller = second.runner();
        ForgeInstallResult rejected;
        QString rejectedError;
        QVERIFY(!installForgeBuild(build, setup, &rejected, &rejectedError));
        QVERIFY(!rejected.ok);
        QVERIFY2(rejectedError.contains(QStringLiteral("内容不同")), qPrintable(rejectedError));
        QCOMPARE(readFile(profilePath), oldProfile);
        QCOMPARE(readFile(libraryPath), oldLibrary);
        issues.clear();
        QVERIFY2(forgeProfileReady(vanilla.gameRoot, first.profileId, &issues, &error),
                 qPrintable(issues.join(QStringLiteral("；"))));
        const auto marker = QDir(vanilla.gameRoot)
                                .filePath(QStringLiteral(".launcher/forge/") + first.profileId
                                          + QStringLiteral(".promoting"));
        QVERIFY(!QFileInfo::exists(marker));

        // 内容一致时复用已有库、丢弃暂存副本并成功发布版本目录。
        FakeInstaller third;
        setup.runInstaller = third.runner();
        ForgeInstallResult reused;
        QString reusedError;
        QVERIFY2(installForgeBuild(build, setup, &reused, &reusedError), qPrintable(reusedError));
        QVERIFY(reused.ok);
        QCOMPARE(readFile(libraryPath), oldLibrary);
        issues.clear();
        QVERIFY2(forgeProfileReady(vanilla.gameRoot, first.profileId, &issues, &error),
                 qPrintable(issues.join(QStringLiteral("；"))));
    }

    // 发布到第二个共享库时失败：已发布的第一个库要撤销，旧版本目录要恢复，
    // 标记被清理；旧 Forge 版本仍能通过 ready 核对并可启动。
    void libraryMoveFailureRestoresOldVersionAndPublishedLibraries()
    {
        VanillaStaging vanilla;
        QTemporaryDir cache;
        FakeDownloader downloader;
        const QByteArray installerBody = "official installer jar bytes";
        auto build = sampleBuild();
        build.installerSha1 = QString::fromLatin1(digest(installerBody));
        downloader.bodies.insert(build.installerUrl.toString(), installerBody);

        FakeInstaller first;
        ForgeInstallSetup setup;
        setup.gameRoot = vanilla.gameRoot;
        setup.cacheDirectory = cache.path();
        setup.javaExecutable = QStringLiteral("/opt/java17/bin/java");
        setup.javaMajor = 17;
        setup.download = downloader.fetch();
        setup.runInstaller = first.runner();
        ForgeInstallResult result;
        QString error;
        QVERIFY2(installForgeBuild(build, setup, &result, &error), qPrintable(error));
        const auto profilePath = QDir(vanilla.gameRoot)
                                     .filePath(QStringLiteral("versions/") + first.profileId + '/'
                                               + first.profileId + QStringLiteral(".json"));
        const auto oldProfile = readFile(profilePath);
        const auto oldLibraryPath =
            QDir(vanilla.gameRoot).filePath(QStringLiteral("libraries/") + first.libraryPath);
        const auto oldLibrary = first.library;

        // 目标第二个库的父路径被一个普通文件占住：预检时目标文件不存在，发布时才失败。
        const auto blockedParent =
            QDir(vanilla.gameRoot).filePath(QStringLiteral("libraries/net/example/blocked"));
        writeFile(blockedParent, "not a directory");
        const auto firstLibraryPath = QStringLiteral("net/example/a/1.0/a-1.0.jar");
        const auto secondLibraryPath = QStringLiteral("net/example/blocked/b-1.0.jar");
        const QByteArray firstLibrary = "first new library bytes";
        const QByteArray secondLibrary = "second new library bytes";
        setup.runInstaller = [&](const QString &, const QString &, const QString &staging,
                                 const QStringList &,
                                 const std::function<void(const QString &)> &) {
            writeFile(QDir(staging).filePath(QStringLiteral("libraries/") + firstLibraryPath),
                      firstLibrary);
            writeFile(QDir(staging).filePath(QStringLiteral("libraries/") + secondLibraryPath),
                      secondLibrary);
            const auto profile = forgeProfileJsonForLibraries(
                first.profileId, {{firstLibraryPath, firstLibrary},
                                  {secondLibraryPath, secondLibrary}});
            writeFile(QDir(staging).filePath(QStringLiteral("versions/") + first.profileId + '/'
                                             + first.profileId + QStringLiteral(".json")),
                      QJsonDocument(profile).toJson(QJsonDocument::Indented));
            ForgeInstallerRun run;
            run.output = "fake installer finished";
            run.exitCode = 0;
            return run;
        };
        ForgeInstallResult failed;
        QString failedError;
        QVERIFY(!installForgeBuild(build, setup, &failed, &failedError));
        QVERIFY(!failed.ok);
        QVERIFY2(failedError.contains(QStringLiteral("无法发布依赖库"))
                     || failedError.contains(QStringLiteral("blocked")),
                 qPrintable(failedError));

        // 旧版本目录、旧库与阻塞文件保持原样；本轮第一个已发布库被撤销。
        QCOMPARE(readFile(profilePath), oldProfile);
        QCOMPARE(readFile(oldLibraryPath), oldLibrary);
        QCOMPARE(readFile(blockedParent), QByteArray("not a directory"));
        QVERIFY(!QFileInfo::exists(
            QDir(vanilla.gameRoot).filePath(QStringLiteral("libraries/") + firstLibraryPath)));
        QVERIFY(!QFileInfo::exists(
            QDir(vanilla.gameRoot).filePath(QStringLiteral("libraries/") + secondLibraryPath)));
        const auto marker = QDir(vanilla.gameRoot)
                                .filePath(QStringLiteral(".launcher/forge/") + first.profileId
                                          + QStringLiteral(".promoting"));
        QVERIFY(!QFileInfo::exists(marker));
        QStringList issues;
        QVERIFY2(forgeProfileReady(vanilla.gameRoot, first.profileId, &issues, &error),
                 qPrintable(issues.join(QStringLiteral("；"))));
    }

    // 安装器写出的版本描述标识与目录名不一致：不能发布成可玩版本。
    void mismatchedProfileIdentityIsRejected()
    {
        VanillaStaging vanilla;
        QTemporaryDir cache;
        FakeDownloader downloader;
        const QByteArray installerBody = "official installer jar bytes";
        auto build = sampleBuild();
        build.installerSha1 = QString::fromLatin1(digest(installerBody));
        downloader.bodies.insert(build.installerUrl.toString(), installerBody);

        FakeInstaller installer;
        ForgeInstallSetup setup;
        setup.gameRoot = vanilla.gameRoot;
        setup.cacheDirectory = cache.path();
        setup.javaExecutable = QStringLiteral("/opt/java17/bin/java");
        setup.javaMajor = 17;
        setup.download = downloader.fetch();
        // 版本目录名与描述里的 id 不同：模拟安装器换了命名。
        setup.runInstaller = [](const QString &, const QString &, const QString &staging,
                                const QStringList &,
                                const std::function<void(const QString &)> &) {
            ForgeInstallerRun run;
            const QByteArray library = "forge universal jar bytes";
            const auto libraryPath = QStringLiteral("net/minecraftforge/forge/x.jar");
            writeFile(QDir(staging).filePath(QStringLiteral("libraries/") + libraryPath),
                      library);
            auto profile = forgeProfileJson(QStringLiteral("1.20.1-forge-other"), libraryPath,
                                            library);
            writeFile(QDir(staging).filePath(
                          QStringLiteral("versions/1.20.1-forge-47.4.32/1.20.1-forge-47.4.32.json")),
                      QJsonDocument(profile).toJson());
            run.exitCode = 0;
            return run;
        };
        ForgeInstallResult result;
        QString error;
        QVERIFY(!installForgeBuild(build, setup, &result, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!QFileInfo::exists(
            QDir(vanilla.gameRoot).filePath(QStringLiteral("versions/1.20.1-forge-47.4.32"))));
    }

    // 原版版本描述与本轮目标游戏版本不一致：不运行安装器。
    void mismatchedVanillaMetadataIsRejected()
    {
        VanillaStaging vanilla;
        writeFile(QDir(vanilla.gameRoot).filePath(QStringLiteral("versions/1.20.1/1.20.1.json")),
                  QByteArray(R"({"id":"1.20.2"})"));
        QTemporaryDir cache;
        FakeInstaller installer;
        ForgeInstallSetup setup;
        setup.gameRoot = vanilla.gameRoot;
        setup.cacheDirectory = cache.path();
        setup.javaExecutable = QStringLiteral("/opt/java17/bin/java");
        setup.javaMajor = 17;
        setup.download = FakeDownloader().fetch();
        setup.runInstaller = installer.runner();
        ForgeInstallResult result;
        QString error;
        QVERIFY(!installForgeBuild(sampleBuild(), setup, &result, &error));
        QCOMPARE(installer.calls, 0);
        QVERIFY(!error.isEmpty());
    }

    // 安装器失败：不发布任何东西，错误里带安装器输出，旧的可用实例保持原样。
    void installerFailureLeavesGameRootUntouched()
    {
        VanillaStaging vanilla;
        QTemporaryDir cache;
        FakeDownloader downloader;
        const QByteArray installerBody = "official installer jar bytes";
        auto build = sampleBuild();
        build.installerSha1 = QString::fromLatin1(digest(installerBody));
        downloader.bodies.insert(build.installerUrl.toString(), installerBody);

        // 已有的可玩实例：原版 1.20.1。
        const auto vanillaFile = QDir(vanilla.gameRoot).filePath(
            QStringLiteral("versions/1.20.1/1.20.1.json"));
        const auto before = readFile(vanillaFile);

        FakeInstaller installer;
        installer.exitCode = 1;
        installer.writeProfile = false;
        installer.output = "There was an error during installation";
        ForgeInstallSetup setup;
        setup.gameRoot = vanilla.gameRoot;
        setup.cacheDirectory = cache.path();
        setup.javaExecutable = QStringLiteral("/opt/java17/bin/java");
        setup.javaMajor = 17;
        setup.download = downloader.fetch();
        setup.runInstaller = installer.runner();

        ForgeInstallResult result;
        QString error;
        QVERIFY(!installForgeBuild(build, setup, &result, &error));
        QVERIFY(!result.ok);
        QVERIFY(!error.isEmpty());
        QVERIFY(error.contains(QStringLiteral("安装器")));
        QCOMPARE(installer.calls, 1);
        QVERIFY(!QFileInfo::exists(
            QDir(vanilla.gameRoot).filePath(QStringLiteral("versions/1.20.1-forge-47.4.32"))));
        QCOMPARE(readFile(vanillaFile), before);
        QStringList issues;
        QVERIFY(!forgeProfileReady(vanilla.gameRoot, installer.profileId, &issues, &error));
        QVERIFY(!issues.isEmpty());
    }

    // 必要产物缺失：安装器退出 0 但没有写出依赖库也不能算成功。
    void missingInstallerOutputIsNotSuccess()
    {
        VanillaStaging vanilla;
        QTemporaryDir cache;
        FakeDownloader downloader;
        const QByteArray installerBody = "official installer jar bytes";
        auto build = sampleBuild();
        build.installerSha1 = QString::fromLatin1(digest(installerBody));
        downloader.bodies.insert(build.installerUrl.toString(), installerBody);

        FakeInstaller installer;
        installer.writeLibrary = false;  // 写了版本描述，但依赖库缺失
        ForgeInstallSetup setup;
        setup.gameRoot = vanilla.gameRoot;
        setup.cacheDirectory = cache.path();
        setup.javaExecutable = QStringLiteral("/opt/java17/bin/java");
        setup.javaMajor = 17;
        setup.download = downloader.fetch();
        setup.runInstaller = installer.runner();

        ForgeInstallResult result;
        QString error;
        QVERIFY(!installForgeBuild(build, setup, &result, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!QFileInfo::exists(
            QDir(vanilla.gameRoot).filePath(QStringLiteral("versions/1.20.1-forge-47.4.32"))));
        QStringList issues;
        QVERIFY(!forgeProfileReady(vanilla.gameRoot, installer.profileId, &issues, &error));
    }

    // 中断（进程被杀）与安装器启动失败都按失败处理，不冒充成功。
    void interruptedInstallerIsNotSuccess()
    {
        VanillaStaging vanilla;
        QTemporaryDir cache;
        FakeDownloader downloader;
        const QByteArray installerBody = "official installer jar bytes";
        auto build = sampleBuild();
        build.installerSha1 = QString::fromLatin1(digest(installerBody));
        downloader.bodies.insert(build.installerUrl.toString(), installerBody);

        for (const bool started : {true, false}) {
            FakeInstaller installer;
            installer.started = started;
            installer.exitCode = -1;
            ForgeInstallSetup setup;
            setup.gameRoot = vanilla.gameRoot;
            setup.cacheDirectory = cache.path();
            setup.javaExecutable = QStringLiteral("/opt/java17/bin/java");
        setup.javaMajor = 17;
            setup.download = downloader.fetch();
            setup.runInstaller = installer.runner();
            ForgeInstallResult result;
            QString error;
            QVERIFY(!installForgeBuild(build, setup, &result, &error));
            QVERIFY(!error.isEmpty());
            QStringList issues;
            QVERIFY(!forgeProfileReady(vanilla.gameRoot, installer.profileId, &issues, &error));
        }
    }

    // 原版缺失或 Java 不满足要求：在运行安装器之前就拒绝。
    void prerequisitesAreCheckedBeforeRunningInstaller()
    {
        QTemporaryDir empty;
        QTemporaryDir cache;
        FakeInstaller installer;
        ForgeInstallSetup setup;
        setup.gameRoot = empty.path();
        setup.cacheDirectory = cache.path();
        setup.javaExecutable = QStringLiteral("/opt/java17/bin/java");
        setup.javaMajor = 17;
        setup.download = FakeDownloader().fetch();
        setup.runInstaller = installer.runner();
        ForgeInstallResult result;
        QString error;
        QVERIFY(!installForgeBuild(sampleBuild(), setup, &result, &error));
        QCOMPARE(installer.calls, 0);
        QVERIFY(error.contains(QStringLiteral("1.20.1")));

        VanillaStaging vanilla;
        auto build = sampleBuild();
        build.requiredJavaMajor = 17;
        setup.gameRoot = vanilla.gameRoot;
        ForgeInstallSetup oldJava = setup;
        oldJava.javaExecutable = QStringLiteral("/opt/java8/bin/java");
        oldJava.javaMajor = 8;
        QVERIFY(!installForgeBuild(build, oldJava, &result, &error));
        QCOMPARE(installer.calls, 0);
    }

    // 非官方安装器地址与安装器校验值不符都拒绝下载/运行。
    void untrustedOrCorruptInstallerIsRefused()
    {
        VanillaStaging vanilla;
        QTemporaryDir cache;
        FakeInstaller installer;
        auto build = sampleBuild();
        build.installerUrl = QUrl(QStringLiteral("https://evil.example/forge-installer.jar"));
        ForgeInstallSetup setup;
        setup.gameRoot = vanilla.gameRoot;
        setup.cacheDirectory = cache.path();
        setup.javaExecutable = QStringLiteral("/opt/java17/bin/java");
        setup.javaMajor = 17;
        setup.download = FakeDownloader().fetch();
        setup.runInstaller = installer.runner();
        ForgeInstallResult result;
        QString error;
        QVERIFY(!installForgeBuild(build, setup, &result, &error));
        QCOMPARE(installer.calls, 0);
        QVERIFY(error.contains(QStringLiteral("官方")));

        // 下载到的内容与官方 .sha1 不符：不运行安装器。
        FakeDownloader downloader;
        auto good = sampleBuild();
        downloader.bodies.insert(good.installerUrl.toString(), QByteArray("tampered"));
        setup.gameRoot = vanilla.gameRoot;
        setup.download = downloader.fetch();
        QVERIFY(!installForgeBuild(good, setup, &result, &error));
        QCOMPARE(installer.calls, 0);
        QVERIFY(!error.isEmpty());
    }

    // 重试：上次失败留下的暂存内容不会让这次直接成功，重新运行安装器后才发布。
    void retryAfterFailureRunsInstallerAgain()
    {
        VanillaStaging vanilla;
        QTemporaryDir cache;
        FakeDownloader downloader;
        const QByteArray installerBody = "official installer jar bytes";
        auto build = sampleBuild();
        build.installerSha1 = QString::fromLatin1(digest(installerBody));
        downloader.bodies.insert(build.installerUrl.toString(), installerBody);

        FakeInstaller installer;
        installer.exitCode = 1;
        installer.writeProfile = false;
        ForgeInstallSetup setup;
        setup.gameRoot = vanilla.gameRoot;
        setup.cacheDirectory = cache.path();
        setup.javaExecutable = QStringLiteral("/opt/java17/bin/java");
        setup.javaMajor = 17;
        setup.download = downloader.fetch();
        setup.runInstaller = installer.runner();
        ForgeInstallResult result;
        QString error;
        QVERIFY(!installForgeBuild(build, setup, &result, &error));
        QCOMPARE(installer.calls, 1);

        installer.exitCode = 0;
        installer.writeProfile = true;
        QVERIFY2(installForgeBuild(build, setup, &result, &error), qPrintable(error));
        QCOMPARE(installer.calls, 2);
        QVERIFY(result.ok);
        QStringList issues;
        QVERIFY(forgeProfileReady(vanilla.gameRoot, installer.profileId, &issues, &error));
        // 安装器 jar 缓存复用，不重复下载。
        QCOMPARE(downloader.calls, 1);
    }

    // 发布完成标记：中断在发布阶段时，已存在的“半安装”目录不会被当成可玩。
    void partialPromotionIsNotReady()
    {
        VanillaStaging vanilla;
        FakeInstaller installer;
        const auto profileDir = QDir(vanilla.gameRoot)
                                    .filePath(QStringLiteral("versions/") + installer.profileId);
        installer.writeStaged(QDir(vanilla.gameRoot).filePath(QStringLiteral(".launcher/staging")));
        // 直接把暂存版本目录复制成看似完整的版本目录。
        const auto stagedDir = QDir(vanilla.gameRoot)
                                   .filePath(QStringLiteral(".launcher/staging/versions/")
                                             + installer.profileId);
        QDir().mkpath(profileDir);
        QFile::copy(QDir(stagedDir).filePath(installer.profileId + QStringLiteral(".json")),
                    QDir(profileDir).filePath(installer.profileId + QStringLiteral(".json")));
        writeFile(QDir(vanilla.gameRoot).filePath(QStringLiteral("libraries/") + installer.libraryPath), installer.library);
        QStringList issues;
        QString error;
        QVERIFY(forgeProfileReady(vanilla.gameRoot, installer.profileId, &issues, &error));

        // 发布标记存在时，同样的文件也不能被当成安装完成。
        writeFile(QDir(vanilla.gameRoot)
                      .filePath(QStringLiteral(".launcher/forge/") + installer.profileId
                                + QStringLiteral(".promoting")),
                  QByteArray("pending"));
        issues.clear();
        QVERIFY(!forgeProfileReady(vanilla.gameRoot, installer.profileId, &issues, &error));
        QVERIFY(!issues.isEmpty());
    }
    // 共享接缝：官方 Maven 构建映射到加载器目录，Forge 选择走同一入口。
    void seamCatalogExposesOfficialBuilds()
    {
        QTemporaryDir temp;
        FakeDownloader downloader;
        downloader.bodies.insert(forgeMavenMetadataUrl().toString(),
                                 fixture(QStringLiteral("maven-metadata.xml")));
        downloader.bodies.insert(forgePromotionsUrl().toString(),
                                 fixture(QStringLiteral("promotions_slim.json")));
        CatalogCache cache;
        cache.directory = temp.path();
        const auto catalog = forgeLoaderCatalog(QStringLiteral("1.20.1"), downloader.catalogFetch(),
                                                cache);
        QVERIFY(catalog.loaded);
        QCOMPARE(catalog.kind, LoaderKind::Forge);
        QCOMPARE(catalog.entries.size(), 5);
        QCOMPARE(catalog.entries.first().build, QStringLiteral("47.4.32"));
        QVERIFY(catalog.entries.first().recommended);
        QCOMPARE(catalog.entries.first().requiredJavaMajor, 17);
    }

    // 共享接缝：安装清单带上官方安装器、Java 要求与版本目录；错误配对在写入前拒绝。
    void seamResolveProducesLoaderBuildPlan()
    {
        QTemporaryDir temp;
        FakeDownloader downloader;
        const auto build = sampleBuild();
        downloader.bodies.insert(forgeMavenMetadataUrl().toString(),
                                 fixture(QStringLiteral("maven-metadata.xml")));
        downloader.bodies.insert(forgePromotionsUrl().toString(),
                                 fixture(QStringLiteral("promotions_slim.json")));
        downloader.bodies.insert(build.installerUrl.toString() + QStringLiteral(".sha1"),
                                 build.installerSha1.toLatin1());
        CatalogCache cache;
        cache.directory = temp.path();
        CatalogVersion base;
        base.id = QStringLiteral("1.20.1");
        LoaderSelection selection;
        selection.kind = LoaderKind::Forge;
        selection.build = QStringLiteral("47.4.32");
        InstallPlan plan;
        plan.javaMajor = 17;
        LoaderBuild resolved;
        QString error;
        QVERIFY2(resolveForgeLoaderBuild(selection, base, downloader.catalogFetch(), cache,
                                         vanillaRoot(temp.path()), QString(), &plan, &resolved,
                                         &error),
                 qPrintable(error));
        QCOMPARE(resolved.kind, LoaderKind::Forge);
        QCOMPARE(resolved.gameVersion, QStringLiteral("1.20.1"));
        QCOMPARE(resolved.fullId, QStringLiteral("1.20.1-forge-47.4.32"));
        QCOMPARE(resolved.build, QStringLiteral("47.4.32"));
        QCOMPARE(resolved.requiredJavaMajor, 17);
        QCOMPARE(resolved.installerSha1,
                 QStringLiteral("f0cc7ca229a7df939e17357ebf8078401879bd29"));
        QVERIFY(resolved.installerUrl.toString().startsWith(
            QStringLiteral("https://maven.minecraftforge.net/")));
        QVERIFY(resolved.versionDirectory.endsWith(
            QStringLiteral("/versions/1.20.1-forge-47.4.32")));
        QVERIFY(plan.category(QStringLiteral("Forge 安装器")));
        QVERIFY(!plan.notes.isEmpty());

        // 与游戏版本不匹配的构建在解析阶段就被拒绝，不产生任何写入。
        selection.build = QStringLiteral("1.12.2-14.23.5.2860");
        QVERIFY(!resolveForgeLoaderBuild(selection, base, downloader.catalogFetch(), cache,
                                        vanillaRoot(temp.path()), QString(), &plan, &resolved,
                                        &error));
        QVERIFY(!error.isEmpty());
    }

    // 共享接缝的安装入口：原版未准备好时拒绝，且不会启动安装器。
    void seamInstallRefusesWithoutVanilla()
    {
        QTemporaryDir temp;
        FakeInstaller installer;
        LoaderBuild build;
        build.kind = LoaderKind::Forge;
        build.gameVersion = QStringLiteral("1.20.1");
        build.build = QStringLiteral("47.4.32");
        build.fullId = QStringLiteral("1.20.1-forge-47.4.32");
        build.versionDirectory = QDir(temp.path()).filePath(
            QStringLiteral("versions/1.20.1-forge-47.4.32"));
        build.installerUrl = forgeInstallerUrl(QStringLiteral("1.20.1-47.4.32"));
        build.installerSha1 = QStringLiteral("f0cc7ca229a7df939e17357ebf8078401879bd29");
        LoaderInstallContext context;
        context.gameRoot = temp.path();
        context.download = FakeDownloader().fetch();
        LoaderInstallResult result;
        QString error;
        QVERIFY(!installForgeLoaderBuild(build, context, &result, &error));
        QVERIFY(!result.ok);
        QVERIFY(!error.isEmpty());
        QVERIFY(error.contains(QStringLiteral("1.20.1")));
    }

};

QTEST_GUILESS_MAIN(TestForge)
#include "tst_forge.moc"
