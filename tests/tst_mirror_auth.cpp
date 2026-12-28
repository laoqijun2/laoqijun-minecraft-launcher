// 工单 35：微软登录与镜像切换的联合回归（控制器层）。
//
// 这组用例不再驱动经典 Home / CatalogDialog，而是通过控制器与核心 API 完成同一批语义：
// - AccountsController 注入可控官方登录响应与虚构凭据（FakeMicrosoft，不联网）；
// - DownloadController 注入可控的官方源 / BMCLAPI 取数与下载响应（Traffic，记录每个实际请求地址）；
// - InstancesController 负责就绪检查、在线身份启动参数、窗口意图与可复制诊断。
//
// 覆盖：登录成功/失败/重试/手动换号；首选镜像安装时损坏内容换源、缺包换源；
// 锁定来源时未授权前不向镜像发请求、获得授权后仅该文件临时换源；在线身份启动；
// 诊断文本与标准输出、日志文件都不含虚构凭据；认证请求只发往官方服务，
// 下载/镜像请求不携带身份凭据。
//
// 正式接入资格下的真实微软登录联测仍由工单 35 的真实验证验收；本套件全部使用
// 虚构凭据与可控响应。测试工程不链接 Qt Network，因此不可能发出真实登录请求。

#include "accountscontroller.h"
#include "auth.h"
#include "downloadcontroller.h"
#include "instancescontroller.h"
#include "launch.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QSignalSpy>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <QUrlQuery>
#include <QtTest>
#include <functional>
#include <memory>

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {

QString sha1Hex(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

void putFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("fixture file could not be written");
}

QString readText(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

QStringList filesUnder(const QString &root)
{
    QStringList files;
    QDirIterator it(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) files << it.next();
    return files;
}

QString capturedArgument(const QString &capture, const QString &option)
{
    QFile file(capture + "/args.txt");
    if (!file.open(QIODevice::ReadOnly)) return {};
    const auto args = QString::fromUtf8(file.readAll()).split('\n', Qt::SkipEmptyParts);
    const auto index = args.indexOf(option);
    return index < 0 ? QString() : args.value(index + 1);
}

// 非断言式等待：用于标准输出捕获期间，避免失败信息本身混入捕获或提前返回。
bool waitFor(const std::function<bool()> &done, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > timeoutMs) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(10);
    }
    return true;
}

// 捕获标准输出与标准错误：写入临时文件，stop() 恢复并返回捕获内容。
class StdioCapture {
public:
    ~StdioCapture() { if (active) stop(); }

