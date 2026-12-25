// 工单 35：微软登录与镜像切换的联合回归（应用接缝）。
//
// 这组用例从首页（Qt 界面与自动化测试共用的应用入口）出发，同时注入：
// - 可控的官方登录响应与虚构凭据（FakeMicrosoft，不联网、不链接 Qt Network）；
// - 可控的官方源 / BMCLAPI 取数与下载响应（Traffic，记录每个实际请求地址）。
//
// 覆盖：登录成功/失败/重试/手动换号；首选镜像安装时损坏内容换源、缺包换源；
// 锁定来源时未授权前不向镜像发请求、获得授权后仅该文件临时换源；在线身份启动；
// 窗口提示、可复制诊断、日志文件与标准输出/错误都不含虚构凭据；
// 认证请求只发往官方服务，下载/镜像请求不携带身份凭据。
//
// 正式接入资格下的真实微软登录联测仍由工单 35 的真实验证验收；本套件全部使用
// 虚构凭据与可控响应。测试工程不链接 Qt Network，因此不可能发出真实登录请求。

#include "auth.h"
#include "catalogdialog.h"
#include "home.h"
#include "launch.h"
#include "windowpolicy.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QHash>
#include <QJsonObject>
#include <QLabel>
#include <QList>
#include <QSet>
#include <QLineEdit>
#include <QMessageBox>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUrlQuery>
#include <QtTest>
#include <atomic>
#include <functional>
#include <memory>

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {

QLabel *label(QWidget &window, const char *name)
{
    return window.findChild<QLabel *>(name);
}

QComboBox *combo(QWidget &window, const char *name)
{
    return window.findChild<QComboBox *>(name);
}

QLineEdit *field(QWidget &window, const QString &accessibleName)
{
    for (auto *candidate : window.findChildren<QLineEdit *>()) {
        if (candidate->accessibleName() == accessibleName) return candidate;
    }
    return nullptr;
}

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

// 打开首页的详情窗口读取展示文本，再关闭它。
QString detailsText(Home &home)
{
    QString shown;
    QTimer::singleShot(100, &home, [&shown] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        if (auto *report = dialog->findChild<QPlainTextEdit *>("issueReport"))
            shown = report->toPlainText();
        dialog->reject();
    });
    QTest::mouseClick(home.findChild<QPushButton *>("details"), Qt::LeftButton);
    return shown;
}

void clickConfirmation(QMessageBox::StandardButton button)
{
    QTimer::singleShot(100, [button] {
        for (auto *widget : QApplication::topLevelWidgets()) {
            if (auto *box = qobject_cast<QMessageBox *>(widget)) {
                if (auto *target = box->button(button)) target->click();
            }
        }
    });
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
            return context + QStringLiteral(" 泄露了虚构凭据：") + secret;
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
        putFile(version + "/1.20.1.json",
                R"({"id":"1.20.1","type":"release",)"
                R"("mainClass":"net.minecraft.client.main.Main",)"
                R"("arguments":{"game":["--version","--username","${auth_player_name}",)"
                R"("--gameDir","${game_directory}","--uuid","${auth_uuid}",)"
                R"("--accessToken","${auth_access_token}","--userType","${user_type}",)"
                R"("--xuid","${auth_xuid}","--clientId","${clientid}"],"jvm":["-cp"]},)"
                R"("javaVersion":{"majorVersion":17},"downloads":{"client":{"size":3}},)"
                R"("libraries":[{"downloads":{"artifact":{"path":"core.jar","size":3}}}],)"
                R"("assetIndex":{"id":"5"}})");
        putFile(game + "/libraries/core.jar", "lib");
        putFile(game + "/assets/indexes/5.json",
                R"({"objects":{"a.ogg":{"hash":")"
                R"(a9993e364706816aba3e25717850c26c9cd0d89d","size":3}}})");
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

// 可安装的 1.20.1 内容与全部地址改写结果。官方源与 BMCLAPI 地址都按 download.cpp
// 的来源规则生成，避免测试自己猜镜像地址。
struct Content {
    QByteArray clientBytes = "client-good-35";
    QByteArray libraryBytes = "library-good-35";
    QByteArray assetBytes = "asset-good-35";
    QByteArray corruptBytes = "CORRUPT-CONTENT-35";

    QString clientSha = sha1Hex(clientBytes);
    QString librarySha = sha1Hex(libraryBytes);
    QString assetSha = sha1Hex(assetBytes);
    QString assetDirectory = assetSha.left(2);
    QByteArray indexBody;
    QByteArray versionBody;
    QByteArray manifestBody;

    QUrl officialManifest{QStringLiteral(
        "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json")};
    QUrl officialVersion{
        QStringLiteral("https://piston-meta.mojang.com/v1/packages/v/1.20.1.json")};
    QUrl officialIndex{
        QStringLiteral("https://piston-meta.mojang.com/v1/packages/i/5.json")};
    QUrl officialClient{
        QStringLiteral("https://piston-data.mojang.com/v1/objects/c/client.jar")};
    QUrl officialLibrary{QStringLiteral("https://libraries.minecraft.net/a/b/1/b-1.jar")};
    QUrl officialAsset{QUrl(QStringLiteral("https://resources.download.minecraft.net/%1/%2")
                                .arg(assetDirectory, assetSha))};

    QUrl mirrorManifest = sourceUrl(officialManifest, DownloadSource::BmclApi);
    QUrl mirrorVersion = sourceUrl(officialVersion, DownloadSource::BmclApi);
    QUrl mirrorIndex = sourceUrl(officialIndex, DownloadSource::BmclApi);
    QUrl mirrorClient = sourceUrl(officialClient, DownloadSource::BmclApi);
    QUrl mirrorLibrary = sourceUrl(officialLibrary, DownloadSource::BmclApi);
    QUrl mirrorAsset = sourceUrl(officialAsset, DownloadSource::BmclApi);

    QHash<QString, QByteArray> catalogBodies;
    QHash<QString, QByteArray> fileBodies;

    Content()
    {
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
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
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
                *error = QStringLiteral("HTTP 404：%1").arg(key);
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
    QUrl uri = QUrl(QStringLiteral("http://127.0.0.1:38251/callback"));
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
    QString callbackUri = QStringLiteral("http://127.0.0.1:38251/callback");
    QString verificationUri = QStringLiteral("https://www.microsoft.com/link");
    QByteArray microsoftToken = "fake-ms-token-35";
    QByteArray minecraftToken = "fake-mc-token-35";
    QString authorizationCode = "fake-auth-code-35";
    QString profileName = QStringLiteral("Alex");
    QString profileId = QStringLiteral("0123456789abcdef0123456789abcdef");
    bool networkFailure = false;
    bool entitlementMissing = false;
    bool cancelInBrowser = false;
    std::shared_ptr<FakeMicrosoftCallback> callback;

    FakeMicrosoft() { config.clientId = QStringLiteral("fake-client-id-35"); }

    MicrosoftAuthSetup setup()
    {
        MicrosoftAuthSetup setup;
        setup.config = config;
        setup.http = [this](const AuthRequest &request, AuthResponse *response) {
            QMutexLocker lock(&mutex);
            requests.append(request);
            if (networkFailure) {
                response->error = QStringLiteral("模拟网络不可达");
                return false;
            }
            return answer(request, response);
        };
        setup.browser = [this](const QUrl &url) {
            QMutexLocker lock(&mutex);
            browserUrls.append(url);
            if (callback && url.path().endsWith(QStringLiteral("/authorize"))) {
                const QUrlQuery query(url);
                callback->redirect =
                    QUrl(callbackUri + QStringLiteral("?code=") + authorizationCode
                         + QStringLiteral("&state=")
                         + query.queryItemValue(QStringLiteral("state"), QUrl::FullyDecoded));
                if (cancelInBrowser) callback->cancelled = true;
            }
            return true;
        };
        setup.callback = [this](QString *error) -> std::shared_ptr<AuthCallback> {
            QMutexLocker lock(&mutex);
            if (error) *error = QStringLiteral("测试不应建立真实回调");
            return {};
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
        if (path.endsWith(QStringLiteral("/oauth2/v2.0/token"))) {
            respondJson(response, 200,
                        QJsonObject{{QStringLiteral("access_token"),
                                     QString::fromLatin1(microsoftToken)}});
            return true;
        }
        if (host == QStringLiteral("user.auth.xboxlive.com")
            || host == QStringLiteral("xsts.auth.xboxlive.com")) {
            respondJson(response, 200,
                        QJsonObject{{QStringLiteral("Token"), QStringLiteral("fake-xsts-token")},
                                    {QStringLiteral("DisplayClaims"),
                                     QJsonObject{{QStringLiteral("xui"),
                                                  QJsonArray{QJsonObject{
                                                      {QStringLiteral("uhs"), QStringLiteral("fake-uhs")},
                                                      {QStringLiteral("xid"), QStringLiteral("fake-xuid")}}}}}}});
            return true;
        }
        if (path.endsWith(QStringLiteral("/authentication/login_with_xbox"))) {
            respondJson(response, 200,
                        QJsonObject{{QStringLiteral("access_token"),
                                     QString::fromLatin1(minecraftToken)}});
            return true;
        }
        if (path.endsWith(QStringLiteral("/entitlements/mcstore"))) {
            QJsonArray items;
            if (!entitlementMissing)
                items.append(QJsonObject{{QStringLiteral("name"),
                                          QStringLiteral("game_minecraft")}});
            respondJson(response, 200, QJsonObject{{QStringLiteral("items"), items}});
            return true;
        }
        if (path.endsWith(QStringLiteral("/minecraft/profile"))) {
            respondJson(response, 200,
                        QJsonObject{{QStringLiteral("id"), profileId},
                                    {QStringLiteral("name"), profileName}});
            return true;
        }
        response->status = 404;
        return true;
    }
};

// FakeMicrosoft 的授权码流程需要 callback 工厂能返回假回调；setup() 中默认返回空会
// 触发设备码回退，因此这里补一个带 callback 工厂的版本。
MicrosoftAuthSetup microsoftSetup(FakeMicrosoft &microsoft)
{
    auto setup = microsoft.setup();
    setup.callback = [&microsoft](QString *) -> std::shared_ptr<AuthCallback> {
        auto callback = std::make_shared<FakeMicrosoftCallback>();
        callback->uri = QUrl(microsoft.callbackUri);
        microsoft.callback = callback;
        return callback;
    };
    return setup;
}

const QStringList knownAuthHosts = msauth::officialHosts();

bool isAuthHost(const QString &host)
{
    return knownAuthHosts.contains(host);
}

const QStringList downloadHosts{
    QStringLiteral("bmclapi2.bangbang93.com"),
    QStringLiteral("piston-meta.mojang.com"),
    QStringLiteral("piston-data.mojang.com"),
    QStringLiteral("libraries.minecraft.net"),
    QStringLiteral("resources.download.minecraft.net"),
};

QString downloadUrlProblem(const QStringList &urls, const FakeMicrosoft &microsoft)
{
    for (const auto &text : urls) {
        const QUrl url(text);
        if (!url.isValid()) return QStringLiteral("无效地址：") + text;
        if (isAuthHost(url.host()))
            return QStringLiteral("下载/元数据请求发往了认证主机：") + text;
        if (!url.userInfo().isEmpty() || !url.query().isEmpty())
            return QStringLiteral("下载/元数据地址携带了额外凭据或查询参数：") + text;
        for (const auto &secret : microsoft.secrets()) {
            if (text.contains(secret))
                return QStringLiteral("下载/元数据地址泄露了虚构凭据：") + text;
        }
    }
    return {};
}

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
        SourcePreferenceStore().save(DownloadSourceMode::Auto);
        LocalGame local;
        Traffic traffic;
        auto &content = traffic.content;
        // 镜像客户端内容损坏（无法通过大小/SHA1 校验）；镜像资源对象超时。
        traffic.corruptUrls.insert(content.mirrorClient.toString());
        traffic.failures.insert(content.mirrorAsset.toString(),
                                QStringLiteral("模拟镜像超时"));

        FakeMicrosoft microsoft;
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        const auto installRoot = local.temp.filePath("managed");
        const auto cacheRoot = local.temp.filePath("catalog");
        home.setCatalogSetup({traffic.catalogFetch(), CatalogCache{cacheRoot}, {}});
        home.setInstallSetup({traffic.catalogFetch(), traffic.downloadFetch(),
                              DownloadSource::BmclApi, installRoot,
                              local.temp.filePath("java"), local.javaExecutable()});
        home.setMicrosoftAuthSetup(microsoftSetup(microsoft));
        auto *sourceMode = combo(home, "sourceMode");
        QVERIFY(sourceMode);
        QCOMPARE(sourceMode->currentData().toInt(), int(DownloadSourceMode::Auto));

        // 1) 微软登录成功：应用层确认了 Xbox 档案、游戏资格与玩家档案。
        auto *signIn = home.findChild<QPushButton *>("microsoft-sign-in");
        QVERIFY(signIn);
        {
            StdioCapture capture;
            QVERIFY(capture.start());
            QTest::mouseClick(signIn, Qt::LeftButton);
            const bool finished = waitFor([&] {
                return signIn->text() == QStringLiteral("登录微软账号")
                    && combo(home, "account")->currentText().contains(QStringLiteral("Alex"));
            }, 10000);
            const auto captured = capture.stop();
            QVERIFY2(finished, "微软登录没有在预期时间内完成");
            VERIFY_NO_SECRETS("登录期间标准输出", QString::fromUtf8(captured),
                            microsoft.secrets());
        }
        auto *account = combo(home, "account");
        QVERIFY(account->currentText().contains(QStringLiteral("Alex")));
        QVERIFY(account->currentText().contains(QStringLiteral("微软账号")));
        // 已请求资格确认与档案读取，且全部请求只发往官方主机。
        bool sawEntitlements = false;
        bool sawProfile = false;
        for (const auto &request : microsoft.recorded()) {
            QVERIFY2(msauth::officialHosts().contains(request.url.host()),
                     qPrintable(request.url.toString()));
            if (request.url.path().endsWith(QStringLiteral("/entitlements/mcstore")))
                sawEntitlements = true;
            if (request.url.path().endsWith(QStringLiteral("/minecraft/profile")))
                sawProfile = true;
        }
        QVERIFY(sawEntitlements);
        QVERIFY(sawProfile);
        QVERIFY(!microsoft.opened().isEmpty());
        QCOMPARE(microsoft.opened().first().host(), QStringLiteral("login.microsoftonline.com"));
        // 登录完成后，还没有发起任何下载或镜像请求。
        QVERIFY(traffic.allUrls().isEmpty());

        // 2) 打开安装窗口并确认安装；损坏内容与失败只影响对应文件。
        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = dialog->findChild<QTreeWidget *>("versionTree");
        QVERIFY(tree);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        auto *item = versionItem(*tree, QStringLiteral("1.20.1"));
        QVERIFY(item);
        tree->setCurrentItem(item);
        auto *installButton = dialog->findChild<QPushButton *>("installVersion");
        QVERIFY(installButton);
        auto *installStatus = dialog->findChild<QLabel *>("installStatus");
        QVERIFY(installStatus);
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible() && installButton->isEnabled(), 5000);
        clickConfirmation(QMessageBox::Yes);
        {
            StdioCapture capture;
            QVERIFY(capture.start());
            QTest::mouseClick(installButton, Qt::LeftButton);
            const bool installed = waitFor([&] {
                return installStatus->text().contains(QStringLiteral("已安装"));
            }, 15000);
            const auto captured = capture.stop();
            QVERIFY2(installed, "安装没有在预期时间内完成");
            VERIFY_NO_SECRETS("安装期间标准输出", QString::fromUtf8(captured),
                            microsoft.secrets());
        }
        const auto status = installStatus->text();
        QVERIFY2(status.contains(QStringLiteral("首选 BMCLAPI")), qPrintable(status));
        QVERIFY2(status.contains(QStringLiteral("BMCLAPI")), qPrintable(status));
        QVERIFY2(status.contains(QStringLiteral("官方源")), qPrintable(status));
        QVERIFY2(status.contains(QStringLiteral("换源")), qPrintable(status));