    bool start()
    {
#ifdef Q_OS_UNIX
        fflush(stdout);
        fflush(stderr);
        path = temp.filePath("stdio.txt");
        fd = ::open(QFile::encodeName(path).constData(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
        if (fd < 0) return false;
        savedOut = ::dup(STDOUT_FILENO);
        savedErr = ::dup(STDERR_FILENO);
        if (savedOut < 0 || savedErr < 0) return false;
        ::dup2(fd, STDOUT_FILENO);
        ::dup2(fd, STDERR_FILENO);
        active = true;
        return true;
#else
        return true;
#endif
    }

    QByteArray stop()
    {
#ifdef Q_OS_UNIX
        if (!active) return {};
        fflush(stdout);
        fflush(stderr);
        ::dup2(savedOut, STDOUT_FILENO);
        ::dup2(savedErr, STDERR_FILENO);
        ::close(savedOut);
        ::close(savedErr);
        ::close(fd);
        active = false;
        return readText(path).toUtf8();
#else
        return {};
#endif
    }

private:
    QTemporaryDir temp;
    QString path;
    int fd = -1;
    int savedOut = -1;
    int savedErr = -1;
    bool active = false;
};

QString secretLeak(const QString &context, const QString &text, const QStringList &secrets)
{
    for (const auto &secret : secrets) {
        if (text.contains(secret))
            return context + QString(" 泄露了虚构凭据：") + secret;
    }
    return {};
}

#define VERIFY_NO_SECRETS(context, text, secrets)                                            \
    do {                                                                                    \
        const auto leak = secretLeak((context), (text), (secrets));                         \
        QVERIFY2(leak.isEmpty(), qPrintable(leak));                                         \
    } while (false)

// 本机已有的假 Java 运行时：记录收到的参数，按测试脚本输出，绝不运行真实游戏。
class LocalGame {
public:
    QTemporaryDir temp;
    QString game = temp.filePath("游戏");
    QString version = game + "/versions/1.20.1";
    QString java = temp.filePath("jdk");
    QString capture = temp.filePath("capture");

    LocalGame()
    {
        QDir().mkpath(capture);
        const QByteArray versionJson = QJsonDocument(QJsonObject{
            {"id", "1.20.1"},
            {"type", "release"},
            {"mainClass", "net.minecraft.client.main.Main"},
            {"arguments", QJsonObject{
                {"game", QJsonArray{"--version", "--username", "${auth_player_name}",
                                    "--gameDir", "${game_directory}", "--uuid", "${auth_uuid}",
                                    "--accessToken", "${auth_access_token}", "--userType", "${user_type}",
                                    "--xuid", "${auth_xuid}", "--clientId", "${clientid}"}},
                {"jvm", QJsonArray{"-cp"}}}},
            {"javaVersion", QJsonObject{{"majorVersion", 17}}},
            {"downloads", QJsonObject{{"client", QJsonObject{{"size", 3}}}}},
            {"libraries", QJsonArray{QJsonObject{
                {"downloads", QJsonObject{{"artifact", QJsonObject{
                    {"path", "core.jar"}, {"size", 3}}}}}}}},
            {"assetIndex", QJsonObject{{"id", "5"}}},
        }).toJson();
        putFile(version + "/1.20.1.json", versionJson);
        putFile(game + "/libraries/core.jar", "lib");
        putFile(game + "/assets/indexes/5.json",
                QJsonDocument(QJsonObject{{"objects", QJsonObject{
                    {"a.ogg", QJsonObject{{"hash", "a9993e364706816aba3e25717850c26c9cd0d89d"},
                                            {"size", 3}}}}}}).toJson());
        putFile(game + "/assets/objects/a9/a9993e364706816aba3e25717850c26c9cd0d89d", "abc");
        putFile(java + "/release",
                "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\""
                    + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
        scriptJava("printf 'Setting user: captured\\n'\n");
    }

    void complete() { putFile(version + "/1.20.1.jar", "abc"); }

    void scriptJava(const QByteArray &body)
    {
        QFile::remove(java + "/bin/java");
        putFile(java + "/bin/java", "#!/bin/sh\nprintf '%s\\n' \"$@\" > \""
                                        + capture.toUtf8() + "/args.txt\"\n" + body);
        QFile::setPermissions(java + "/bin/java",
                              QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                  | QFileDevice::ExeOwner);
    }

    QString javaExecutable() const { return java + "/bin/java"; }
};

// 可安装的 1.20.1 内容与全部地址改写结果。官方源与 BMCLAPI 地址都按 download.cpp 的
// 来源规则生成，避免测试自己猜镜像地址。
struct Content {
    QByteArray clientBytes = "client-good-35";
    QByteArray libraryBytes = "library-good-35";
    QByteArray assetBytes = "asset-good-35";
    QByteArray corruptBytes = "CORRUPT-CONTENT-35";

    QString clientSha;
    QString librarySha;
    QString assetSha;
    QString assetDirectory;
    QByteArray indexBody;
    QByteArray versionBody;
    QByteArray manifestBody;

    QUrl officialManifest;
    QUrl officialVersion;
    QUrl officialIndex;
    QUrl officialClient;
    QUrl officialLibrary;
    QUrl officialAsset;
    QUrl mirrorManifest;
    QUrl mirrorVersion;
    QUrl mirrorIndex;
    QUrl mirrorClient;
    QUrl mirrorLibrary;
    QUrl mirrorAsset;

    QHash<QString, QByteArray> catalogBodies;
    QHash<QString, QByteArray> fileBodies;

    Content()
    {
        clientSha = sha1Hex(clientBytes);
        librarySha = sha1Hex(libraryBytes);
        assetSha = sha1Hex(assetBytes);
        assetDirectory = assetSha.left(2);
        officialManifest = QUrl("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json");
        officialVersion = QUrl("https://piston-meta.mojang.com/v1/packages/v/1.20.1.json");
        officialIndex = QUrl("https://piston-meta.mojang.com/v1/packages/i/5.json");
        officialClient = QUrl("https://piston-data.mojang.com/v1/objects/c/client.jar");
        officialLibrary = QUrl("https://libraries.minecraft.net/a/b/1/b-1.jar");
        officialAsset = QUrl(QString("https://resources.download.minecraft.net/%1/%2")
                                 .arg(assetDirectory, assetSha));
        mirrorManifest = sourceUrl(officialManifest, DownloadSource::BmclApi);
        mirrorVersion = sourceUrl(officialVersion, DownloadSource::BmclApi);
        mirrorIndex = sourceUrl(officialIndex, DownloadSource::BmclApi);
        mirrorClient = sourceUrl(officialClient, DownloadSource::BmclApi);
        mirrorLibrary = sourceUrl(officialLibrary, DownloadSource::BmclApi);
        mirrorAsset = sourceUrl(officialAsset, DownloadSource::BmclApi);

        indexBody = QJsonDocument(QJsonObject{{"objects", QJsonObject{
            {"test.txt", QJsonObject{{"hash", assetSha}, {"size", assetBytes.size()}}}}}})
                        .toJson();
        const auto indexSha = sha1Hex(indexBody);
        versionBody = QJsonDocument(QJsonObject{
            {"id", "1.20.1"},
            {"type", "release"},
            {"mainClass", "net.minecraft.client.main.Main"},
            {"javaVersion", QJsonObject{{"majorVersion", 17}}},
            {"arguments", QJsonObject{
                {"game", QJsonArray{
                    "--version", "--username", "${auth_player_name}",
                    "--gameDir", "${game_directory}", "--uuid", "${auth_uuid}",
                    "--accessToken", "${auth_access_token}", "--userType", "${user_type}",
                    "--xuid", "${auth_xuid}", "--clientId", "${clientid}"}},
                {"jvm", QJsonArray{"-cp"}}}},
            {"downloads", QJsonObject{{"client", QJsonObject{
                {"url", officialClient.toString()},
                {"sha1", clientSha},
                {"size", clientBytes.size()}}}}},
            {"libraries", QJsonArray{QJsonObject{
                {"name", "a:b:1"},
                {"downloads", QJsonObject{{"artifact", QJsonObject{
                    {"path", "a/b/1/b-1.jar"},
                    {"url", officialLibrary.toString()},
                    {"sha1", librarySha},
                    {"size", libraryBytes.size()}}}}}}}},
            {"assetIndex", QJsonObject{{"id", "5"},
                                       {"url", officialIndex.toString()},
                                       {"sha1", indexSha},
                                       {"size", indexBody.size()}}}}).toJson();
        manifestBody = QJsonDocument(QJsonObject{
            {"latest", QJsonObject{{"release", "1.20.1"}, {"snapshot", "1.20.1"}}},
            {"versions", QJsonArray{QJsonObject{
                {"id", "1.20.1"},
                {"type", "release"},
                {"url", officialVersion.toString()},
                {"sha1", sha1Hex(versionBody)}}}}}).toJson();

        for (const auto &url : {officialManifest, mirrorManifest})
            catalogBodies.insert(url.toString(), manifestBody);
        for (const auto &url : {officialVersion, mirrorVersion})
            catalogBodies.insert(url.toString(), versionBody);
        for (const auto &url : {officialIndex, mirrorIndex})
            catalogBodies.insert(url.toString(), indexBody);

        for (const auto &url : {officialClient, mirrorClient})
            fileBodies.insert(url.toString(), clientBytes);
        for (const auto &url : {officialLibrary, mirrorLibrary})
            fileBodies.insert(url.toString(), libraryBytes);
        for (const auto &url : {officialAsset, mirrorAsset})
            fileBodies.insert(url.toString(), assetBytes);
        if (mirrorAsset == officialAsset) {
            // 未镜像的地址不会出现在这里；显式提醒夹具维护者。
            qFatal("asset URL was not rewritten for BMCLAPI");
        }
    }
};

// 可控取数/下载接缝：记录每个请求地址，按测试设置返回正常内容、损坏内容或失败。
class Traffic {
public:
    Content content;
    QHash<QString, QByteArray> catalogBodies;
    QHash<QString, QByteArray> fileBodies;
    QHash<QString, QString> failures;
    QSet<QString> corruptUrls;

    Traffic()
    {
        catalogBodies = content.catalogBodies;
        fileBodies = content.fileBodies;
    }

    CatalogFetch catalogFetch()
    {
        return [this](const QUrl &url, QByteArray *body, QString *error) {
            {
                QMutexLocker lock(&mutex);
                catalogRequests << url.toString();
            }
            if (!catalogBodies.contains(url.toString())) {
                *error = QString("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = catalogBodies.value(url.toString());
            return true;
        };
    }

    DownloadFetch downloadFetch()
    {
        return [this](const QUrl &url, const DownloadResume &, DownloadResponse *response,
                      QString *error) {
            {
                QMutexLocker lock(&mutex);
                downloadRequests << url.toString();
            }
            const auto key = url.toString();
            if (corruptUrls.contains(key)) {
                response->body = content.corruptBytes;
                response->partial = false;
                response->totalSize = content.corruptBytes.size();
                return true;
            }
            if (failures.contains(key)) {
                *error = failures.value(key);
                return false;
            }
            if (!fileBodies.contains(key)) {
                *error = QString("HTTP 404：%1").arg(key);
                return false;
            }
            const auto bytes = fileBodies.value(key);
            response->body = bytes;
            response->partial = false;
            response->totalSize = bytes.size();
            return true;
        };
    }

    QStringList catalogUrls()
    {
        QMutexLocker lock(&mutex);
        return catalogRequests;
    }

    QStringList downloadUrls()
    {
        QMutexLocker lock(&mutex);
        return downloadRequests;
    }

    QStringList allUrls()
    {
        QMutexLocker lock(&mutex);
        return catalogRequests + downloadRequests;
    }

private:
    QMutex mutex;
    QStringList catalogRequests;
    QStringList downloadRequests;
};

void respondJson(AuthResponse *response, int status, const QJsonObject &object)
{
    response->status = status;
    response->body = QJsonDocument(object).toJson(QJsonDocument::Compact);
}

class FakeMicrosoftCallback : public AuthCallback {
public:
    QUrl uri = QUrl("http://127.0.0.1:38251/callback");
    QUrl redirect;
    QString error;
    bool cancelled = false;

    QUrl redirectUri() const override { return uri; }
    AuthCallbackResult wait() override
    {
        AuthCallbackResult result;
        result.redirect = redirect;
        result.error = error;
        result.cancelled = cancelled;
        return result;
    }
    void cancel() override { cancelled = true; }
};

// 可控官方响应 + 虚构凭据 + 虚构浏览器/本地回调；协议细节由 tst_auth 覆盖。
class FakeMicrosoft {
public:
    QMutex mutex;
    QList<AuthRequest> requests;
    QList<QUrl> browserUrls;
    MicrosoftAppConfig config;
    QString callbackUri = "http://127.0.0.1:38251/callback";
    QByteArray microsoftToken = "fake-microsoft-token-35";
    QByteArray minecraftToken = "fake-minecraft-token-35";
    QString authorizationCode = "fake-auth-code-35";
    QString profileName = "Alex";
    QString profileId = "0123456789abcdef0123456789abcdef";
    bool networkFailure = false;
    bool entitlementMissing = false;
    bool cancelInBrowser = false;
    std::shared_ptr<FakeMicrosoftCallback> callback;

    FakeMicrosoft() { config.clientId = "fake-client-id-35"; }

    MicrosoftAuthSetup setup()
    {
        MicrosoftAuthSetup setup;
        setup.config = config;
        setup.http = [this](const AuthRequest &request, AuthResponse *response) {
            QMutexLocker lock(&mutex);
            requests.append(request);
            if (networkFailure) {
                response->error = "模拟网络不可达";
                return false;
            }
            return answer(request, response);
        };
        setup.browser = [this](const QUrl &url) {
            QMutexLocker lock(&mutex);
            browserUrls.append(url);
            if (callback && url.path().endsWith("/authorize")) {
                const QUrlQuery query(url);
                callback->redirect =
                    QUrl(callbackUri + QString("?code=") + authorizationCode
                         + QString("&state=")
                         + query.queryItemValue(QString("state"), QUrl::FullyDecoded));
                if (cancelInBrowser) callback->cancelled = true;
            }
            return true;
        };
        setup.callback = [this](QString *error) -> std::shared_ptr<AuthCallback> {
            QMutexLocker lock(&mutex);
            auto created = std::make_shared<FakeMicrosoftCallback>();
            created->uri = QUrl(callbackUri);
            callback = created;
            if (error) error->clear();
            return created;
        };
        return setup;
    }

    QList<AuthRequest> recorded()
    {
        QMutexLocker lock(&mutex);
        return requests;
    }

    QList<QUrl> opened()
    {
        QMutexLocker lock(&mutex);
        return browserUrls;
    }

    int requestCount()
    {
        QMutexLocker lock(&mutex);
        return requests.size();
    }

    QStringList secrets() const
    {
        return {QString::fromLatin1(microsoftToken), QString::fromLatin1(minecraftToken),
                authorizationCode};
    }

private:
    bool answer(const AuthRequest &request, AuthResponse *response)
    {
        const auto host = request.url.host();
        const auto path = request.url.path();
        if (path.endsWith("/oauth2/v2.0/token")) {
            respondJson(response, 200,
                        QJsonObject{{"access_token",
                                     QString::fromLatin1(microsoftToken)}});
            return true;
        }
        if (host == "user.auth.xboxlive.com" || host == "xsts.auth.xboxlive.com") {
            respondJson(response, 200,
                        QJsonObject{{"Token", "fake-xsts-token"},
                                    {"DisplayClaims",
                                     QJsonObject{{"xui",
                                                  QJsonArray{QJsonObject{
                                                      {"uhs", "fake-uhs"},
                                                      {"xid", "fake-xuid"}}}}}}});
            return true;
        }
        if (path.endsWith("/authentication/login_with_xbox")) {
            respondJson(response, 200,
                        QJsonObject{{"access_token",
                                     QString::fromLatin1(minecraftToken)}});
            return true;
        }
        if (path.endsWith("/entitlements/mcstore")) {
            QJsonArray items;
            if (!entitlementMissing)
                items.append(QJsonObject{{"name", "game_minecraft"}});
            respondJson(response, 200, QJsonObject{{"items", items}});
            return true;
        }
        if (path.endsWith("/minecraft/profile")) {
            respondJson(response, 200,
                        QJsonObject{{"id", profileId}, {"name", profileName}});
            return true;
        }
        response->status = 404;
        return true;
    }
};

const QStringList knownAuthHosts = msauth::officialHosts();

bool isAuthHost(const QString &host)
{
    return knownAuthHosts.contains(host);
}

const QStringList downloadHosts{
    "bmclapi2.bangbang93.com",
    "piston-meta.mojang.com",
    "piston-data.mojang.com",
    "libraries.minecraft.net",
    "resources.download.minecraft.net",
};

QString downloadUrlProblem(const QStringList &urls, const FakeMicrosoft &microsoft)
{
    for (const auto &text : urls) {
        const QUrl url(text);
        if (!url.isValid()) return QString("无效地址：") + text;
        if (isAuthHost(url.host()))
            return QString("下载/元数据请求发往了认证主机：") + text;
        if (!url.userInfo().isEmpty() || !url.query().isEmpty())
            return QString("下载/元数据地址携带了额外凭据或查询参数：") + text;
        for (const auto &secret : microsoft.secrets()) {
            if (text.contains(secret))
                return QString("下载/元数据地址泄露了虚构凭据：") + text;
        }
    }
    return {};
}

DownloadOptions quickOptions(int retries)
{
    DownloadOptions options;
    options.retries = retries;
    options.retryDelayMs = 0;
    options.sourceSwitchDelayMs = 0;
    options.slowSourceSwitch = false;
    return options;
}

InstancesControllerOptions instancesOptions(const LocalGame &local)
{
    InstancesControllerOptions options;
    options.instancesFile = local.temp.filePath("instances.json");
    options.instancesRoot = local.temp.filePath("instances");
    options.windowSettingsFile = local.temp.filePath("window.json");
    options.javaPath = local.java;
    options.readOnboardingJava = false;
    options.autoCheckOnRestore = false;
    return options;
}

// 安装 + 启动的公共夹具：控制器与注入接缝都指向临时目录，不联网。
struct Session {
    LocalGame local;
    Traffic traffic;
    FakeMicrosoft microsoft;
    AccountsController accounts;
    QString installRoot = local.temp.filePath("managed");
    QString cacheRoot = local.temp.filePath("catalog");
    QString sourceFile = local.temp.filePath("source.json");

    Session()
    {
        accounts.setMicrosoftAuthSetup(microsoft.setup());
    }

    DownloadSourcePolicy policy() const
    {
        return DownloadSourcePolicy::automatic(DownloadSource::BmclApi);
    }

    std::unique_ptr<DownloadController> downloads(const DownloadSourcePolicy &policy)
    {
        CatalogSetup catalog;
        catalog.fetch = traffic.catalogFetch();
        catalog.cache = CatalogCache{cacheRoot};
        catalog.source = policy;
        InstallSetup install;
        install.fetch = traffic.catalogFetch();
        install.download = traffic.downloadFetch();
        install.source = policy;
        install.gameRoot = installRoot;
        install.javaRoot = local.temp.filePath("java");
        install.systemJava = local.javaExecutable();
        auto controller = std::make_unique<DownloadController>(catalog, install);
        controller->setDownloadOptions(quickOptions(0));
        return controller;
    }

    QString versionDirectory() const { return installRoot + "/versions/1.20.1"; }

    bool login(const QString &context, QString *leak)
    {
        StdioCapture capture;
        if (!capture.start()) return false;
        accounts.signInMicrosoft();
        const bool finished = waitFor([this] {
            return !accounts.signInPending() && accounts.signedInMicrosoft();
        }, 10000);
        const auto captured = capture.stop();
        if (leak) *leak = secretLeak(context, QString::fromUtf8(captured), microsoft.secrets());
        return finished;
    }
};

} // namespace

class MirrorAuthTests : public QObject {
    Q_OBJECT

private slots:
    // 工单 35 联测 A：登录成功后首选 BMCLAPI 安装。镜像返回损坏的客户端内容时
    // 只为该文件换到官方源；镜像缺资源时换官方源；依赖库确实来自镜像。
    // 安装后以确认过的在线身份启动，并核对日志、诊断与标准输出都脱敏。
    void mirrorFallbackCorruptFileAndOnlineLaunch()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Session session;
        auto &local = session.local;
        auto &traffic = session.traffic;
        auto &content = traffic.content;
        auto &microsoft = session.microsoft;
        auto &accounts = session.accounts;
        // 镜像客户端内容损坏（无法通过大小/SHA1 校验）；镜像资源对象超时。
        traffic.corruptUrls.insert(content.mirrorClient.toString());
        traffic.failures.insert(content.mirrorAsset.toString(), QString("模拟镜像超时"));

        // 1) 微软登录成功：控制器确认了 Xbox 档案、游戏资格与玩家档案。
        QString loginLeak;
        QVERIFY2(session.login(QString("登录期间标准输出"), &loginLeak),
                 "微软登录没有在预期时间内完成");
        QVERIFY2(loginLeak.isEmpty(), qPrintable(loginLeak));
        QCOMPARE(accounts.currentAccountKind(), QString("microsoft"));
        QCOMPARE(accounts.currentAccountName(), microsoft.profileName);
        QVERIFY(accounts.signedInMicrosoft());
        const auto identity = accounts.currentIdentity();
        QVERIFY(identity.online);
        QCOMPARE(identity.username, microsoft.profileName);
        QCOMPARE(identity.uuid, microsoft.profileId);
        QCOMPARE(identity.accessToken, QString::fromLatin1(microsoft.minecraftToken));
        QCOMPARE(identity.userType, QString("msa"));
        QCOMPARE(identity.xuid, QString("fake-xuid"));
        QCOMPARE(identity.clientId, QString("fake-client-id-35"));
        // 已请求资格确认与档案读取，且全部请求只发往官方主机。
        bool sawEntitlements = false;
        bool sawProfile = false;
        for (const auto &request : microsoft.recorded()) {
            QVERIFY2(msauth::officialHosts().contains(request.url.host()),
                     qPrintable(request.url.toString()));
            if (request.url.path().endsWith("/entitlements/mcstore"))
                sawEntitlements = true;
            if (request.url.path().endsWith("/minecraft/profile"))
                sawProfile = true;
        }
        QVERIFY(sawEntitlements);
        QVERIFY(sawProfile);
        QVERIFY(!microsoft.opened().isEmpty());
        QCOMPARE(microsoft.opened().first().host(), QString("login.microsoftonline.com"));
        // 登录完成后，还没有发起任何下载或镜像请求。
        QVERIFY(traffic.allUrls().isEmpty());

        // 2) 以首选 BMCLAPI 安装；损坏内容与失败只影响对应文件。
        const auto policy = session.policy();
        auto downloadsPtr = session.downloads(policy);
        auto &downloads = *downloadsPtr;
        QSignalSpy successSpy(&downloads, &DownloadController::installSucceeded);
        QSignalSpy failedSpy(&downloads, &DownloadController::installFailed);
        {
            StdioCapture capture;
            QVERIFY(capture.start());
            downloads.loadCatalog();
            QVERIFY(waitFor([&] { return downloads.catalogLoaded() && !downloads.catalogLoading(); }, 8000));
            QVERIFY2(waitFor([&] { return downloads.previewReady() || downloads.previewBlocked(); }, 8000),
                     "版本预览没有在预期时间内完成");
            QVERIFY2(downloads.installReady(), qPrintable(downloads.installBlockedReason()));
            QVERIFY(downloads.install());
            const bool finished = waitFor([&] {
                return downloads.installState() == QString("succeeded")
                    || downloads.installState() == QString("failed");
            }, 20000);
            const auto captured = capture.stop();
            QVERIFY2(finished, "安装没有在预期时间内完成");
            VERIFY_NO_SECRETS("安装期间标准输出", QString::fromUtf8(captured),
                              microsoft.secrets());
        }
        QVERIFY2(downloads.installState() == QString("succeeded"),
                 qPrintable(downloads.installError()));
        QCOMPARE(successSpy.count(), 1);
        QCOMPARE(failedSpy.count(), 0);
        const auto summary = downloads.installSummaryText();
        QVERIFY2(summary.contains("首选 BMCLAPI"), qPrintable(summary));
        QVERIFY2(summary.contains("BMCLAPI"), qPrintable(summary));
        QVERIFY2(summary.contains("官方源"), qPrintable(summary));
        QVERIFY2(summary.contains("换源"), qPrintable(summary));
        QCOMPARE(downloads.installResult().value("versionDirectory").toString(),
                 session.versionDirectory());

        // 目标内容正确；损坏内容没有被发布，也没有留在目标目录里。
        QCOMPARE(readText(session.versionDirectory() + "/1.20.1.jar").toUtf8(),
                 content.clientBytes);
        QCOMPARE(readText(session.installRoot + "/libraries/a/b/1/b-1.jar").toUtf8(),
                 content.libraryBytes);
        QCOMPARE(readText(session.installRoot + "/assets/objects/" + content.assetDirectory
                          + "/" + content.assetSha).toUtf8(),
                 content.assetBytes);
        for (const auto &path : filesUnder(session.installRoot)) {
            QVERIFY2(!readText(path).contains("CORRUPT-CONTENT-35"), qPrintable(path));
        }

        // 3) 核对实际请求目的地：镜像损坏/缺包时只对受影响文件换到官方源；
        // 依赖库由镜像取得且没有再请求官方源。下载请求不含任何身份凭据。
        const auto downloadUrls = traffic.downloadUrls();
        QVERIFY2(downloadUrls.contains(content.mirrorClient.toString()), "应先向镜像请求客户端");
        QVERIFY2(downloadUrls.contains(content.officialClient.toString()), "客户端应换到官方源");
        QVERIFY2(downloadUrls.contains(content.mirrorLibrary.toString()), "依赖库应来自镜像");
        QVERIFY2(!downloadUrls.contains(content.officialLibrary.toString()),
                 "镜像成功后不应再请求官方依赖库");
        QVERIFY2(downloadUrls.contains(content.mirrorAsset.toString()), "资源应先向镜像请求");
        QVERIFY2(downloadUrls.contains(content.officialAsset.toString()), "资源应换到官方源");
        QVERIFY2(downloadUrlProblem(traffic.allUrls(), microsoft).isEmpty(),
                 qPrintable(downloadUrlProblem(traffic.allUrls(), microsoft)));
        for (const auto &url : traffic.downloadUrls())
            QVERIFY2(downloadHosts.contains(QUrl(url).host()), qPrintable(url));
        for (const auto &url : traffic.catalogUrls()) {
            const auto host = QUrl(url).host();
            QVERIFY2(downloadHosts.contains(host)
                         || host == QString("meta.fabricmc.net")
                         || host == QString("meta.quiltmc.org")
                         || host == QString("dl.liteloader.com")
                         || host == QString("repo.liteloader.com")
                         || host == QString("repo.maven.apache.org")
                         || host == QString("maven.minecraftforge.net")
                         || host == QString("meta.legacyfabric.net")
                         || host == QString("maven.legacyfabric.net")
                         || host == QString("maven.neoforged.net")
                         || host == QString("optifine.net")
                         || host == QString("launchermeta.mojang.com"),
                     qPrintable(url));
        }
        for (const auto &request : microsoft.recorded()) {
            QVERIFY2(!downloadHosts.contains(request.url.host()),
                     qPrintable(request.url.toString()));
        }

        // 4) 安装完成后以新版本准备实例；在线身份保持选中。
        InstancesController instances(instancesOptions(local));
        instances.setIdentityProvider([&accounts] { return accounts.currentIdentity(); });
        QString copiedDiagnostics;
        instances.setClipboardHandler([&copiedDiagnostics](const QString &text) {
            copiedDiagnostics = text;
        });
        instances.chooseVersion(session.versionDirectory());
        QTRY_VERIFY_WITH_TIMEOUT(instances.ready(), 8000);
        QCOMPARE(instances.badgeText(), QString("文件检查通过"));
        QCOMPARE(accounts.currentAccountName(), microsoft.profileName);
        QVERIFY(instances.canLaunch());

        // 5) 以在线身份启动：假 Java 收到确认过的身份参数；日志与标准输出脱敏。
        const QByteArray mcToken = microsoft.minecraftToken;
        local.scriptJava("printf 'Setting user: captured\\n'\n"
                         "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                         "printf 'accessToken=%s\\n' '" + mcToken + "'\n"
                         "printf 'Authorization: Bearer " + mcToken + "'\n"
                         "printf 'refresh_token=%s\\n' '"
                         + microsoft.microsoftToken + "'\n");
        {
            StdioCapture capture;
            QVERIFY(capture.start());
            QVERIFY(instances.launch());
            const bool ran = waitFor([&] {
                return capturedArgument(local.capture, "--username") == microsoft.profileName
                    && instances.badgeText() == QString("游戏已退出");
            }, 12000);
            const auto captured = capture.stop();
            QVERIFY2(ran, "在线身份启动没有在预期时间内完成");
            VERIFY_NO_SECRETS("启动期间标准输出", QString::fromUtf8(captured),
                              microsoft.secrets());
        }
        QCOMPARE(capturedArgument(local.capture, "--username"), microsoft.profileName);
        QCOMPARE(capturedArgument(local.capture, "--uuid"), microsoft.profileId);
        QCOMPARE(capturedArgument(local.capture, "--accessToken"),
                 QString::fromLatin1(microsoft.minecraftToken));
        QCOMPARE(capturedArgument(local.capture, "--userType"), QString("msa"));
        QCOMPARE(capturedArgument(local.capture, "--xuid"), QString("fake-xuid"));
        QCOMPARE(capturedArgument(local.capture, "--clientId"),
                 QString("fake-client-id-35"));

        // 写出的日志文件保留可读上下文但隐藏了凭据。
        QStringList logFiles;
        for (const auto &file : filesUnder(local.temp.filePath("instances"))) {
            if (QFileInfo(file).fileName().startsWith("launcher-")) logFiles << file;
        }
        QVERIFY2(!logFiles.isEmpty(), "应写出游戏日志文件");
        bool sawRedaction = false;
        for (const auto &file : logFiles) {
            const auto text = readText(file);
            if (text.contains("[已隐藏]")) sawRedaction = true;
            VERIFY_NO_SECRETS("日志文件 " + file, text, microsoft.secrets());
        }
        QVERIFY2(sawRedaction, "日志中的凭据应替换为脱敏占位");

        // 6) 启动前失败：可复制诊断、诊断文本与标准输出都经过脱敏。
        QTRY_VERIFY_WITH_TIMEOUT(instances.canLaunch(), 8000);
        local.scriptJava("printf 'accessToken=%s\\n' '" + mcToken + "'\n"
                         "printf 'Error: could not find or load main class\\n'\n"
                         "exit 1\n");
        {
            StdioCapture capture;
            QVERIFY(capture.start());
            QVERIFY(instances.launch());
            const bool failed = waitFor([&] {
                return instances.launchState() == QString("failed");
            }, 12000);
            const auto captured = capture.stop();
            QVERIFY2(failed, "启动失败路径没有在预期时间内出现");
            VERIFY_NO_SECRETS("失败期间标准输出", QString::fromUtf8(captured),
                              microsoft.secrets());
        }
        QVERIFY(instances.copyDiagnosticsToClipboard());
        QVERIFY2(copiedDiagnostics.contains("恢复建议"), qPrintable(copiedDiagnostics));
        QVERIFY2(copiedDiagnostics.contains("原因："), qPrintable(copiedDiagnostics));
        QVERIFY2(copiedDiagnostics.contains("提前退出"), qPrintable(copiedDiagnostics));
        VERIFY_NO_SECRETS("可复制诊断", copiedDiagnostics, microsoft.secrets());
        const auto shown = instances.diagnosticsText();
        QVERIFY2(shown.contains("恢复建议"), qPrintable(shown));
        VERIFY_NO_SECRETS("诊断文本", shown, microsoft.secrets());
        // 应用数据文件（账号、设置、日志）都不含虚构凭据。
        for (const auto &file : filesUnder(qEnvironmentVariable("HOME"))) {
            VERIFY_NO_SECRETS("应用数据文件 " + file, readText(file), microsoft.secrets());
        }
        for (const auto &file : filesUnder(local.temp.filePath("instances"))) {
            VERIFY_NO_SECRETS("启动数据文件 " + file, readText(file), microsoft.secrets());
        }
        // 再次核对认证与文件的请求目的地没有互相串门。
        for (const auto &request : microsoft.recorded()) {
            QVERIFY2(msauth::officialHosts().contains(request.url.host()),
                     qPrintable(request.url.toString()));
        }
        QVERIFY2(downloadUrlProblem(traffic.allUrls(), microsoft).isEmpty(),
                 qPrintable(downloadUrlProblem(traffic.allUrls(), microsoft)));
    }

    // 工单 35 联测 B：账号验证失败（资格未确认）、网络失败、重试成功与手动改选。
    // 失败不自动改用离线身份；失败提示不含凭据；在线身份不落盘。
    void failedSignInRetryAndManualSwitchStaySanitized()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Session session;
        auto &local = session.local;
        auto &microsoft = session.microsoft;
        auto &accounts = session.accounts;
        local.complete();
        local.scriptJava("printf 'Setting user: captured\\n'\n");
        microsoft.entitlementMissing = true;
        QVERIFY(accounts.createOrSelectOfflineAccount(QString("Alice")));
        QCOMPARE(accounts.currentAccountKind(), QString("offline"));
        QCOMPARE(accounts.currentAccountName(), QString("Alice"));

        InstancesController instances(instancesOptions(local));
        instances.setIdentityProvider([&accounts] { return accounts.currentIdentity(); });
        instances.chooseVersion(local.version);
        QTRY_VERIFY_WITH_TIMEOUT(instances.ready(), 8000);
        QVERIFY(instances.canLaunch());

        // 1) 资格未确认：官方 mcstore 返回空列表。
        {
            StdioCapture capture;
            QVERIFY(capture.start());
            accounts.signInMicrosoft();
            const bool firstDone = waitFor([&] {
                return !accounts.signInPending() && accounts.hasFailure();
            }, 10000);
            const auto captured = capture.stop();
            QVERIFY2(firstDone, "资格未确认的失败没有及时结束");
            VERIFY_NO_SECRETS("登录期间标准输出", QString::fromUtf8(captured),
                              microsoft.secrets());
        }
        QCOMPARE(accounts.currentAccountKind(), QString("offline"));
        QCOMPARE(accounts.currentAccountName(), QString("Alice"));
        QCOMPARE(accounts.currentIdentity().online, false);
        QVERIFY(accounts.hasFailure());
        QVERIFY2(accounts.failureText().contains("资格"), qPrintable(accounts.failureText()));
        QVERIFY(!accounts.failureSuggestion().isEmpty());
        VERIFY_NO_SECRETS("资格失败提示", accounts.failureText() + accounts.failureSuggestion()
                                              + accounts.statusText(),
                          microsoft.secrets());

        // 2) 网络失败：请求根本没有到达官方服务，仍不自动换号。
        microsoft.entitlementMissing = false;
        microsoft.networkFailure = true;
        const int before = microsoft.requestCount();
        accounts.signInMicrosoft();
        QVERIFY2(waitFor([&] {
                     return microsoft.requestCount() > before && !accounts.signInPending()
                         && accounts.hasFailure();
                 }, 10000),
                 "网络失败的尝试没有及时结束");
        QCOMPARE(accounts.currentAccountKind(), QString("offline"));
        QCOMPARE(accounts.currentAccountName(), QString("Alice"));
        VERIFY_NO_SECRETS("网络失败提示", accounts.failureText() + accounts.failureSuggestion()
                                              + accounts.statusText(),
                          microsoft.secrets());

        // 3) 重试成功：确认资格与档案，自动选中在线身份。
        microsoft.networkFailure = false;
        const int beforeSuccess = microsoft.requestCount();
        accounts.signInMicrosoft();
        QVERIFY2(waitFor([&] {
                     return microsoft.requestCount() > beforeSuccess
                         && !accounts.signInPending() && accounts.signedInMicrosoft();
                 }, 10000),
                 "重试没有成功切换到微软账号");
        QCOMPARE(accounts.currentAccountKind(), QString("microsoft"));
        QCOMPARE(accounts.currentAccountName(), microsoft.profileName);
        QVERIFY(!accounts.hasFailure());
        QCOMPARE(accounts.failureText(), QString());
        QVERIFY(accounts.currentIdentity().online);

        // 4) 手动改选离线账号并启动：身份回到 Alice，不混用在线凭据。
        QVERIFY(accounts.selectAccount(QString("Alice")));
        QCOMPARE(accounts.currentAccountKind(), QString("offline"));
        QCOMPARE(accounts.currentAccountName(), QString("Alice"));
        QCOMPARE(accounts.currentIdentity().online, false);
        {
            StdioCapture capture;
            QVERIFY(capture.start());
            QVERIFY(instances.launch());
            const bool launched = waitFor([&] {
                return capturedArgument(local.capture, "--username") == QString("Alice");
            }, 10000);
            const auto captured = capture.stop();
            QVERIFY2(launched, "手动换号后没有以离线身份启动");
            VERIFY_NO_SECRETS("登录/换号期间标准输出", QString::fromUtf8(captured),
                              microsoft.secrets());
        }
        QCOMPARE(accounts.currentAccountName(), QString("Alice"));
        QCOMPARE(accounts.currentAccountKind(), QString("offline"));
        QCOMPARE(capturedArgument(local.capture, "--username"), QString("Alice"));
        QCOMPARE(capturedArgument(local.capture, "--uuid"), offlineUuid(QString("Alice")));
        QCOMPARE(capturedArgument(local.capture, "--accessToken"), QString("0"));
        QCOMPARE(capturedArgument(local.capture, "--userType"), QString("legacy"));
        QVERIFY(capturedArgument(local.capture, "--accessToken")
                != QString::fromLatin1(microsoft.minecraftToken));

        // 登录请求只发往官方服务；整个过程没有发起任何文件/镜像请求。
        for (const auto &request : microsoft.recorded()) {
            QVERIFY2(msauth::officialHosts().contains(request.url.host()),
                     qPrintable(request.url.toString()));
        }
        QVERIFY(session.traffic.allUrls().isEmpty());
        // 在线身份只属于本次会话：重启后恢复已保存的离线账号，账号文件不含令牌。
        for (const auto &file : filesUnder(qEnvironmentVariable("HOME"))) {
            const auto text = readText(file);
            VERIFY_NO_SECRETS("应用数据文件 " + file, text, microsoft.secrets());
        }
        {
            AccountsController restarted;
            QCOMPARE(restarted.currentAccountKind(), QString("offline"));
            QCOMPARE(restarted.currentAccountName(), QString("Alice"));
            QVERIFY(!restarted.signedInMicrosoft());
            QVERIFY(!restarted.currentIdentity().online);
            VERIFY_NO_SECRETS("重启后的账号提示", restarted.failureText() + restarted.failureSuggestion()
                                                + restarted.statusText(),
                              microsoft.secrets());
        }
    }

    // 工单 35 联测 C：锁定来源的显式隔离。锁定官方源时，损坏的官方文件只会暂停，
    // 未授权前不向镜像发请求；玩家仅为该文件临时换源后才从镜像补齐；其余文件与
    // 之后的锁定设置保持不变。整个过程中认证数据没有离开官方主机。
    void lockedSourcePausesCorruptFileUntilSingleFileSwitch()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Session session;
        auto &local = session.local;
        auto &traffic = session.traffic;
        auto &content = traffic.content;
        auto &microsoft = session.microsoft;
        auto &accounts = session.accounts;
        // 官方源的依赖库内容损坏；镜像有正确内容，但锁定期间不得请求镜像。
        traffic.corruptUrls.insert(content.officialLibrary.toString());
        // 来源选择持久化为「仅官方源」；下面的策略与恢复过程必须保持它不变。
        SourcePreferenceStore sourceStore(session.sourceFile);
        QVERIFY(sourceStore.save(DownloadSourceMode::OfficialOnly));
        const auto policy = sourceStore.policy(DownloadSource::Official);
        QVERIFY(policy.locked());
        QVERIFY(!policy.allowsSourceSwitch());
        QVERIFY(policy.allows(DownloadSource::Official));
        QVERIFY(!policy.allows(DownloadSource::BmclApi));

        // 先完成在线登录，证明锁定隔离与认证同时存在时仍然成立。
        QString loginLeak;
        QVERIFY2(session.login(QString("登录期间标准输出"), &loginLeak),
                 "微软登录没有在预期时间内完成");
        QVERIFY2(loginLeak.isEmpty(), qPrintable(loginLeak));
        QCOMPARE(accounts.currentAccountKind(), QString("microsoft"));
        QCOMPARE(accounts.currentAccountName(), microsoft.profileName);

        // 以锁定官方源开始安装。
        auto downloadsPtr = session.downloads(policy);
        auto &downloads = *downloadsPtr;
        QSignalSpy successSpy(&downloads, &DownloadController::installSucceeded);
        {
            StdioCapture capture;
            QVERIFY(capture.start());
            downloads.loadCatalog();
            QVERIFY(waitFor([&] { return downloads.catalogLoaded() && !downloads.catalogLoading(); }, 8000));
            QVERIFY2(waitFor([&] { return downloads.previewReady() || downloads.previewBlocked(); }, 8000),
                     "版本预览没有在预期时间内完成");
            QVERIFY2(!downloads.previewBlocked(), qPrintable(downloads.previewGateError()));
            QVERIFY2(downloads.installReady(), qPrintable(downloads.installBlockedReason()));
            QVERIFY(downloads.install());
            const bool paused = waitFor([&] {
                return downloads.installState() == QString("failed") && !downloads.installing();
            }, 20000);
            const auto captured = capture.stop();
            QVERIFY2(paused, "锁定来源的损坏文件应在校验失败后暂停");
            VERIFY_NO_SECRETS("锁定安装期间标准输出", QString::fromUtf8(captured),
                              microsoft.secrets());
        }
        QCOMPARE(downloads.installState(), QString("failed"));
        QCOMPARE(downloads.installGated(), false);
        QCOMPARE(downloads.installResult().value("paused").toInt(), 1);
        QVERIFY2(downloads.installError().contains("暂停"), qPrintable(downloads.installError()));
        QVERIFY2(downloads.installError().contains("锁定")
                     || downloads.installStatusText().contains("锁定"),
                 qPrintable(downloads.installError() + " / " + downloads.installStatusText()));
        QCOMPARE(downloads.pausedFiles().size(), 1);
        const auto pausedFile = downloads.pausedFiles().at(0).toMap();
        QCOMPARE(pausedFile.value("relativePath").toString(),
                 QString("libraries/a/b/1/b-1.jar"));
        QVERIFY2(pausedFile.value("label").toString().contains("b-1.jar"),
                 qPrintable(pausedFile.value("label").toString()));
        const auto recoveryOptions = pausedFile.value("recoveryOptions").toStringList();
        QVERIFY(recoveryOptions.contains("other-source"));
        QVERIFY(recoveryOptions.contains("local-file"));
        QVERIFY(recoveryOptions.contains("retry"));

        // 未授权前：没有向镜像发出任何请求；损坏内容未成为目标；其他文件已就绪。
        QVERIFY2(!traffic.downloadUrls().contains(content.mirrorLibrary.toString()),
                 "锁定官方源时未获授权不得请求镜像");
        for (const auto &url : traffic.allUrls()) {
            QVERIFY2(!QUrl(url).host().contains("bangbang93"), qPrintable(url));
            QVERIFY2(!isAuthHost(QUrl(url).host()), qPrintable(url));
        }
        QVERIFY2(!QFileInfo::exists(session.installRoot + "/libraries/a/b/1/b-1.jar"),
                 "损坏的依赖库不得发布");
        QVERIFY(QFileInfo::exists(session.versionDirectory() + "/1.20.1.jar"));
        for (const auto &path : filesUnder(session.installRoot)) {
            QVERIFY2(!readText(path).contains("CORRUPT-CONTENT-35"), qPrintable(path));
        }
        QVERIFY(sourceStore.load());
        QCOMPARE(sourceStore.mode(), DownloadSourceMode::OfficialOnly);

        // 仅为暂停的依赖库授权临时换源：只多出这一个镜像请求，完成后锁定不变。
        QVERIFY(downloads.recoverOtherSource(QString("libraries/a/b/1/b-1.jar")));
        {
            StdioCapture capture;
            QVERIFY(capture.start());
            const bool installed = waitFor([&] {
                return downloads.installState() == QString("succeeded") && !downloads.installing();
            }, 20000);
            const auto captured = capture.stop();
            QVERIFY2(installed, "仅该文件临时换源后应完成安装");
            VERIFY_NO_SECRETS("临时换源期间标准输出", QString::fromUtf8(captured),
                              microsoft.secrets());
        }
        QCOMPARE(successSpy.count(), 1);
        const auto downloadUrls = traffic.downloadUrls();
        QCOMPARE(downloadUrls.count(content.mirrorLibrary.toString()), 1);
        QVERIFY(!downloadUrls.contains(content.mirrorClient.toString()));
        QVERIFY(!downloadUrls.contains(content.mirrorAsset.toString()));
        QVERIFY(!traffic.catalogUrls().contains(content.mirrorManifest.toString()));
        QVERIFY(!traffic.catalogUrls().contains(content.mirrorVersion.toString()));
        QVERIFY(!traffic.catalogUrls().contains(content.mirrorIndex.toString()));
        QCOMPARE(readText(session.installRoot + "/libraries/a/b/1/b-1.jar").toUtf8(),
                 content.libraryBytes);
        for (const auto &path : filesUnder(session.installRoot)) {
            QVERIFY2(!readText(path).contains("CORRUPT-CONTENT-35"), qPrintable(path));
        }
        QVERIFY(sourceStore.load());
        QCOMPARE(sourceStore.mode(), DownloadSourceMode::OfficialOnly);
        // 来源摘要说明这次换源只影响选定文件，且其余文件仍遵守官方源锁定。
        const auto summary = downloads.installSummaryText();
        QVERIFY2(summary.contains("锁定"), qPrintable(summary));
        QVERIFY2(summary.contains("BMCLAPI"), qPrintable(summary));
        QVERIFY2(summary.contains("换源"), qPrintable(summary));

        // 安装完成后以在线身份启动，并再次核对日志、标准输出与诊断均脱敏。
        InstancesController instances(instancesOptions(local));
        instances.setIdentityProvider([&accounts] { return accounts.currentIdentity(); });
        QString copiedDiagnostics;
        instances.setClipboardHandler([&copiedDiagnostics](const QString &text) {
            copiedDiagnostics = text;
        });
        instances.chooseVersion(session.versionDirectory());
        QTRY_VERIFY_WITH_TIMEOUT(instances.ready(), 8000);
        QCOMPARE(instances.badgeText(), QString("文件检查通过"));
        QVERIFY(instances.canLaunch());
        const QByteArray mcToken = microsoft.minecraftToken;
        local.scriptJava("printf 'Setting user: captured\\n'\n"
                         "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                         "printf 'accessToken=%s\\n' '" + mcToken + "'\n"
                         "printf 'Authorization: Bearer " + mcToken + "'\n");
        {
            StdioCapture capture;
            QVERIFY(capture.start());
            QVERIFY(instances.launch());
            const bool ran = waitFor([&] {
                return capturedArgument(local.capture, "--username") == microsoft.profileName
                    && instances.badgeText() == QString("游戏已退出");
            }, 12000);
            const auto captured = capture.stop();
            QVERIFY2(ran, "临时换源完成后的实例应以在线身份启动");
            VERIFY_NO_SECRETS("启动期间标准输出", QString::fromUtf8(captured),
                              microsoft.secrets());
        }
        QCOMPARE(capturedArgument(local.capture, "--username"), microsoft.profileName);
        QCOMPARE(capturedArgument(local.capture, "--accessToken"),
                 QString::fromLatin1(microsoft.minecraftToken));

        // 认证请求只到官方主机；下载/元数据请求不含凭据、也不发往认证主机。
        for (const auto &request : microsoft.recorded()) {
            QVERIFY2(msauth::officialHosts().contains(request.url.host()),
                     qPrintable(request.url.toString()));
        }
        QVERIFY2(downloadUrlProblem(traffic.allUrls(), microsoft).isEmpty(),
                 qPrintable(downloadUrlProblem(traffic.allUrls(), microsoft)));
        for (const auto &url : traffic.catalogUrls())
            QVERIFY2(!QUrl(url).host().contains("bangbang93"), qPrintable(url));
        bool sawRedaction = false;
        for (const auto &file : filesUnder(local.temp.filePath("instances"))) {
            if (QFileInfo(file).fileName().startsWith("launcher-")) {
                if (readText(file).contains("[已隐藏]")) sawRedaction = true;
            }
            VERIFY_NO_SECRETS("启动数据文件 " + file, readText(file), microsoft.secrets());
        }
        QVERIFY2(sawRedaction, "本次启动写出的日志应包含脱敏占位");
        for (const auto &file : filesUnder(qEnvironmentVariable("HOME"))) {
            VERIFY_NO_SECRETS("应用数据文件 " + file, readText(file), microsoft.secrets());
        }
        VERIFY_NO_SECRETS("诊断文本", instances.diagnosticsText(), microsoft.secrets());
    }
};

int main(int argc, char **argv)
{
    // 把实例、账号与设置放进沙箱临时目录，不接触玩家真实数据。
    static QTemporaryDir userHome;
    qputenv("HOME", userHome.path().toUtf8());
    qputenv("XDG_DATA_HOME", (userHome.path() + "/share").toUtf8());
    qputenv("XDG_CONFIG_HOME", (userHome.path() + "/config").toUtf8());
    qputenv("XDG_CACHE_HOME", (userHome.path() + "/cache").toUtf8());
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName("laoqijun");
    QCoreApplication::setApplicationName("tst_mirror_auth");
    MirrorAuthTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_mirror_auth.moc"