        // 目标内容正确；损坏内容没有被发布，也没有留在目标目录里。
        const auto versionDirectory = installRoot + "/versions/1.20.1";
        const auto installedClient = readText(versionDirectory + "/1.20.1.jar").toUtf8();
        const auto installedLibrary =
            readText(installRoot + "/libraries/a/b/1/b-1.jar").toUtf8();
        const auto installedAsset = readText(installRoot + "/assets/objects/"
                                             + content.assetDirectory + "/" + content.assetSha)
                                        .toUtf8();
        QCOMPARE(installedClient, content.clientBytes);
        QCOMPARE(installedLibrary, content.libraryBytes);
        QCOMPARE(installedAsset, content.assetBytes);
        for (const auto &path : filesUnder(installRoot)) {
            QVERIFY2(!readText(path).contains(QStringLiteral("CORRUPT-CONTENT-35")),
                     qPrintable(path));
        }

        // 3) 核对实际请求目的地：镜像损坏/缺包时只对受影响文件换到官方源；
        // 依赖库由镜像取得且没有再请求官方源。下载请求不含任何身份凭据。
        const auto downloads = traffic.downloadUrls();
        QVERIFY2(downloads.contains(content.mirrorClient.toString()), "应先向镜像请求客户端");
        QVERIFY2(downloads.contains(content.officialClient.toString()), "客户端应换到官方源");
        QVERIFY2(downloads.contains(content.mirrorLibrary.toString()), "依赖库应来自镜像");
        QVERIFY2(!downloads.contains(content.officialLibrary.toString()),
                 "镜像成功后不应再请求官方依赖库");
        QVERIFY2(downloads.contains(content.mirrorAsset.toString()), "资源应先向镜像请求");
        QVERIFY2(downloads.contains(content.officialAsset.toString()), "资源应换到官方源");
        QVERIFY2(downloadUrlProblem(traffic.allUrls(), microsoft).isEmpty(),
                 qPrintable(downloadUrlProblem(traffic.allUrls(), microsoft)));
        // 文件下载只发往内容来源；版本浏览器还会读取 Fabric/Quilt 官方元数据，
        // 这些请求同样不携带任何登录凭据。
        for (const auto &url : traffic.downloadUrls())
            QVERIFY2(downloadHosts.contains(QUrl(url).host()), qPrintable(url));
        for (const auto &url : traffic.catalogUrls()) {
            const auto host = QUrl(url).host();
            // 目录元数据宿主：Fabric/Quilt/Forge/NeoForge/LiteLoader/Legacy Fabric 的
            // 发行清单与 OptiFine 官方下载页（28）；打开版本浏览器时会读取这些列表。
            // 它们不是内容下载，且请求同样不携带任何登录凭据。
            QVERIFY2(downloadHosts.contains(host)
                         || host == QStringLiteral("meta.fabricmc.net")
                         || host == QStringLiteral("meta.quiltmc.org")
                         || host == QStringLiteral("dl.liteloader.com")
                         || host == QStringLiteral("repo.liteloader.com")
                         || host == QStringLiteral("repo.maven.apache.org")
                         || host == QStringLiteral("maven.minecraftforge.net")
                         || host == QStringLiteral("meta.legacyfabric.net")
                         || host == QStringLiteral("maven.legacyfabric.net")
                         || host == QStringLiteral("maven.neoforged.net")
                         || host == QStringLiteral("optifine.net")
                         // Java 运行时清单（launchermeta）随安装元数据并行预取一起请求；
                         // 它是元数据宿主，不是内容下载，同样不携带任何登录凭据。
                         || host == QStringLiteral("launchermeta.mojang.com"),
                     qPrintable(url));
        }
        for (const auto &request : microsoft.recorded()) {
            QVERIFY2(!downloadHosts.contains(request.url.host()),
                     qPrintable(request.url.toString()));
        }

        // 4) 安装完成后首页自动检查并准备实例；在线身份保持选中。
        QTRY_COMPARE_WITH_TIMEOUT(field(home, "游戏目录")->text(),
                                  QDir::toNativeSeparators(versionDirectory), 5000);
        auto *launch = home.findChild<QPushButton *>("launch");
        QVERIFY(launch);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 8000);
        QVERIFY(account->currentText().contains(QStringLiteral("Alex")));

        // 5) 以在线身份启动：假 Java 收到确认过的身份参数；日志与标准输出脱敏。
        const QByteArray mcToken = microsoft.minecraftToken;
        // 现代版本以资源重载后的方块图集行作为「游戏已开始运行」信号。
        local.scriptJava("printf 'Setting user: captured\\n'\n"
                         "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                         "printf 'accessToken=%s\\n' '" + mcToken + "'\n"
                         "printf 'Authorization: Bearer " + mcToken + "'\n"
                         "printf 'refresh_token=%s\\n' '"
                         + microsoft.microsoftToken + "'\n");
        {
            StdioCapture capture;
            QVERIFY(capture.start());
            QTest::mouseClick(launch, Qt::LeftButton);
            const bool ran = waitFor([&] {
                return capturedArgument(local.capture, "--username")
                           == microsoft.profileName
                    && label(home, "badge")->text() == QStringLiteral("游戏已退出");
            }, 10000);
            const auto captured = capture.stop();
            QVERIFY2(ran, "在线身份启动没有在预期时间内完成");
            VERIFY_NO_SECRETS("启动期间标准输出", QString::fromUtf8(captured),
                            microsoft.secrets());
        }
        QCOMPARE(capturedArgument(local.capture, "--username"), microsoft.profileName);
        QCOMPARE(capturedArgument(local.capture, "--uuid"), microsoft.profileId);
        QCOMPARE(capturedArgument(local.capture, "--accessToken"),
                 QString::fromLatin1(microsoft.minecraftToken));
        QCOMPARE(capturedArgument(local.capture, "--userType"), QStringLiteral("msa"));
        QCOMPARE(capturedArgument(local.capture, "--xuid"), QStringLiteral("fake-xuid"));
        QCOMPARE(capturedArgument(local.capture, "--clientId"),
                 QStringLiteral("fake-client-id-35"));

        // 写出的日志文件保留可读上下文但隐藏了凭据。
        QStringList logFiles;
        for (const auto &file : filesUnder(qEnvironmentVariable("HOME"))) {
            if (QFileInfo(file).fileName().startsWith(QStringLiteral("launcher-")))
                logFiles << file;
        }
        QVERIFY2(!logFiles.isEmpty(), "应写出游戏日志文件");
        bool sawRedaction = false;
        for (const auto &file : logFiles) {
            const auto text = readText(file);
            if (text.contains(QStringLiteral("[已隐藏]"))) sawRedaction = true;
            VERIFY_NO_SECRETS("日志文件 " + file, text, microsoft.secrets());
        }
        QVERIFY2(sawRedaction, "日志中的凭据应替换为脱敏占位");
        for (auto *widget : home.findChildren<QLabel *>()) {
            VERIFY_NO_SECRETS("窗口提示", widget->text(), microsoft.secrets());
        }

        // 6) 启动前失败：可复制诊断、详情与标准输出都经过脱敏。
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 8000);
        local.scriptJava("printf 'accessToken=%s\\n' '" + mcToken + "'\n"
                         "printf 'Error: could not find or load main class\\n'\n"
                         "exit 1\n");
        QString copied;
        {
            StdioCapture capture;
            QVERIFY(capture.start());
            QTest::mouseClick(launch, Qt::LeftButton);
            const bool failed = waitFor([&] {
                return label(home, "badge")->text() == QStringLiteral("启动失败");
            }, 10000);
            QTest::mouseClick(home.findChild<QPushButton *>("copy-diagnostics"),
                              Qt::LeftButton);
            copied = QGuiApplication::clipboard()->text();
            const auto captured = capture.stop();
            QVERIFY2(failed, "启动失败路径没有在预期时间内出现");
            VERIFY_NO_SECRETS("失败期间标准输出", QString::fromUtf8(captured),
                            microsoft.secrets());
        }
        QVERIFY2(copied.contains(QStringLiteral("恢复建议")), qPrintable(copied));
        QVERIFY2(copied.contains(QStringLiteral("原因：")), qPrintable(copied));
        QVERIFY2(copied.contains(QStringLiteral("提前退出")), qPrintable(copied));
        VERIFY_NO_SECRETS("可复制诊断", copied, microsoft.secrets());
        const auto shown = detailsText(home);
        QVERIFY2(shown.contains(QStringLiteral("恢复建议")), qPrintable(shown));
        VERIFY_NO_SECRETS("详情窗口", shown, microsoft.secrets());
        for (const auto &file : filesUnder(qEnvironmentVariable("HOME"))) {
            VERIFY_NO_SECRETS("应用数据文件 " + file, readText(file), microsoft.secrets());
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
    // 失败不自动改用离线身份；可复制诊断与窗口提示不含凭据；在线身份不落盘。
    void failedSignInRetryAndManualSwitchStaySanitized()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        SourcePreferenceStore().save(DownloadSourceMode::Auto);
        LocalGame local;
        local.complete();
        local.scriptJava("printf 'Setting user: captured\\n'\n");

        FakeMicrosoft microsoft;
        microsoft.entitlementMissing = true;
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setMicrosoftAuthSetup(microsoftSetup(microsoft));
        field(home, "游戏目录")->setText(local.version);
        field(home, "Java 运行时")->setText(local.java);
        auto *launch = home.findChild<QPushButton *>("launch");
        auto *check = home.findChild<QPushButton *>("check");
        QTest::mouseClick(check, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);

        // 先保存并选中一个离线账号：失败期间保持不变。
        field(home, "离线玩家名")->setText(QStringLiteral("Alice"));
        QTest::mouseClick(home.findChild<QPushButton *>("save-account"), Qt::LeftButton);
        auto *account = combo(home, "account");
        QCOMPARE(account->currentText(), QStringLiteral("Alice"));

        auto *signIn = home.findChild<QPushButton *>("microsoft-sign-in");
        auto *badge = label(home, "badge");
        auto *hint = label(home, "hint");
        auto *description = label(home, "description");
        auto *copy = home.findChild<QPushButton *>("copy-diagnostics");
        QString copiedEntitlement;
        QString copiedNetwork;
        {
            StdioCapture capture;
            QVERIFY(capture.start());
            // 1) 资格未确认：官方 mcstore 返回空列表。
            QTest::mouseClick(signIn, Qt::LeftButton);
            const bool firstDone = waitFor([&] {
                return signIn->text() == QStringLiteral("登录微软账号")
                    && badge->text() == QStringLiteral("微软登录未完成");
            }, 10000);
            QTest::mouseClick(copy, Qt::LeftButton);
            copiedEntitlement = QGuiApplication::clipboard()->text();

            // 2) 网络失败：请求根本没有到达官方服务，仍不自动换号。
            microsoft.entitlementMissing = false;
            microsoft.networkFailure = true;
            const int before = microsoft.requestCount();
            QTest::mouseClick(signIn, Qt::LeftButton);
            const bool secondDone = waitFor([&] {
                return microsoft.requestCount() > before
                    && signIn->text() == QStringLiteral("登录微软账号")
                    && badge->text() == QStringLiteral("微软登录未完成");
            }, 10000);
            QTest::mouseClick(copy, Qt::LeftButton);
            copiedNetwork = QGuiApplication::clipboard()->text();

            // 3) 重试成功：确认资格与档案，自动选中在线身份。
            microsoft.networkFailure = false;
            const int beforeSuccess = microsoft.requestCount();
            QTest::mouseClick(signIn, Qt::LeftButton);
            const bool thirdDone = waitFor([&] {
                return microsoft.requestCount() > beforeSuccess
                    && signIn->text() == QStringLiteral("登录微软账号")
                    && account->currentText().contains(QStringLiteral("Alex"));
            }, 10000);

            // 4) 手动改选离线账号并启动：身份回到 Alice，不混用在线凭据。
            const int alice = account->findText(QStringLiteral("Alice"));
            if (alice >= 0) account->setCurrentIndex(alice);
            const bool offlineChosen =
                alice >= 0 && field(home, "离线玩家名")->text() == QStringLiteral("Alice");
            QTest::mouseClick(launch, Qt::LeftButton);
            const bool launched = waitFor([&] {
                return capturedArgument(local.capture, "--username")
                    == QStringLiteral("Alice");
            }, 10000);
            const auto captured = capture.stop();

            QVERIFY2(firstDone, "资格未确认的失败没有及时结束");
            QVERIFY2(secondDone, "网络失败的尝试没有及时结束");
            QVERIFY2(thirdDone, "重试没有成功切换到微软账号");
            QVERIFY2(offlineChosen, "应能手动改选已保存的离线账号");
            QVERIFY2(launched, "手动换号后没有以离线身份启动");
            VERIFY_NO_SECRETS("登录/换号期间标准输出", QString::fromUtf8(captured),
                            microsoft.secrets());
        }

        // 失败后保持原离线选择，绝不自动改用离线身份。
        QCOMPARE(account->currentText(), QStringLiteral("Alice"));
        QCOMPARE(field(home, "离线玩家名")->text(), QStringLiteral("Alice"));
        QVERIFY2(copiedEntitlement.contains(QStringLiteral("恢复建议")),
                 qPrintable(copiedEntitlement));
        QVERIFY2(copiedEntitlement.contains(QStringLiteral("资格")),
                 qPrintable(copiedEntitlement));
        QVERIFY2(copiedNetwork.contains(QStringLiteral("恢复建议")),
                 qPrintable(copiedNetwork));
        VERIFY_NO_SECRETS("资格失败可复制诊断", copiedEntitlement, microsoft.secrets());
        VERIFY_NO_SECRETS("网络失败可复制诊断", copiedNetwork, microsoft.secrets());
        VERIFY_NO_SECRETS("失败提示", hint->text() + description->text()
                                         + label(home, "title")->text(),
                        microsoft.secrets());

        // 手动改选离线账号后的启动参数：离线 UUID、占位令牌、legacy 类型。
        QCOMPARE(capturedArgument(local.capture, "--username"), QStringLiteral("Alice"));
        QCOMPARE(capturedArgument(local.capture, "--uuid"),
                 offlineUuid(QStringLiteral("Alice")));
        QCOMPARE(capturedArgument(local.capture, "--accessToken"), QStringLiteral("0"));
        QCOMPARE(capturedArgument(local.capture, "--userType"), QStringLiteral("legacy"));
        QVERIFY(capturedArgument(local.capture, "--accessToken")
                != QString::fromLatin1(microsoft.minecraftToken));

        // 登录请求只发往官方服务；整个过程没有发起任何文件/镜像请求。
        for (const auto &request : microsoft.recorded()) {
            QVERIFY2(msauth::officialHosts().contains(request.url.host()),
                     qPrintable(request.url.toString()));
        }
        // 在线身份只属于本次会话：重启后恢复已保存的离线账号，账号文件不含令牌。
        for (const auto &file : filesUnder(qEnvironmentVariable("HOME"))) {
            const auto text = readText(file);
            VERIFY_NO_SECRETS("应用数据文件 " + file, text, microsoft.secrets());
        }
        {
            Home restarted;
            restarted.show();
            QVERIFY(QTest::qWaitForWindowExposed(&restarted));
            QCOMPARE(combo(restarted, "account")->currentText(), QStringLiteral("Alice"));
            for (auto *widget : restarted.findChildren<QLabel *>())
                VERIFY_NO_SECRETS("重启后的窗口提示", widget->text(), microsoft.secrets());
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
        SourcePreferenceStore().save(DownloadSourceMode::OfficialOnly);
        LocalGame local;
        Traffic traffic;
        auto &content = traffic.content;
        // 官方源的依赖库内容损坏；镜像有正确内容，但锁定期间不得请求镜像。
        traffic.corruptUrls.insert(content.officialLibrary.toString());

        FakeMicrosoft microsoft;
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        const auto installRoot = local.temp.filePath("managed");
        const auto cacheRoot = local.temp.filePath("catalog");
        home.setCatalogSetup({traffic.catalogFetch(), CatalogCache{cacheRoot}, {}});
        home.setInstallSetup({traffic.catalogFetch(), traffic.downloadFetch(),
                              DownloadSource::Official, installRoot,
                              local.temp.filePath("java"), local.javaExecutable()});
        home.setMicrosoftAuthSetup(microsoftSetup(microsoft));
        auto *sourceMode = combo(home, "sourceMode");
        QVERIFY(sourceMode);
        QCOMPARE(sourceMode->currentData().toInt(), int(DownloadSourceMode::OfficialOnly));

        // 先完成在线登录，证明锁定隔离与认证同时存在时仍然成立。
        auto *signIn = home.findChild<QPushButton *>("microsoft-sign-in");
        auto *account = combo(home, "account");
        QTest::mouseClick(signIn, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(
            signIn->text() == QStringLiteral("登录微软账号")
                && account->currentText().contains(QStringLiteral("Alex")),
            10000);

        // 打开安装窗口并以锁定官方源开始安装。
        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = dialog->findChild<QTreeWidget *>("versionTree");
        QVERIFY(tree);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        auto *item = versionItem(*tree, QStringLiteral("1.20.1"));
        QVERIFY(item);
        tree->setCurrentItem(item);
        auto *installButton = dialog->findChild<QPushButton *>("installVersion");
        QVERIFY(installButton);
        auto *installStatus = dialog->findChild<QLabel *>("installStatus");
        QVERIFY(installStatus);
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible() && installButton->isEnabled(), 5000);
        clickConfirmation(QMessageBox::Yes);
        {
            StdioCapture capture;
            QVERIFY(capture.start());
            QTest::mouseClick(installButton, Qt::LeftButton);
            const bool paused = waitFor([&] {
                return installButton->text() == QStringLiteral("重试安装");
            }, 15000);
            const auto captured = capture.stop();
            QVERIFY2(paused, "锁定来源的损坏文件应在校验失败后暂停");
            VERIFY_NO_SECRETS("锁定安装期间标准输出", QString::fromUtf8(captured),
                            microsoft.secrets());
        }
        QVERIFY2(installStatus->text().contains(QStringLiteral("暂停")),
                 qPrintable(installStatus->text()));
        QVERIFY2(installStatus->text().contains(QStringLiteral("b-1.jar")),
                 qPrintable(installStatus->text()));
        QVERIFY2(installStatus->text().contains(QStringLiteral("本地补件")),
                 qPrintable(installStatus->text()));
        auto *pausedFiles = dialog->findChild<QComboBox *>("pausedFiles");
        QVERIFY(pausedFiles);
        QVERIFY(pausedFiles->isVisible());
        QCOMPARE(pausedFiles->count(), 1);
        QCOMPARE(pausedFiles->itemData(0).toString(),
                 QStringLiteral("libraries/a/b/1/b-1.jar"));
        auto *recoverOther = dialog->findChild<QPushButton *>("recoverOtherSource");
        QVERIFY(recoverOther);
        QVERIFY(recoverOther->isVisible());

        // 未授权前：没有向镜像发出任何请求；损坏内容未成为目标；其他文件已就绪。
        QVERIFY2(!traffic.downloadUrls().contains(content.mirrorLibrary.toString()),
                 "锁定官方源时未获授权不得请求镜像");
        for (const auto &url : traffic.allUrls()) {
            QVERIFY2(!QUrl(url).host().contains(QStringLiteral("bangbang93")),
                     qPrintable(url));
            QVERIFY2(!isAuthHost(QUrl(url).host()), qPrintable(url));
        }
        QVERIFY2(!QFileInfo::exists(installRoot + "/libraries/a/b/1/b-1.jar"),
                 "损坏的依赖库不得发布");
        QVERIFY(QFileInfo::exists(installRoot + "/versions/1.20.1/1.20.1.jar"));
        for (const auto &path : filesUnder(installRoot)) {
            QVERIFY2(!readText(path).contains(QStringLiteral("CORRUPT-CONTENT-35")),
                     qPrintable(path));
        }
        QVERIFY(SourcePreferenceStore().mode() == DownloadSourceMode::OfficialOnly);
        QCOMPARE(sourceMode->currentData().toInt(), int(DownloadSourceMode::OfficialOnly));

        // 仅为暂停的依赖库授权临时换源：只多出这一个镜像请求，完成后锁定不变。
        {
            StdioCapture capture;
            QVERIFY(capture.start());
            QTest::mouseClick(recoverOther, Qt::LeftButton);
            const bool installed = waitFor([&] {
                return installStatus->text().contains(QStringLiteral("已安装"));
            }, 15000);
            const auto captured = capture.stop();
            QVERIFY2(installed, "仅该文件临时换源后应完成安装");
            VERIFY_NO_SECRETS("临时换源期间标准输出", QString::fromUtf8(captured),
                            microsoft.secrets());
        }
        const auto downloads = traffic.downloadUrls();
        QCOMPARE(downloads.count(content.mirrorLibrary.toString()), 1);
        QVERIFY(!downloads.contains(content.mirrorClient.toString()));
        QVERIFY(!downloads.contains(content.mirrorAsset.toString()));
        QVERIFY(!traffic.catalogUrls().contains(content.mirrorManifest.toString()));
        QVERIFY(!traffic.catalogUrls().contains(content.mirrorVersion.toString()));
        QVERIFY(!traffic.catalogUrls().contains(content.mirrorIndex.toString()));
        QCOMPARE(readText(installRoot + "/libraries/a/b/1/b-1.jar").toUtf8(),
                 content.libraryBytes);
        for (const auto &path : filesUnder(installRoot)) {
            QVERIFY2(!readText(path).contains(QStringLiteral("CORRUPT-CONTENT-35")),
                     qPrintable(path));
        }
        QVERIFY(SourcePreferenceStore().mode() == DownloadSourceMode::OfficialOnly);
        QCOMPARE(sourceMode->currentData().toInt(), int(DownloadSourceMode::OfficialOnly));
        // 来源摘要说明这次换源只影响选定文件，且其余文件仍遵守官方源锁定。
        QVERIFY2(installStatus->text().contains(QStringLiteral("锁定")),
                 qPrintable(installStatus->text()));
        QVERIFY2(installStatus->text().contains(QStringLiteral("BMCLAPI")),
                 qPrintable(installStatus->text()));

        // 安装完成后以在线身份启动，并再次核对日志、标准输出与提示均脱敏。
        QTRY_COMPARE_WITH_TIMEOUT(field(home, "游戏目录")->text(),
                                  QDir::toNativeSeparators(installRoot
                                                           + "/versions/1.20.1"),
                                  5000);
        auto *launch = home.findChild<QPushButton *>("launch");
        QVERIFY(launch);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 8000);
        const QByteArray mcToken = microsoft.minecraftToken;
        local.scriptJava("printf 'Setting user: captured\\n'\n"
                         "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                         "printf 'accessToken=%s\\n' '" + mcToken + "'\n"
                         "printf 'Authorization: Bearer " + mcToken + "'\n");
        {
            StdioCapture capture;
            QVERIFY(capture.start());
            QTest::mouseClick(launch, Qt::LeftButton);
            const bool ran = waitFor([&] {
                return capturedArgument(local.capture, "--username")
                           == microsoft.profileName
                    && label(home, "badge")->text() == QStringLiteral("游戏已退出");
            }, 10000);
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
            QVERIFY2(!QUrl(url).host().contains(QStringLiteral("bangbang93")),
                     qPrintable(url));
        bool sawRedaction = false;
        for (const auto &file : filesUnder(qEnvironmentVariable("HOME"))) {
            const auto path = file;
            if (QFileInfo(path).fileName().startsWith(QStringLiteral("launcher-"))) {
                if (readText(path).contains(QStringLiteral("[已隐藏]"))) sawRedaction = true;
            }
            VERIFY_NO_SECRETS("应用数据文件 " + path, readText(path), microsoft.secrets());
        }
        QVERIFY2(sawRedaction, "本次启动写出的日志应包含脱敏占位");
        for (auto *widget : home.findChildren<QLabel *>())
            VERIFY_NO_SECRETS("窗口提示", widget->text(), microsoft.secrets());

        // 后续用例继续使用默认自动模式。
        SourcePreferenceStore().save(DownloadSourceMode::Auto);
    }

private:
    static QTreeWidgetItem *versionItem(QTreeWidget &tree, const QString &id)
    {
        for (int row = 0; row < tree.topLevelItemCount(); ++row) {
            auto *item = tree.topLevelItem(row);
            if (item->data(0, Qt::UserRole).toString() == id) return item;
        }
        return nullptr;
    }
};

int main(int argc, char **argv)
{
    // 与 tst_home 相同：把实例、账号与下载源设置放进沙箱临时目录。
    static QTemporaryDir userHome;
    qputenv("HOME", userHome.path().toUtf8());
    qputenv("XDG_DATA_HOME", (userHome.path() + "/share").toUtf8());
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    MirrorAuthTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_mirror_auth.moc"
