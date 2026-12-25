#include "home.h"
#include "auth.h"
#include "catalogdialog.h"
#include "import.h"
#include "launch.h"
#include "moddialog.h"
#include "moddeps.h"
#include "versionmeta.h"
#include "loader.h"
#include "legacy.h"
#include "windowpolicy.h"

#include <QTemporaryDir>
#include <QtTest>
#include <QApplication>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QClipboard>
#include <QDialog>
#include <QComboBox>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QInputDialog>
#include <QLabel>
#include <QPlainTextEdit>
#include <QLineEdit>
#include <QMap>
#include <QMessageBox>
#include <QMutex>
#include <QMutexLocker>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSemaphore>
#include <QStandardPaths>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUrlQuery>
#include <QVector>
#include <algorithm>
#include <QtConcurrentRun>
#include <QSysInfo>
#include <atomic>
#include <memory>

namespace {
QLabel *label(QWidget &window, const char *name)
{
    auto *found = window.findChild<QLabel *>(name);
    return found;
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

QString capturedArgument(const QString &capture, const QString &option)
{
    QFile file(capture + "/args.txt");
    if (!file.open(QIODevice::ReadOnly)) return {};
    const auto args = QString::fromUtf8(file.readAll()).split('\n', Qt::SkipEmptyParts);
    const auto index = args.indexOf(option);
    return index < 0 ? QString() : args.value(index + 1);
}

// 版本浏览器同时用后台线程读取加载器列表与版本描述；测试取数回调会并发记录请求。
// 用互斥量保护共享记录，避免测试夹具自身的数据竞争（并发 append 曾导致 double free）。
class RequestLog
{
public:
    void record(const QUrl &url)
    {
        QMutexLocker lock(&mutex);
        entries << url.toString();
    }
    void record(const QString &text)
    {
        QMutexLocker lock(&mutex);
        entries << text;
    }
    bool contains(const QString &text) const
    {
        QMutexLocker lock(&mutex);
        return entries.contains(text);
    }
    int count(const QString &text) const
    {
        QMutexLocker lock(&mutex);
        return entries.count(text);
    }

private:
    mutable QMutex mutex;
    QStringList entries;
};

class Sample {
public:
    QTemporaryDir temp;
    QString game = temp.filePath("游戏");
    QString version = game + "/versions/1.20.1";
    QString java = temp.filePath("jdk");
    QString cache = temp.filePath("catalog");

    Sample()
    {
        put(version + "/1.20.1.json", R"({"id":"1.20.1",)"
            R"("mainClass":"net.minecraft.client.main.Main",)"
            R"("arguments":{"game":["--version","--username","${auth_player_name}",)"
            R"("--gameDir","${game_directory}","--uuid","${auth_uuid}",)"
            R"("--accessToken","${auth_access_token}","--userType","${user_type}",)"
            R"("--xuid","${auth_xuid}","--clientId","${clientid}"],"jvm":["-cp"]},)"
            R"("javaVersion":{"majorVersion":17},"downloads":{"client":{"size":3}},)"
            R"("libraries":[{"downloads":{"artifact":{"path":"core.jar","size":3}}}],)"
            R"("assetIndex":{"id":"5"}})");
        put(game + "/libraries/core.jar", "lib");
        put(game + "/assets/indexes/5.json", R"({"objects":{"a.ogg":{"hash":")"
            R"(a9993e364706816aba3e25717850c26c9cd0d89d","size":3}}})");
        put(game + "/assets/objects/a9/a9993e364706816aba3e25717850c26c9cd0d89d", "abc");
        put(java + "/bin/java", "inert");
        QFile::setPermissions(java + "/bin/java", QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        put(java + "/release", "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\""
            + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
    }

    void complete() { put(version + "/1.20.1.jar", "abc"); }

    // 假 Java 记录收到的游戏参数，输出运行信号后立即退出，便于连续启动两次。
    void captureJava(const QString &capture)
    {
        QDir().mkpath(capture);
        QFile::remove(java + "/bin/java");
        put(java + "/bin/java", "#!/bin/sh\nprintf '%s\\n' \"$@\" > \""
            + capture.toUtf8() + "/args.txt\"\nprintf 'Setting user: %s\\n' \"captured\"\n"
            "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n");
        QFile::setPermissions(java + "/bin/java", QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    }

    // 自定义假 Java：用于验证启动成功、游戏结束与启动失败时的窗口意图和诊断。
    void scriptJava(const QByteArray &body)
    {
        QFile::remove(java + "/bin/java");
        put(java + "/bin/java", "#!/bin/sh\n" + body);
        QFile::setPermissions(java + "/bin/java", QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    }

    void put(const QString &path, const QByteArray &bytes)
    {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
            qFatal("sample file could not be written");
    }
};

// 由多个 stored 条目组成一个合法 ZIP：测试用它生成真实的原生库解压负载。
QByteArray storedZipArchive(const QList<QPair<QByteArray, QByteArray>> &entries)
{
    QByteArray local;
    QByteArray central;
    auto put32 = [](QByteArray &out, quint32 value) {
        for (int i = 0; i < 4; ++i) out.append(char((value >> (8 * i)) & 0xff));
    };
    auto put16 = [](QByteArray &out, quint16 value) {
        for (int i = 0; i < 2; ++i) out.append(char((value >> (8 * i)) & 0xff));
    };
    for (const auto &entry : entries) {
        const auto &name = entry.first;
        const auto &content = entry.second;
        put32(local, 0x04034b50); put16(local, 20); put16(local, 0); put16(local, 0);
        put16(local, 0); put16(local, 0);
        put32(local, 0); put32(local, content.size()); put32(local, content.size());
        put16(local, name.size()); put16(local, 0);
        local += name;
        local += content;
        put32(central, 0x02014b50); put16(central, 20); put16(central, 20);
        put16(central, 0);
        put16(central, 0); put16(central, 0); put16(central, 0);
        put32(central, 0); put32(central, content.size()); put32(central, content.size());
        put16(central, name.size()); put16(central, 0); put16(central, 0);
        put16(central, 0); put16(central, 0);
        put32(central, 0); put32(central, 0);
        central += name;
    }
    QByteArray out = local + central;
    put32(out, 0x06054b50); put16(out, 0); put16(out, 0);
    put16(out, quint16(entries.size())); put16(out, quint16(entries.size()));
    put32(out, central.size()); put32(out, local.size()); put16(out, 0);
    return out;
}

QString nativeArchivePath(const Sample &sample)
{
    return sample.game
        + QStringLiteral("/libraries/org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1-natives-linux.jar");
}

// 给 Sample 的 1.20.1 描述追加一个本平台原生库压缩包并写出文件；大小与实际文件一致，
// 使现有本地检查通过。真实启动准备会把它解压到实例的原生库目录。
void addNativeArchive(Sample &sample, const QByteArray &archiveBytes)
{
    const auto architecture = RuntimeEnvironment::detected().capabilities.hostArchitecture;
    const auto classifier = architecture == QStringLiteral("arm64")
        ? QStringLiteral("natives-linux-arm64")
        : QStringLiteral("natives-linux");
    const auto relative =
        QStringLiteral("org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1-natives-linux.jar");
    sample.put(sample.game + "/libraries/" + relative, archiveBytes);
    QFile file(sample.version + "/1.20.1.json");
    if (!file.open(QIODevice::ReadOnly)) qFatal("sample version metadata unreadable");
    auto metadata = file.readAll();
    file.close();
    const QByteArray entry =
        "{\"name\":\"org.lwjgl:lwjgl:3.3.1:" + classifier.toUtf8()
        + "\",\"rules\":[{\"action\":\"allow\",\"os\":{\"name\":\"linux\"}}],"
          "\"downloads\":{\"artifact\":{\"path\":\""
        + relative.toUtf8() + "\",\"size\":" + QByteArray::number(archiveBytes.size()) + "}}},";
    metadata.replace("\"libraries\":[", "\"libraries\":[" + entry);
    sample.put(sample.version + "/1.20.1.json", metadata);
}

QString nativesDirectoryFor(const QString &instanceDirectory)
{
    return QDir(instanceDirectory).filePath(
        QStringLiteral(".launcher/natives/1.20.1-")
        + RuntimeEnvironment::detected().capabilities.hostArchitecture);
}

QString fixturePath(const QString &name)
{
    static const QString anchor = QFINDTESTDATA("fixtures/catalog/version_manifest_v2.json");
    return QFileInfo(anchor).absolutePath() + '/' + name;
}

QByteArray fabricFixture(const QString &name)
{
    static const QString anchor = QFINDTESTDATA("fixtures/fabric/loader-list-1.20.1.json");
    QFile file(QFileInfo(anchor).absolutePath() + '/' + name);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

QByteArray quiltFixture(const QString &name)
{
    static const QString anchor = QFINDTESTDATA("fixtures/quilt/loader-list-1.20.1.json");
    QFile file(QFileInfo(anchor).absolutePath() + '/' + name);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

QByteArray legacyFabricFixture(const QString &name)
{
    static const QString anchor = QFINDTESTDATA("fixtures/legacyfabric/loader-list-1.12.2.json");
    QFile file(QFileInfo(anchor).absolutePath() + '/' + name);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

QString optifineFixturePath(const QString &name)
{
    static const QString anchor = QFINDTESTDATA("fixtures/optifine/downloads.html");
    return QFileInfo(anchor).absolutePath() + '/' + name;
}

QByteArray forgeFixture(const QString &name)
{
    static const QString anchor = QFINDTESTDATA("fixtures/forge/maven-metadata-optifine.xml");
    QFile file(QFileInfo(anchor).absolutePath() + '/' + name);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

QByteArray liteLoaderFixture(const QString &name)
{
    static const QString anchor = QFINDTESTDATA("fixtures/liteloader/versions.json");
    QFile file(QFileInfo(anchor).absolutePath() + '/' + name);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

QString sampleJava(const QTemporaryDir &temp)
{
    const auto root = temp.filePath("inert-java");
    QDir().mkpath(root + "/bin");
    QFile executable(root + "/bin/java");
    if (executable.open(QIODevice::WriteOnly)) {
        executable.write("inert");
        executable.close();
    }
    QFile::setPermissions(root + "/bin/java",
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner
                              | QFileDevice::ExeOwner);
    QFile release(root + "/release");
    if (release.open(QIODevice::WriteOnly)) {
        release.write(QByteArrayLiteral("JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\"")
                      + QSysInfo::currentCpuArchitecture().toUtf8()
                      + QByteArrayLiteral("\"\n"));
        release.close();
    }
    return root + "/bin/java";
}

// 取数接缝的测试实现：只读录制好的官方响应，不联网；可指定文件名对应的延迟。
CatalogFetch fixtureFetch(const QHash<QString, int> &delays = {})
{
    return [delays](const QUrl &url, QByteArray *body, QString *error) {
        const auto name = url.fileName(QUrl::FullyDecoded);
        if (delays.value(name) > 0) QThread::msleep(delays.value(name));
        QFile file(fixturePath(name));
        if (!file.open(QIODevice::ReadOnly)) {
            *error = QStringLiteral("没有夹具 %1").arg(name);
            return false;
        }
        *body = file.readAll();
        return true;
    };
}

QTreeWidget *versionTree(QWidget *dialog)
{
    return dialog->findChild<QTreeWidget *>("versionTree");
}

QTreeWidgetItem *importItem(QTreeWidget *tree, const QString &relativePath)
{
    for (int row = 0; row < tree->topLevelItemCount(); ++row) {
        auto *group = tree->topLevelItem(row);
        for (int child = 0; child < group->childCount(); ++child) {
            auto *item = group->child(child);
            if (item->data(0, Qt::UserRole).toString() == relativePath) return item;
        }
    }
    return nullptr;
}

QTreeWidgetItem *versionItem(QTreeWidget &tree, const QString &id)
{
    for (int row = 0; row < tree.topLevelItemCount(); ++row) {
        auto *item = tree.topLevelItem(row);
        if (item->data(0, Qt::UserRole).toString() == id) return item;
    }
    return nullptr;
}

QMap<QString, qint64> treeSizes(const QString &root)
{
    QMap<QString, qint64> sizes;
    QDirIterator it(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const auto path = it.next();
        sizes.insert(QDir(root).relativeFilePath(path), it.fileInfo().size());
    }
    return sizes;
}

QStringList intentNames(const QVector<WindowIntent> &intents)
{
    QStringList names;
    for (const auto intent : intents) {
        switch (intent) {
        case WindowIntent::Keep: names << QStringLiteral("Keep"); break;
        case WindowIntent::Hide: names << QStringLiteral("Hide"); break;
        case WindowIntent::Restore: names << QStringLiteral("Restore"); break;
        case WindowIntent::Quit: names << QStringLiteral("Quit"); break;
        }
    }
    return names;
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

// 在指定路径放一个可执行的假 Java：记录收到的参数，输出运行信号后立即退出。
void fakeRuntime(const QString &executable, const QString &capture)
{
    QDir().mkpath(QFileInfo(executable).absolutePath());
    QDir().mkpath(capture);
    QFile file(executable);
    if (!file.open(QIODevice::WriteOnly)) qFatal("fake runtime could not be written");
    file.write("#!/bin/sh\nprintf '%s\\n' \"$@\" > \"" + capture.toUtf8() + "/args.txt\"\n"
               "printf 'Setting user: captured\\n'\n"
               "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
               "printf 'Starting up SoundSystem...\\n'\n");
    file.close();
    QFile::setPermissions(executable, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                      | QFileDevice::ExeOwner);
}

// 造一个可识别的 Java 运行时：bin/java 记录启动参数，release 声明版本与架构。
void fakeJdk(const QString &directory, const QString &capture, const QString &version,
             const QString &architecture)
{
    fakeRuntime(directory + "/bin/java", capture);
    QFile release(directory + "/release");
    if (!release.open(QIODevice::WriteOnly)) qFatal("fake release could not be written");
    release.write(QStringLiteral("JAVA_VERSION=\"%1\"\nOS_ARCH=\"%2\"\n")
                      .arg(version, architecture)
                      .toUtf8());
}


// 应答模态对话框：轮询等待对话框真正出现后再操作，不用固定 100ms 定时器。
// 高负载下固定延时可能早于对话框创建而丢掉点击，让测试卡在模态事件循环里；
// 超时后定时器自行停止，后续 QTRY/断言照常失败而不是挂死。
void answerModal(QObject *context, std::function<void(QWidget *)> handler, int timeoutMs = 20000)
{
    auto *timer = new QTimer(context);
    auto attempts = std::make_shared<int>(0);
    timer->setInterval(20);
    QObject::connect(timer, &QTimer::timeout, context,
                     [timer, handler, attempts, timeoutMs]() {
                         if (auto *modal = QApplication::activeModalWidget()) {
                             timer->stop();
                             timer->deleteLater();
                             handler(modal);
                             return;
                         }
                         if ((++*attempts) * 20 >= timeoutMs) {
                             timer->stop();
                             timer->deleteLater();
                         }
                     });
    timer->start();
}

// 打开首页的详情窗口读取展示文本，再关闭它。
QString detailsText(Home &home)
{
    QString shown;
    answerModal(&home, [&shown](QWidget *modal) {
        auto *dialog = qobject_cast<QDialog *>(modal);
        if (!dialog) return;
        if (auto *report = dialog->findChild<QPlainTextEdit *>("issueReport"))
            shown = report->toPlainText();
        dialog->reject();
    });
    QTest::mouseClick(home.findChild<QPushButton *>("details"), Qt::LeftButton);
    return shown;
}

void respondJson(AuthResponse *response, int status, const QJsonObject &object)
{
    response->status = status;
    response->body = QJsonDocument(object).toJson(QJsonDocument::Compact);
}

// 本地回调的模拟：wait() 立即返回浏览器接缝准备好的重定向结果。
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

// 一直等待直到启动器取消：用于验证关闭窗口时后台登录能安全收尾。
class BlockingMicrosoftCallback : public AuthCallback {
public:
    QUrl uri = QUrl(QStringLiteral("http://127.0.0.1:38251/callback"));

    QUrl redirectUri() const override { return uri; }
    AuthCallbackResult wait() override
    {
        waitStarted.store(true);
        for (int index = 0; index < 4000 && !cancelled.load(); ++index) QThread::msleep(5);
        AuthCallbackResult result;
        result.cancelled = cancelled.load();
        return result;
    }
    void cancel() override { cancelled.store(true); }

    std::atomic_bool waitStarted{false};
    std::atomic_bool cancelled{false};
};

// 微软登录的测试环境：录制发往官方服务的请求，注入可控响应与虚构浏览器/本地回调。
// 首页测试只覆盖成功、失败重试与身份切换，协议细节由 tst_auth 覆盖。
class FakeMicrosoft {
public:
    QMutex mutex;
    QList<AuthRequest> requests;
    QList<QUrl> browserUrls;
    MicrosoftAppConfig config;
    QString callbackUri = QStringLiteral("http://127.0.0.1:38251/callback");
    QString verificationUri = QStringLiteral("https://www.microsoft.com/link");
    QByteArray microsoftToken = "fake-microsoft-access-token";
    QByteArray minecraftToken = "fake-minecraft-access-token";
    QString profileName = QStringLiteral("Alex");
    QString profileId = QStringLiteral("0123456789abcdef0123456789abcdef");
    bool networkFailure = false;
    bool cancelInBrowser = false;
    bool listenerUnavailable = false;
    int deviceTokenDelayMs = 0;
    std::shared_ptr<FakeMicrosoftCallback> callback;

    FakeMicrosoft() { config.clientId = QStringLiteral("fake-client-id"); }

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
                    QUrl(callbackUri + QStringLiteral("?code=fake-authorization-code&state=")
                         + query.queryItemValue(QStringLiteral("state"), QUrl::FullyDecoded));
                if (cancelInBrowser) callback->cancelled = true;
            }
            return true;
        };
        setup.callback = [this](QString *error) -> std::shared_ptr<AuthCallback> {
            QMutexLocker lock(&mutex);
            if (listenerUnavailable) {
                if (error) *error = QStringLiteral("监听端口被占用");
                return {};
            }
            callback = std::make_shared<FakeMicrosoftCallback>();
            callback->uri = QUrl(callbackUri);
            return callback;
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

private:
    bool answer(const AuthRequest &request, AuthResponse *response)
    {
        const auto host = request.url.host();
        const auto path = request.url.path();
        if (path.endsWith(QStringLiteral("/devicecode"))) {
            respondJson(response, 200,
                        QJsonObject{{QStringLiteral("device_code"), QStringLiteral("fake-device-code")},
                                    {QStringLiteral("user_code"), QStringLiteral("FAKE-CODE")},
                                    {QStringLiteral("verification_uri"), verificationUri},
                                    {QStringLiteral("expires_in"), 30},
                                    {QStringLiteral("interval"), 0}});
            return true;
        }
        if (path.endsWith(QStringLiteral("/oauth2/v2.0/token"))) {
            // 设备码轮询时可以放慢一次，让界面有时间显示要输入的代码。
            if (deviceTokenDelayMs > 0 && request.body.contains("device_code"))
                QThread::msleep(deviceTokenDelayMs);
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
            respondJson(response, 200,
                        QJsonObject{{QStringLiteral("items"),
                                     QJsonArray{QJsonObject{
                                         {QStringLiteral("name"), QStringLiteral("game_minecraft")}}}}});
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

// 版本浏览器「安装」入口的最小原版来源：测试只核对预览、确认与取消，不联网。
struct InstallEntrySource {
    QTemporaryDir managed;
    QString installRoot = managed.filePath("managed");
    QByteArray versionBody;
    QByteArray manifestBody;
    QHash<QString, QByteArray> bodies;

    InstallEntrySource()
    {
        const auto clientBytes = QByteArrayLiteral("abc");
        const auto clientSha = QString::fromLatin1(
            QCryptographicHash::hash(clientBytes, QCryptographicHash::Sha1).toHex());
        const auto libraryBytes = QByteArrayLiteral("xy");
        const auto librarySha = QString::fromLatin1(
            QCryptographicHash::hash(libraryBytes, QCryptographicHash::Sha1).toHex());
        const auto assetBytes = QByteArrayLiteral("abc");
        const auto assetSha = QString::fromLatin1(
            QCryptographicHash::hash(assetBytes, QCryptographicHash::Sha1).toHex());
        const auto assetDirectory = assetSha.left(2);
        const auto indexBody = QJsonDocument(QJsonObject{{"objects", QJsonObject{
            {"a.ogg", QJsonObject{{"hash", assetSha}, {"size", assetBytes.size()}}}}}}).toJson();
        const auto indexSha = QString::fromLatin1(
            QCryptographicHash::hash(indexBody, QCryptographicHash::Sha1).toHex());
        const auto clientUrl = QStringLiteral("https://piston-data.mojang.com/v1/objects/c/c.jar");
        const auto versionUrl = QStringLiteral(
            "https://piston-meta.mojang.com/v1/packages/v/1.20.1.json");
        const auto indexUrl = QStringLiteral(
            "https://piston-meta.mojang.com/v1/packages/i/5.json");
        const auto libraryUrl = QStringLiteral("https://libraries.example/core-1.0.jar");
        const auto assetUrl = QStringLiteral("https://resources.download.minecraft.net/")
            + assetDirectory + '/' + assetSha;
        QJsonObject clientDownload;
        clientDownload.insert(QStringLiteral("url"), clientUrl);
        clientDownload.insert(QStringLiteral("sha1"), clientSha);
        clientDownload.insert(QStringLiteral("size"), clientBytes.size());
        QJsonObject coreArtifact;
        coreArtifact.insert(QStringLiteral("path"), QStringLiteral("core.jar"));
        coreArtifact.insert(QStringLiteral("url"), libraryUrl);
        coreArtifact.insert(QStringLiteral("sha1"), librarySha);
        coreArtifact.insert(QStringLiteral("size"), libraryBytes.size());
        QJsonObject library;
        library.insert(QStringLiteral("name"), QStringLiteral("com.example:core:1.0"));
        library.insert(QStringLiteral("downloads"),
                       QJsonObject{{QStringLiteral("artifact"), coreArtifact}});
        QJsonObject assetIndex;
        assetIndex.insert(QStringLiteral("id"), QStringLiteral("5"));
        assetIndex.insert(QStringLiteral("url"), indexUrl);
        assetIndex.insert(QStringLiteral("sha1"), indexSha);
        assetIndex.insert(QStringLiteral("size"), indexBody.size());
        QJsonObject javaVersion;
        javaVersion.insert(QStringLiteral("majorVersion"), 17);
        QJsonObject versionObject;
        versionObject.insert(QStringLiteral("id"), QStringLiteral("1.20.1"));
        versionObject.insert(QStringLiteral("type"), QStringLiteral("release"));
        versionObject.insert(QStringLiteral("mainClass"),
                             QStringLiteral("net.minecraft.client.main.Main"));
        versionObject.insert(QStringLiteral("javaVersion"), javaVersion);
        versionObject.insert(QStringLiteral("downloads"),
                             QJsonObject{{QStringLiteral("client"), clientDownload}});
        versionObject.insert(QStringLiteral("libraries"), QJsonArray{library});
        versionObject.insert(QStringLiteral("assetIndex"), assetIndex);
        versionObject.insert(
            QStringLiteral("arguments"),
            QJsonObject{
                {QStringLiteral("game"),
                 QJsonArray{QStringLiteral("--username"), QStringLiteral("${auth_player_name}"),
                            QStringLiteral("--version"), QStringLiteral("${version_name}"),
                            QStringLiteral("--gameDir"), QStringLiteral("${game_directory}"),
                            QStringLiteral("--assetsDir"), QStringLiteral("${assets_root}"),
                            QStringLiteral("--assetIndex"),
                            QStringLiteral("${assets_index_name}"), QStringLiteral("--uuid"),
                            QStringLiteral("${auth_uuid}"), QStringLiteral("--accessToken"),
                            QStringLiteral("${auth_access_token}"), QStringLiteral("--userType"),
                            QStringLiteral("${user_type}"), QStringLiteral("--versionType"),
                            QStringLiteral("${version_type}")}},
                {QStringLiteral("jvm"),
                 QJsonArray{QStringLiteral("-Djava.library.path=${natives_directory}"),
                            QStringLiteral("-cp"), QStringLiteral("${classpath}")}}});
        versionBody = QJsonDocument(versionObject).toJson();
        manifestBody = QJsonDocument(QJsonObject{
            {QStringLiteral("latest"),
             QJsonObject{{QStringLiteral("release"), QStringLiteral("1.20.1")},
                         {QStringLiteral("snapshot"), QStringLiteral("1.20.1")}}},
            {QStringLiteral("versions"),
             QJsonArray{QJsonObject{
                 {QStringLiteral("id"), QStringLiteral("1.20.1")},
                 {QStringLiteral("type"), QStringLiteral("release")},
                 {QStringLiteral("url"), versionUrl},
                 {QStringLiteral("sha1"),
                  QString::fromLatin1(QCryptographicHash::hash(versionBody,
                                                               QCryptographicHash::Sha1)
                                          .toHex())}}}}}).toJson();
        bodies.insert(
            QStringLiteral("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json"),
            manifestBody);
        bodies.insert(versionUrl, versionBody);
        bodies.insert(indexUrl, indexBody);
        bodies.insert(clientUrl, clientBytes);
        bodies.insert(libraryUrl, libraryBytes);
        bodies.insert(assetUrl, assetBytes);
    }

    void addQuilt(const QString &build, bool includeProfile = true)
    {
        const auto listUrl =
            QStringLiteral("https://meta.quiltmc.org/v3/versions/loader/1.20.1");
        const auto buildUrl = listUrl + '/' + build;
        bodies.insert(listUrl, quiltFixture(QStringLiteral("loader-list-1.20.1.json")));
        bodies.insert(buildUrl, quiltFixture(QStringLiteral("build-1.20.1-") + build
                                             + QStringLiteral(".json")));
        if (!includeProfile) return;
        const auto profile = QJsonDocument::fromJson(
            quiltFixture(QStringLiteral("profile-1.20.1-") + build
                         + QStringLiteral(".json"))).object();
        bodies.insert(buildUrl + QStringLiteral("/profile/json"),
                      QJsonDocument(profile).toJson(QJsonDocument::Compact));
        const auto sidecars = QJsonDocument::fromJson(
            quiltFixture(QStringLiteral("sha1-1.20.1-") + build
                         + QStringLiteral(".json"))).object();
        for (const auto &entry : profile.value(QStringLiteral("libraries")).toArray()) {
            const auto library = entry.toObject();
            const auto name = library.value(QStringLiteral("name")).toString();
            const auto parts = name.split(':');
            if (parts.size() < 3) continue;
            auto path = parts.at(0);
            path.replace('.', '/');
            path += '/' + parts.at(1) + '/' + parts.at(2) + '/' + parts.at(1) + '-'
                + parts.at(2);
            if (parts.size() > 3) path += '-' + parts.at(3);
            const auto base = library.value(QStringLiteral("url")).toString();
            bodies.insert(base + path + QStringLiteral(".jar.sha1"),
                          sidecars.value(name).toString().toUtf8());
        }
    }

    // Forge 元数据与安装器：官方地址、真实格式的元数据样本和受控安装器字节。
    QByteArray forgeInstallerBytes = QByteArrayLiteral("t29 fake forge installer");
    QString forgeInstallerUrl = QStringLiteral(
        "https://maven.minecraftforge.net/net/minecraftforge/forge/1.20.1-47.4.32/"
        "forge-1.20.1-47.4.32-installer.jar");
    void addForge()
    {
        bodies.insert(
            QStringLiteral("https://maven.minecraftforge.net/net/minecraftforge/forge/"
                           "maven-metadata.xml"),
            forgeFixture(QStringLiteral("maven-metadata.xml")));
        bodies.insert(
            QStringLiteral("https://files.minecraftforge.net/net/minecraftforge/forge/"
                           "promotions_slim.json"),
            forgeFixture(QStringLiteral("promotions_slim.json")));
        bodies.insert(forgeInstallerUrl, forgeInstallerBytes);
        bodies.insert(forgeInstallerUrl + QStringLiteral(".sha1"),
                      QCryptographicHash::hash(forgeInstallerBytes, QCryptographicHash::Sha1)
                              .toHex()
                          + '\n');
    }

    // 追加一个旧格式 Minecraft 1.12.2 版本与 LiteLoader 发行清单/依赖校验值：
    // 版本浏览器可选择 1.12.2，LiteLoader 只支持到 1.12.2；安装确认仍取消不写文件。
    void addLiteLoader()
    {
        const auto sha1 = [](const QByteArray &data) {
            return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha1)
                                           .toHex());
        };
        const auto clientBytes = QByteArrayLiteral("legacy client");
        const auto libraryBytes = QByteArrayLiteral("legacy library");
        const auto assetBytes = QByteArrayLiteral("legacy asset");
        const auto assetSha = sha1(assetBytes);
        QJsonObject assetEntry;
        assetEntry.insert(QStringLiteral("hash"), assetSha);
        assetEntry.insert(QStringLiteral("size"), assetBytes.size());
        QJsonObject indexObject;
        indexObject.insert(QStringLiteral("objects"),
                           QJsonObject{{QStringLiteral("a.txt"), assetEntry}});
        const auto indexBody = QJsonDocument(indexObject).toJson();
        const auto clientUrl = QStringLiteral("https://piston-data.mojang.com/v1/objects/c/1.12.2.jar");
        const auto libraryUrl =
            QStringLiteral("https://libraries.minecraft.net/com/example/base/1.0/base-1.0.jar");
        const auto indexUrl = QStringLiteral("https://piston-meta.mojang.com/v1/packages/i/12.json");
        const auto versionUrl =
            QStringLiteral("https://piston-meta.mojang.com/v1/packages/v/1.12.2.json");
        QJsonObject clientDownload{{QStringLiteral("url"), clientUrl},
                                   {QStringLiteral("sha1"), sha1(clientBytes)},
                                   {QStringLiteral("size"), clientBytes.size()}};
        QJsonObject artifact{{QStringLiteral("path"),
                              QStringLiteral("com/example/base/1.0/base-1.0.jar")},
                             {QStringLiteral("url"), libraryUrl},
                             {QStringLiteral("sha1"), sha1(libraryBytes)},
                             {QStringLiteral("size"), libraryBytes.size()}};
        QJsonObject libraryObject{{QStringLiteral("name"), QStringLiteral("com.example:base:1.0")},
                                  {QStringLiteral("downloads"),
                                   QJsonObject{{QStringLiteral("artifact"), artifact}}}};
        QJsonObject javaVersion{{QStringLiteral("component"), QStringLiteral("jre-legacy")},
                                {QStringLiteral("majorVersion"), 8}};
        QJsonObject assetIndex{{QStringLiteral("id"), QStringLiteral("12")},
                               {QStringLiteral("url"), indexUrl},
                               {QStringLiteral("sha1"), sha1(indexBody)},
                               {QStringLiteral("size"), indexBody.size()}};
        QJsonObject versionObject{
            {QStringLiteral("id"), QStringLiteral("1.12.2")},
            {QStringLiteral("type"), QStringLiteral("release")},
            {QStringLiteral("mainClass"), QStringLiteral("net.minecraft.client.main.Main")},
            {QStringLiteral("minecraftArguments"),
             QStringLiteral("--username ${auth_player_name} --version ${version_name} "
                            "--gameDir ${game_directory} --assetsDir ${assets_root} "
                            "--assetIndex ${assets_index_name} --uuid ${auth_uuid} "
                            "--accessToken ${auth_access_token} --userType ${user_type} "
                            "--versionType ${version_type}")},
            {QStringLiteral("javaVersion"), javaVersion},
            {QStringLiteral("downloads"),
             QJsonObject{{QStringLiteral("client"), clientDownload}}},
            {QStringLiteral("libraries"), QJsonArray{libraryObject}},
            {QStringLiteral("assetIndex"), assetIndex}};
        const auto versionBody = QJsonDocument(versionObject).toJson();
        bodies.insert(versionUrl, versionBody);
        bodies.insert(clientUrl, clientBytes);
        bodies.insert(libraryUrl, libraryBytes);
        bodies.insert(indexUrl, indexBody);
        bodies.insert(QStringLiteral("https://resources.download.minecraft.net/%1/%2")
                          .arg(assetSha.left(2), assetSha),
                      assetBytes);

        // 版本清单追加 1.12.2，保留原有 1.20.1 作为“没有适用发行版”的对照。
        auto manifest = QJsonDocument::fromJson(manifestBody).object();
        auto versions = manifest.value(QStringLiteral("versions")).toArray();
        versions.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("1.12.2")},
                                    {QStringLiteral("type"), QStringLiteral("release")},
                                    {QStringLiteral("url"), versionUrl},
                                    {QStringLiteral("sha1"), sha1(versionBody)}});
        manifest.insert(QStringLiteral("versions"), versions);
        manifestBody = QJsonDocument(manifest).toJson();
        bodies.insert(
            QStringLiteral("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json"),
            manifestBody);

        // 官方发布主机本次不可用；Mock 只提供文档列出的 BMCLAPI 镜像清单。
        bodies.insert(
            QStringLiteral("https://bmclapi2.bangbang93.com/maven/com/mumfrey/liteloader/"
                           "versions.json"),
            liteLoaderFixture(QStringLiteral("versions.json")));
        const auto sidecars = QJsonDocument::fromJson(liteLoaderFixture(QStringLiteral("sidecars.json")))
                                  .object();
        for (auto it = sidecars.constBegin(); it != sidecars.constEnd(); ++it)
            bodies.insert(it.key() + QStringLiteral(".sha1"), it.value().toString().toUtf8());
    }

    // 追加旧版 1.12.2 原版版本描述（Legacy Fabric 预览/取消测试需要），保留 1.20.1。
    // 只加原版版本与清单条目，不引入任何加载器元数据。
    void addLegacyVanillaVersion()
    {
        const auto sha1 = [](const QByteArray &data) {
            return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha1)
                                           .toHex());
        };
        const auto clientUrl = QStringLiteral("https://piston-data.mojang.com/v1/objects/c/c.jar");
        const auto clientBytes = QByteArrayLiteral("abc");
        const auto legacyVersionUrl =
            QStringLiteral("https://piston-meta.mojang.com/v1/packages/v/1.12.2.json");
        const auto legacyIndexUrl =
            QStringLiteral("https://piston-meta.mojang.com/v1/packages/i/1.12.json");
        const auto indexBody = QByteArrayLiteral("{\"objects\":{}}");
        QJsonObject clientDownload{{QStringLiteral("url"), clientUrl},
                                   {QStringLiteral("sha1"), sha1(clientBytes)},
                                   {QStringLiteral("size"), clientBytes.size()}};
        QJsonObject legacyJavaVersion{{QStringLiteral("majorVersion"), 8},
                                      {QStringLiteral("component"), QStringLiteral("jre-legacy")}};
        QJsonObject legacyAssetIndex{{QStringLiteral("id"), QStringLiteral("1.12")},
                                     {QStringLiteral("url"), legacyIndexUrl},
                                     {QStringLiteral("sha1"), sha1(indexBody)},
                                     {QStringLiteral("size"), indexBody.size()}};
        QJsonObject legacyVersion{
            {QStringLiteral("id"), QStringLiteral("1.12.2")},
            {QStringLiteral("type"), QStringLiteral("release")},
            {QStringLiteral("mainClass"), QStringLiteral("net.minecraft.client.main.Main")},
            {QStringLiteral("javaVersion"), legacyJavaVersion},
            {QStringLiteral("assets"), QStringLiteral("1.12")},
            {QStringLiteral("minecraftArguments"),
             QStringLiteral("--username ${auth_player_name} --version ${version_name} --gameDir "
                            "${game_directory} --assetsDir ${assets_root} --assetIndex "
                            "${assets_index_name}")},
            {QStringLiteral("downloads"),
             QJsonObject{{QStringLiteral("client"), clientDownload}}},
            {QStringLiteral("libraries"), QJsonArray{}},
            {QStringLiteral("assetIndex"), legacyAssetIndex}};
        const auto legacyVersionBody = QJsonDocument(legacyVersion).toJson();
        auto manifest = QJsonDocument::fromJson(manifestBody).object();
        auto versions = manifest.value(QStringLiteral("versions")).toArray();
        versions.append(QJsonObject{
            {QStringLiteral("id"), QStringLiteral("1.12.2")},
            {QStringLiteral("type"), QStringLiteral("release")},
            {QStringLiteral("url"), legacyVersionUrl},
            {QStringLiteral("sha1"), sha1(legacyVersionBody)}});
        manifest.insert(QStringLiteral("versions"), versions);
        manifestBody = QJsonDocument(manifest).toJson();
        bodies.insert(
            QStringLiteral("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json"),
            manifestBody);
        bodies.insert(legacyVersionUrl, legacyVersionBody);
        bodies.insert(legacyIndexUrl, indexBody);
    }

    void addLegacyFabric(const QString &build, bool includeProfile = true)
    {
        const auto listUrl =
            QStringLiteral("https://meta.legacyfabric.net/v2/versions/loader/1.12.2");
        const auto buildUrl = listUrl + '/' + build;
        bodies.insert(listUrl, legacyFabricFixture(QStringLiteral("loader-list-1.12.2.json")));
        bodies.insert(buildUrl, legacyFabricFixture(QStringLiteral("build-1.12.2-") + build
                                                    + QStringLiteral(".json")));
        if (!includeProfile) return;
        const auto profile = QJsonDocument::fromJson(
            legacyFabricFixture(QStringLiteral("profile-1.12.2-") + build
                                + QStringLiteral(".json"))).object();
        bodies.insert(buildUrl + QStringLiteral("/profile/json"),
                      QJsonDocument(profile).toJson(QJsonDocument::Compact));
        const auto sidecars = QJsonDocument::fromJson(
            legacyFabricFixture(QStringLiteral("sha1-1.12.2-") + build
                                + QStringLiteral(".json"))).object();
        for (const auto &entry : profile.value(QStringLiteral("libraries")).toArray()) {
            const auto library = entry.toObject();
            const auto name = library.value(QStringLiteral("name")).toString();
            const auto parts = name.split(':');
            if (parts.size() < 3) continue;
            QString classifier;
            if (library.contains(QStringLiteral("natives")))
                classifier = legacy::nativeClassifier(library, mcmeta::platformName(),
                                                      mcmeta::nativeArchitecture());
            auto path = parts.at(0);
            path.replace('.', '/');
            path += '/' + parts.at(1) + '/' + parts.at(2) + '/' + parts.at(1) + '-'
                + parts.at(2);
            if (parts.size() > 3) path += '-' + parts.at(3);
            if (!classifier.isEmpty()) path += '-' + classifier;
            const auto base = library.value(QStringLiteral("url")).toString();
            const auto sidecar = sidecars.value(name).isObject()
                ? sidecars.value(name).toObject().value(classifier).toString()
                : sidecars.value(name).toString();
            bodies.insert(base + path + QStringLiteral(".jar.sha1"), sidecar.toUtf8());
        }
    }

    // 版本浏览器里的 NeoForge 来源：1.20.1 使用 net.neoforged:forge 的 1.20.1-47.1.x。
    // 提供官方 Maven 元数据与安装器 .sha1；预览只读取这些，不需要下载安装器。
    void addNeoForge(const QString &build)
    {
        const auto prefix = QStringLiteral("1.20.1-");
        const auto metadataUrl = QStringLiteral(
            "https://maven.neoforged.net/releases/net/neoforged/forge/maven-metadata.xml");
        bodies.insert(metadataUrl,
                      (QStringLiteral("<metadata><versioning><versions><version>") + prefix
                       + build + QStringLiteral("</version></versions></versioning></metadata>"))
                          .toUtf8());
        const auto installerUrl = QStringLiteral(
            "https://maven.neoforged.net/releases/net/neoforged/forge/") + prefix + build
            + QStringLiteral("/forge-") + prefix + build + QStringLiteral("-installer.jar");
        bodies.insert(installerUrl + QStringLiteral(".sha1"),
                      QByteArray("0123456789abcdef0123456789abcdef01234567\n"));
    }
};

}

void modPut16(QByteArray &out, quint16 value)
{
    for (int index = 0; index < 2; ++index) out.append(char((value >> (8 * index)) & 0xff));
}

void modPut32(QByteArray &out, quint32 value)
{
    for (int index = 0; index < 4; ++index) out.append(char((value >> (8 * index)) & 0xff));
}

QByteArray modBuildZip(const QList<QPair<QByteArray, QByteArray>> &files)
{
    QByteArray bodies;
    QByteArray directory;
    for (const auto &file : files) {
        const quint32 localOffset = quint32(bodies.size());
        modPut32(bodies, 0x04034b50);
        modPut16(bodies, 20);
        modPut16(bodies, 0);
        modPut16(bodies, 0);
        modPut16(bodies, 0);
        modPut16(bodies, 0);
        modPut32(bodies, 0);
        modPut32(bodies, quint32(file.second.size()));
        modPut32(bodies, quint32(file.second.size()));
        modPut16(bodies, quint16(file.first.size()));
        modPut16(bodies, 0);
        bodies += file.first;
        bodies += file.second;

        modPut32(directory, 0x02014b50);
        modPut16(directory, 20);
        modPut16(directory, 20);
        modPut16(directory, 0);
        modPut16(directory, 0);
        modPut16(directory, 0);
        modPut16(directory, 0);
        modPut32(directory, 0);
        modPut32(directory, quint32(file.second.size()));
        modPut32(directory, quint32(file.second.size()));
        modPut16(directory, quint16(file.first.size()));
        modPut16(directory, 0);
        modPut16(directory, 0);
        modPut16(directory, 0);
        modPut16(directory, 0);
        modPut32(directory, 0);
        modPut32(directory, localOffset);
        directory += file.first;
    }
    QByteArray archive = bodies + directory;
    modPut32(archive, 0x06054b50);
    modPut16(archive, 0);
    modPut16(archive, 0);
    modPut16(archive, quint16(files.size()));
    modPut16(archive, quint16(files.size()));
    modPut32(archive, quint32(directory.size()));
    modPut32(archive, quint32(bodies.size()));
    modPut16(archive, 0);
    return archive;
}

QByteArray modJar(const QByteArray &metadata)
{
    return modBuildZip({{QByteArrayLiteral("fabric.mod.json"), metadata}});
}

QByteArray modReadFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QString modSha1(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

QByteArray testFabricApiJar()
{
    return modJar(QByteArrayLiteral(
        R"({"schemaVersion":1,"id":"fabric-api","provides":["fabric"],"name":"Fabric API","version":"0.92.13+1.20.1","depends":{"fabricloader":">=0.16.10","java":">=17","minecraft":">=1.20 <1.20.2-"}})"));
}

QByteArray testAppleSkinJar()
{
    return modJar(QByteArrayLiteral(
        R"({"schemaVersion":1,"id":"appleskin","name":"AppleSkin","version":"2.5.2+mc1.20.1","depends":{"fabricloader":">=0.14.21","fabric-api":"*"}})"));
}

QByteArray testModrinthResponse(const QByteArray &apiJar)
{
    QJsonObject file;
    file.insert(QStringLiteral("id"), QStringLiteral("testfile"));
    file.insert(QStringLiteral("filename"), QStringLiteral("fabric-api-0.92.13+1.20.1.jar"));
    file.insert(QStringLiteral("url"),
                QStringLiteral("https://cdn.modrinth.com/data/P7dR8mSH/versions/testver/fabric-api-0.92.13+1.20.1.jar"));
    file.insert(QStringLiteral("hashes"),
                QJsonObject{{QStringLiteral("sha1"), modSha1(apiJar)}});
    file.insert(QStringLiteral("size"), apiJar.size());
    file.insert(QStringLiteral("primary"), true);
    QJsonObject version;
    version.insert(QStringLiteral("project_id"), QStringLiteral("P7dR8mSH"));
    version.insert(QStringLiteral("id"), QStringLiteral("testver"));
    version.insert(QStringLiteral("version_number"), QStringLiteral("0.92.13+1.20.1"));
    version.insert(QStringLiteral("status"), QStringLiteral("listed"));
    version.insert(QStringLiteral("date_published"), QStringLiteral("2026-12-04T14:09:30Z"));
    version.insert(QStringLiteral("loaders"), QJsonArray{QStringLiteral("fabric")});
    version.insert(QStringLiteral("game_versions"), QJsonArray{QStringLiteral("1.20.1")});
    version.insert(QStringLiteral("files"), QJsonArray{file});
    return QJsonDocument(QJsonArray{version}).toJson(QJsonDocument::Compact);
}

struct ModTestSource {
    QByteArray response;
    QByteArray downloadBody;
    mutable int apiRequests = 0;
    mutable int downloads = 0;

    ModDependencySetup setup(const QString &cache) const
    {
        ModDependencySetup result;
        result.fetch = [this](const QUrl &url, QByteArray *body, QString *error) {
            ++apiRequests;
            if (url.host() != QStringLiteral("api.modrinth.com")) {
                *error = QStringLiteral("非官方 Modrinth 地址");
                return false;
            }
            *body = response;
            return true;
        };
        result.download = [this](const QUrl &url, const DownloadResume &resume,
                                 DownloadResponse *response, QString *error) {
            ++downloads;
            if (url.host() != QStringLiteral("cdn.modrinth.com") || resume.offset != 0) {
                *error = QStringLiteral("非官方 Modrinth CDN 地址");
                return false;
            }
            response->body = downloadBody;
            response->partial = false;
            response->validator = QByteArrayLiteral("etag-ui-test");
            response->totalSize = downloadBody.size();
            return true;
        };
        result.cacheDirectory = cache;
        return result;
    }
};

QString addFabricLayer(Sample &sample)
{
    const auto directory = sample.game + "/versions/fabric-loader-0.20.1-1.20.1";
    sample.put(directory + "/fabric-loader-0.20.1-1.20.1.json", QByteArrayLiteral(
        R"({"id":"fabric-loader-0.20.1-1.20.1","inheritsFrom":"1.20.1","mainClass":"net.fabricmc.loader.impl.launch.knot.KnotClient","libraries":[{"name":"net.fabricmc:fabric-loader:0.20.1"}]})"));
    return directory;
}

// 在模态模组窗口里等待预览完成，再按测试目的确认或取消。
void driveModDialog(const QString &modFile, bool confirm, QObject *context)
{
    auto *poll = new QTimer(context);
    poll->setInterval(20);
    QObject::connect(poll, &QTimer::timeout, context, [poll, modFile, confirm]() {
        auto *dialog = qobject_cast<ModDependencyDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        if (dialog->modFiles().isEmpty()) {
            dialog->setModFiles({modFile});
            return;
        }
        if (!dialog->previewReady()) return;
        auto *button = dialog->findChild<QPushButton *>("modConfirm");
        if (confirm && button && button->isEnabled()) {
            poll->stop();
            button->click();
        } else {
            poll->stop();
            dialog->reject();
        }
    });
    poll->start();
}

class HomeTests : public QObject {
    Q_OBJECT

private slots:
    void idleHomeAsksForBothSelections()
    {
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        QCOMPARE(label(home, "badge")->text(), QStringLiteral("等待检查"));
        QCOMPARE(home.findChild<QPushButton *>("check")->text(), QStringLiteral(" 开始检查"));
        QVERIFY(field(home, "游戏目录"));
        QVERIFY(field(home, "Java 运行时"));
    }

    void missingClientIsReportedAndReselectionResetsTheResult()
    {
        Sample sample;
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *check = home.findChild<QPushButton *>("check");
        QTest::mouseClick(check, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(), QStringLiteral("需要处理"), 5000);
        QVERIFY(label(home, "hint")->text().contains("1.20.1.jar"));
        QVERIFY(home.findChild<QPushButton *>("details")->isVisible());

        sample.complete();
        QTest::mouseClick(check, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(),
                                  QStringLiteral("文件检查通过"), 5000);
        QVERIFY(label(home, "description")->text().contains("Minecraft 1.20.1"));
        QVERIFY(label(home, "description")->text().contains("Java 17.0.9"));
        QVERIFY(!label(home, "title")->text().contains("可以游玩"));

        field(home, "Java 运行时")->setText(sample.java + "/");
        QCOMPARE(label(home, "badge")->text(), QStringLiteral("等待检查"));
        QVERIFY(!home.findChild<QPushButton *>("details")->isVisible());
    }

    void closingDuringACheckStopsTheWorker()
    {
        Sample sample;
        sample.complete();
        auto home = std::make_unique<Home>();
        home->show();
        QVERIFY(QTest::qWaitForWindowExposed(home.get()));
        field(*home, "游戏目录")->setText(sample.version);
        field(*home, "Java 运行时")->setText(sample.java);
        QTest::mouseClick(home->findChild<QPushButton *>("check"), Qt::LeftButton);
        QElapsedTimer closing;
        closing.start();
        home.reset();
        // Let any queued completion run: a callback surviving destruction would crash here.
        QTest::qWait(150);
        QVERIFY2(closing.elapsed() < 5000, "destruction waited longer than the check itself");
    }

    void readyGameLaunchesFromTheHomepage()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        // The fake runtime reports a start marker, then idles like a running game.
        QVERIFY(QFile::remove(sample.java + "/bin/java"));
        QFile java(sample.java + "/bin/java");
        QVERIFY(java.open(QIODevice::WriteOnly | QIODevice::Truncate));
        java.write("#!/bin/sh\nprintf 'Setting user: %s\\n' \"$CAPTURE_USER\"\n"
                   "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                   "exec sleep 30\n");
        java.close();
        QVERIFY(QFile::setPermissions(sample.java + "/bin/java",
                                      QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        auto *launch = home.findChild<QPushButton *>("launch");
        QVERIFY(launch);
        QVERIFY(!launch->isEnabled());
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(
            label(home, "badge")->text() == QStringLiteral("游戏运行中")
                || label(home, "badge")->text() == QStringLiteral("启动失败"),
            8000);
        const auto badge = label(home, "badge")->text();
        QVERIFY2(badge == QStringLiteral("游戏运行中"),
                 qPrintable(badge + QStringLiteral(" | ") + label(home, "hint")->text()));
        QVERIFY(home.isVisible());
        QVERIFY(label(home, "title")->text().contains("游戏已启动"));
    }

    // 工单 30/规格：启动准备（版本解析、架构核对与原生库解压）移出界面线程。
    // 用可控阻塞的接缝确定性地证明：准备在后台等待时窗口仍处理事件、可响应输入、
    // 重复点击不会发起第二个任务；放开后仍按原流程启动，只有真实运行标记才进入运行阶段。
    void blockedLaunchPreparationKeepsHomeResponsive()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        sample.scriptJava("printf 'Setting user: Steve\\n'\n"
                          "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                          "sleep 1\n");
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *launch = home.findChild<QPushButton *>("launch");
        auto *check = home.findChild<QPushButton *>("check");
        QVERIFY(launch && check);
        QTest::mouseClick(check, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);

        QSemaphore entered;
        QSemaphore release;
        std::atomic<int> prepareCalls{0};
        home.setLaunchPreparation([&](const LaunchRequest &request, const LaunchCancelToken &cancel) {
            ++prepareCalls;
            entered.release();
            release.acquire();
            return prepareLaunch(request, RuntimeEnvironment::detected(), cancel);
        });

        QElapsedTimer clickTimer;
        clickTimer.start();
        QTest::mouseClick(launch, Qt::LeftButton);
        const auto clickToPreparingMs = clickTimer.elapsed();
        QCOMPARE(label(home, "badge")->text(), QStringLiteral("准备启动"));
        QCOMPARE(label(home, "title")->text(), QStringLiteral("正在准备启动"));
        QVERIFY(!launch->isEnabled());
        QVERIFY(!check->isEnabled());
        QVERIFY2(entered.tryAcquire(1, 3000), "后台启动准备没有开始");

        // 准备被挡住期间重复点击不会发起第二个准备任务。
        QTest::mouseClick(launch, Qt::LeftButton);
        QTest::qWait(30);
        QCOMPARE(prepareCalls.load(), 1);

        // 量化界面响应：事件循环心跳与真实鼠标进入输入控件都不被准备阻塞。
        QElapsedTimer probe;
        probe.start();
        int ticks = 0;
        qint64 lastTick = probe.elapsed();
        qint64 maxGap = 0;
        QTimer heartbeat;
        heartbeat.setInterval(10);
        QObject::connect(&heartbeat, &QTimer::timeout, &home, [&] {
            const auto now = probe.elapsed();
            maxGap = qMax(maxGap, now - lastTick);
            lastTick = now;
            ++ticks;
        });
        heartbeat.start();
        QTest::qWait(300);
        heartbeat.stop();
        const int ticksWhileBlocked = ticks;
        const qint64 maxGapWhileBlocked = maxGap;

        auto *gameField = field(home, "游戏目录");
        auto *preference = combo(home, "windowPreference");
        QVERIFY(gameField && preference);
        QVERIFY(gameField->isEnabled());
        QElapsedTimer inputTimer;
        inputTimer.start();
        QTest::mouseClick(gameField, Qt::LeftButton);
        preference->setCurrentIndex(preference->findData(int(WindowPreference::HideUntilExit)));
        QCoreApplication::processEvents();
        const auto inputLatencyMs = inputTimer.elapsed();
        QCOMPARE(preference->currentData().toInt(), int(WindowPreference::HideUntilExit));
        QVERIFY2(gameField->hasFocus(), "准备期间应能把焦点移到可编辑控件");
        // 各用例共用临时 HOME：恢复默认偏好，避免影响后续「默认保持原样」用例。
        preference->setCurrentIndex(preference->findData(int(WindowPreference::Keep)));

        release.release(1);
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(), QStringLiteral("游戏运行中"), 8000);
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(), QStringLiteral("游戏已退出"), 8000);
        QVERIFY2(launch->isEnabled(), "游戏退出后应可再次启动");

        qInfo("blocked launch preparation: click->preparing=%lld ms, heartbeat_ticks=%d, "
              "max_event_gap=%lld ms, mouse+preference=%lld ms",
              clickToPreparingMs, ticksWhileBlocked, maxGapWhileBlocked, inputLatencyMs);
        QVERIFY2(clickToPreparingMs < 500, "点击后应立即进入准备阶段");
        QVERIFY2(ticksWhileBlocked >= 8, "准备阻塞期间事件循环应持续运行");
        QVERIFY2(maxGapWhileBlocked < 500, "准备阻塞期间界面不应整段卡住");
        QVERIFY2(inputLatencyMs < 500, "准备期间点击与切换偏好应有即时反馈");
    }

    // 准备失败（原生库压缩包损坏）时保留旧的原生库与存档，窗口保持可操作且不隐藏/退出；
    // 修复文件后重试仍能正常启动。
    void failedLaunchPreparationKeepsInstanceAndWindowUsable()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        addNativeArchive(sample, QByteArray("not a zip archive"));
        InstanceStore store;
        const auto instance = store.create(
            {sample.version, QStringLiteral("保留旧内容"), sample.java + "/bin/java"});
        QVERIFY(instance.isValid());
        const auto oldNatives = nativesDirectoryFor(instance.directory);
        sample.put(oldNatives + "/liblwjgl.so", "old native");
        sample.put(instance.directory + "/saves/world/level.dat", "old save");
        const auto capture = sample.temp.filePath("capture-failed-preparation");
        sample.captureJava(capture);

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        QVector<WindowIntent> intents;
        home.setWindowIntentHandler([&intents](WindowIntent intent) { intents.append(intent); });
        auto *preference = combo(home, "windowPreference");
        preference->setCurrentIndex(preference->findData(int(WindowPreference::HideUntilExit)));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *launch = home.findChild<QPushButton *>("launch");
        auto *check = home.findChild<QPushButton *>("check");
        QVERIFY(launch && check);
        QTest::mouseClick(check, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);

        QSemaphore entered;
        QSemaphore release;
        std::atomic<int> calls{0};
        home.setLaunchPreparation([&](const LaunchRequest &request, const LaunchCancelToken &cancel) {
            if (calls++ == 0) {
                entered.release();
                release.acquire();
            }
            return prepareLaunch(request, RuntimeEnvironment::detected(), cancel);
        });
        QTest::mouseClick(launch, Qt::LeftButton);
        QCOMPARE(label(home, "badge")->text(), QStringLiteral("准备启动"));
        QVERIFY2(entered.tryAcquire(1, 3000), "后台启动准备没有开始");
        // 准备被挡住时旧内容仍然原样。
        QCOMPARE(readText(oldNatives + "/liblwjgl.so"), QStringLiteral("old native"));
        QCOMPARE(readText(instance.directory + "/saves/world/level.dat"),
                 QStringLiteral("old save"));
        release.release(1);

        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(), QStringLiteral("启动失败"), 8000);
        // 失败发生在启动成功前：保留可操作窗口，不隐藏/退出，不创建进程。
        QVERIFY(home.isVisible());
        QVERIFY2(!intents.contains(WindowIntent::Hide), qPrintable(intentNames(intents).join(',')));
        QVERIFY2(!intents.contains(WindowIntent::Quit), qPrintable(intentNames(intents).join(',')));
        QVERIFY(launch->isEnabled());
        QVERIFY(check->isEnabled());
        QVERIFY(home.findChild<QPushButton *>("details")->isVisible());
        const auto shown = detailsText(home);
        QVERIFY2(shown.contains(QStringLiteral("存档")), qPrintable(shown));
        QVERIFY2(shown.contains(QStringLiteral("压缩包")) || shown.contains(QStringLiteral("解压")),
                 qPrintable(shown));
        // 恢复默认偏好，避免把「隐藏后恢复」写入共享的 window.json 影响后续用例。
        preference->setCurrentIndex(preference->findData(int(WindowPreference::Keep)));
        QCOMPARE(readText(oldNatives + "/liblwjgl.so"), QStringLiteral("old native"));
        QCOMPARE(readText(instance.directory + "/saves/world/level.dat"),
                 QStringLiteral("old save"));
        QVERIFY(!QFileInfo::exists(oldNatives + ".new"));
        QVERIFY(!QFileInfo::exists(oldNatives + ".old"));
        QVERIFY(!QFileInfo::exists(capture + "/args.txt"));

        // 修复压缩包后重试：旧存档保留，新原生库生效，游戏正常启动。
        sample.put(nativeArchivePath(sample),
                   storedZipArchive({{QByteArray("native.bin"), QByteArray("new native")}}));
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 8000);
        QCOMPARE(capturedArgument(capture, "--gameDir"), instance.directory);
        QVERIFY(QFileInfo::exists(oldNatives + "/native.bin"));
        QVERIFY(!QFileInfo::exists(oldNatives + "/liblwjgl.so"));
        QCOMPARE(readText(instance.directory + "/saves/world/level.dat"),
                 QStringLiteral("old save"));
        QVERIFY(!QFileInfo::exists(oldNatives + ".new"));
        QVERIFY(!QFileInfo::exists(oldNatives + ".old"));
    }

    // 关闭窗口时启动准备仍被阻塞：析构立即返回，取消令牌让工作线程收尾，
    // 之后不创建游戏进程、不回调已销毁的窗口，旧原生库与存档保持原样。
    void closingHomeDuringBlockedLaunchPreparationKeepsOldContent()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        addNativeArchive(sample, QByteArray("not a zip archive"));
        InstanceStore store;
        const auto instance = store.create(
            {sample.version, QStringLiteral("关闭时保留"), sample.java + "/bin/java"});
        QVERIFY(instance.isValid());
        const auto oldNatives = nativesDirectoryFor(instance.directory);
        sample.put(oldNatives + "/liblwjgl.so", "old native");
        sample.put(instance.directory + "/saves/world/level.dat", "old save");
        const auto capture = sample.temp.filePath("capture-closing-preparation");
        sample.captureJava(capture);

        auto home = std::make_unique<Home>();
        home->show();
        QVERIFY(QTest::qWaitForWindowExposed(home.get()));
        field(*home, "游戏目录")->setText(sample.version);
        field(*home, "Java 运行时")->setText(sample.java);
        auto *launch = home->findChild<QPushButton *>("launch");
        QTest::mouseClick(home->findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);

        QSemaphore entered;
        QSemaphore release;
        QSemaphore finished;
        home->setLaunchPreparation([&](const LaunchRequest &request,
                                       const LaunchCancelToken &cancel) {
            entered.release();
            release.acquire();
            const auto result = prepareLaunch(request, RuntimeEnvironment::detected(), cancel);
            finished.release();
            return result;
        });
        QTest::mouseClick(launch, Qt::LeftButton);
        QCOMPARE(label(*home, "badge")->text(), QStringLiteral("准备启动"));
        QVERIFY2(entered.tryAcquire(1, 3000), "后台启动准备没有开始");

        QElapsedTimer closing;
        closing.start();
        home.reset();
        const auto closeMs = closing.elapsed();
        // 窗口关闭不等待被阻塞的准备任务；放开后任务在取消令牌下自行收尾。
        release.release(1);
        QVERIFY2(finished.tryAcquire(1, 5000), "后台准备任务没有在取消后收尾");
        QTest::qWait(150);

        qInfo("blocked launch preparation close: close_returned=%lld ms", closeMs);
        QVERIFY2(closeMs < 3000, "关闭窗口不应等待被阻塞的启动准备");
        QCOMPARE(readText(oldNatives + "/liblwjgl.so"), QStringLiteral("old native"));
        QCOMPARE(readText(instance.directory + "/saves/world/level.dat"),
                 QStringLiteral("old save"));
        QVERIFY(!QFileInfo::exists(oldNatives + ".new"));
        QVERIFY(!QFileInfo::exists(oldNatives + ".old"));
        QVERIFY(!QFileInfo::exists(capture + "/args.txt"));
    }

    // 关闭动作接缝：注入了关闭处理器时，点窗口关闭不隐藏/不销毁窗口，而是交给统一关闭
    // 确认流程（AppController::requestClose）；未注入处理器时保持原有的直接关闭行为。
    void closeGoesToHandlerWithoutHidingWindowWhenInjected()
    {
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        int closeRequests = 0;
        home.setCloseHandler([&] { ++closeRequests; });
        home.close();
        QCOMPARE(closeRequests, 1);
        QVERIFY(home.isVisible());
        // 再次关闭仍走处理器：不会因为第一次被忽略而丢失确认入口。
        home.close();
        QCOMPARE(closeRequests, 2);
        QVERIFY(home.isVisible());
        // 没有注入处理器（例如旧测试/独立嵌入）时保持原有行为：默认关闭隐藏窗口。
        home.setCloseHandler(nullptr);
        home.close();
        QCOMPARE(closeRequests, 2);
        QVERIFY(!home.isVisible());
    }

    // 准备期间改选账号：旧的准备结果必须作废，不创建进程；之后可重新启动，
    // 新进程使用改选后的身份。
    void staleLaunchPreparationIsDroppedWhenAccountChanges()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture-stale-preparation");
        sample.captureJava(capture);
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        auto *player = field(home, "离线玩家名");
        player->setText(QStringLiteral("Alice"));
        QTest::mouseClick(home.findChild<QPushButton *>("save-account"), Qt::LeftButton);
        player->setText(QStringLiteral("Bob"));
        QTest::mouseClick(home.findChild<QPushButton *>("save-account"), Qt::LeftButton);
        auto *account = combo(home, "account");
        QVERIFY(account);
        QVERIFY(account->findText(QStringLiteral("Alice")) >= 0);
        account->setCurrentIndex(account->findText(QStringLiteral("Alice")));
        QCOMPARE(player->text(), QStringLiteral("Alice"));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *launch = home.findChild<QPushButton *>("launch");
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);

        QSemaphore entered;
        QSemaphore release;
        std::atomic<int> calls{0};
        home.setLaunchPreparation([&](const LaunchRequest &request, const LaunchCancelToken &cancel) {
            if (calls++ == 0) {
                entered.release();
                release.acquire();
            }
            return prepareLaunch(request, RuntimeEnvironment::detected(), cancel);
        });
        QTest::mouseClick(launch, Qt::LeftButton);
        QCOMPARE(label(home, "badge")->text(), QStringLiteral("准备启动"));
        QVERIFY2(entered.tryAcquire(1, 3000), "后台启动准备没有开始");
        // 改选账号：玩家名随之变化，旧准备结果应过期且不启动游戏。
        account->setCurrentIndex(account->findText(QStringLiteral("Bob")));
        QCOMPARE(player->text(), QStringLiteral("Bob"));
        QVERIFY(!launch->isEnabled());
        release.release(1);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(),
                                  QStringLiteral("文件检查通过"), 5000);
        QTest::qWait(150);
        QVERIFY(!QFileInfo::exists(capture + "/args.txt"));
        QCOMPARE(calls.load(), 1);

        // 重新启动使用新身份，且这一次正常启动。
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 8000);
        QCOMPARE(capturedArgument(capture, "--username"), QStringLiteral("Bob"));
        QCOMPARE(capturedArgument(capture, "--uuid"), offlineUuid(QStringLiteral("Bob")));
        QCOMPARE(calls.load(), 2);
    }

    // 真实原生库解压期间的事件循环响应：不放阻塞接缝，用 32 MiB / 256 条目的
    // stored ZIP 走生产 prepareLaunch。点击后立即进入「准备启动」并处理事件，
    // 解压与进程创建在后台/异步完成。
    void realNativeExtractionKeepsHomeResponsive()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const QByteArray chunk(128 * 1024, 'x');
        QList<QPair<QByteArray, QByteArray>> entries;
        for (int index = 0; index < 256; ++index)
            entries.append({QByteArray("native/file-") + QByteArray::number(index) + ".so", chunk});
        addNativeArchive(sample, storedZipArchive(entries));
        sample.scriptJava("printf 'Setting user: Steve\\n'\n"
                          "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                          "sleep 1\n");
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *launch = home.findChild<QPushButton *>("launch");
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 8000);

        QElapsedTimer timeline;
        timeline.start();
        QElapsedTimer clickTimer;
        clickTimer.start();
        QTest::mouseClick(launch, Qt::LeftButton);
        const auto clickToPreparingMs = clickTimer.elapsed();
        const auto badgeAfterClick = label(home, "badge")->text();
        // 让事件循环转一轮：若准备仍在进行（真实解压），应读到「准备启动」而不是
        // 同步阻塞到「启动中/运行中」。
        QCoreApplication::processEvents();
        const auto badgeAfterEventLoop = label(home, "badge")->text();
        QVERIFY2(badgeAfterClick == QStringLiteral("准备启动"),
                 qPrintable(badgeAfterClick + QStringLiteral(" | ")
                            + label(home, "hint")->text()));
        QCOMPARE(badgeAfterEventLoop, QStringLiteral("准备启动"));

        int ticks = 0;
        qint64 lastTick = timeline.elapsed();
        qint64 maxGap = 0;
        QTimer heartbeat;
        heartbeat.setInterval(5);
        QObject::connect(&heartbeat, &QTimer::timeout, &home, [&] {
            const auto now = timeline.elapsed();
            maxGap = qMax(maxGap, now - lastTick);
            lastTick = now;
            ++ticks;
        });
        heartbeat.start();
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(), QStringLiteral("游戏运行中"), 8000);
        heartbeat.stop();
        const auto clickToRunningMs = timeline.elapsed();
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(), QStringLiteral("游戏已退出"), 8000);
        qInfo("real native extraction launch: click->preparing=%lld ms, click->running=%lld ms, "
              "heartbeat_ticks=%d, max_event_gap=%lld ms",
              clickToPreparingMs, clickToRunningMs, ticks, maxGap);
        QVERIFY2(clickToPreparingMs < 300, "真实解压不应拖慢点击反馈");
        QVERIFY2(maxGap < 500, "解压期间事件循环不应整段停顿");
        QVERIFY2(ticks >= 1, "解压期间事件循环应至少运行一轮");
    }

    void browsingVersionsKeepsHomeOperableWhileCatalogLoads()
    {
        Sample sample;
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fixtureFetch({{QStringLiteral("version_manifest_v2.json"), 600}}),
                              CatalogCache{sample.cache}, {}});
        auto *browse = home.findChild<QPushButton *>("browseVersions");
        QVERIFY(browse);
        QTest::mouseClick(browse, Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        QVERIFY(dialog->isVisible());
        QVERIFY(!dialog->isModal());
        auto *status = dialog->findChild<QLabel *>("catalogStatus");
        QVERIFY(status);
        QVERIFY(status->text().contains(QStringLiteral("读取")));

        // 版本清单仍在等待时，首页的输入和检查按钮保持可用。
        auto *gameField = field(home, "游戏目录");
        QVERIFY(gameField->isEnabled());
        gameField->setText(sample.version);
        QCOMPARE(gameField->text(), sample.version);
        QVERIFY(home.findChild<QPushButton *>("check")->isEnabled());
        QCOMPARE(versionTree(dialog)->topLevelItemCount(), 0);

        QTRY_VERIFY_WITH_TIMEOUT(versionTree(dialog)->topLevelItemCount() > 0, 5000);
        QCOMPARE(versionTree(dialog)->topLevelItemCount(), 936);
        QVERIFY(!status->text().contains(QStringLiteral("读取")));
        QVERIFY(status->text().contains(QStringLiteral("936")));
    }

    void switchingVersionsKeepsTheLatestPreview()
    {
        Sample sample;
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fixtureFetch({{QStringLiteral("1.20.1.json"), 600}}),
                              CatalogCache{sample.cache}, {}});
        QTest::mouseClick(home.findChild<QPushButton *>("browseVersions"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = versionTree(dialog);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        auto *slow = versionItem(*tree, QStringLiteral("1.20.1"));
        auto *fast = versionItem(*tree, QStringLiteral("1.6.4"));
        QVERIFY(slow);
        QVERIFY(fast);
        tree->setCurrentItem(slow);
        QTest::qWait(50);
        tree->setCurrentItem(fast);

        auto *title = dialog->findChild<QLabel *>("previewTitle");
        auto *java = dialog->findChild<QLabel *>("previewJava");
        QVERIFY(title);
        QVERIFY(java);
        QTRY_VERIFY_WITH_TIMEOUT(java->text().contains(QStringLiteral("未声明")), 5000);
        QCOMPARE(title->text(), QStringLiteral("1.6.4"));

        // 先发出的慢请求此时才返回，预览必须仍然是当前选择的 1.6.4。
        QTest::qWait(900);
        QCOMPARE(title->text(), QStringLiteral("1.6.4"));
        QVERIFY2(java->text().contains(QStringLiteral("未声明")), qPrintable(java->text()));
    }

    // 启动器版本列表按官方类型筛选，并保留远古 Alpha / Beta 的原始标识与 Java 8 预览。
    void catalogOffersAlphaAndBetaProfilesWithTheirOriginalIds()
    {
        Sample sample;
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fixtureFetch(), CatalogCache{sample.cache}, {}});
        QTest::mouseClick(home.findChild<QPushButton *>("browseVersions"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = versionTree(dialog);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        auto *filter = dialog->findChild<QComboBox *>("versionFilter");
        QVERIFY(filter);
        auto *title = dialog->findChild<QLabel *>("previewTitle");
        auto *meta = dialog->findChild<QLabel *>("previewMeta");
        auto *java = dialog->findChild<QLabel *>("previewJava");
        QVERIFY(title && meta && java);

        const int alphaFilter = filter->findData(QStringLiteral("old_alpha"));
        QVERIFY(alphaFilter >= 0);
        filter->setCurrentIndex(alphaFilter);
        auto *alpha = versionItem(*tree, QStringLiteral("a1.2.6"));
        auto *modern = versionItem(*tree, QStringLiteral("1.20.1"));
        QVERIFY(alpha && modern);
        QVERIFY(!alpha->isHidden());
        QVERIFY(modern->isHidden());
        QCOMPARE(alpha->text(1), QStringLiteral("远古 Alpha"));
        tree->setCurrentItem(alpha);
        QTRY_COMPARE_WITH_TIMEOUT(meta->text().section(QStringLiteral(" · "), 0, 0),
                                  QStringLiteral("远古 Alpha"), 5000);
        QCOMPARE(title->text(), QStringLiteral("a1.2.6"));
        QVERIFY2(java->text().contains(QStringLiteral("Java 8")), qPrintable(java->text()));
        QVERIFY2(java->text().contains(QStringLiteral("jre-legacy")), qPrintable(java->text()));

        const int betaFilter = filter->findData(QStringLiteral("old_beta"));
        QVERIFY(betaFilter >= 0);
        filter->setCurrentIndex(betaFilter);
        auto *beta = versionItem(*tree, QStringLiteral("b1.7.3"));
        QVERIFY(beta);
        QVERIFY(!beta->isHidden());
        QCOMPARE(beta->text(0), QStringLiteral("b1.7.3"));
        QCOMPARE(beta->text(1), QStringLiteral("远古 Beta"));
        tree->setCurrentItem(beta);
        QTRY_COMPARE_WITH_TIMEOUT(meta->text().section(QStringLiteral(" · "), 0, 0),
                                  QStringLiteral("远古 Beta"), 5000);
        QCOMPARE(title->text(), QStringLiteral("b1.7.3"));
        QVERIFY2(java->text().contains(QStringLiteral("Java 8")), qPrintable(java->text()));
    }

    void failedCatalogLoadCanBeRetried()
    {
        Sample sample;
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        auto attempts = std::make_shared<int>(0);
        const auto manifest = fixturePath(QStringLiteral("version_manifest_v2.json"));
        CatalogFetch flaky = [attempts, manifest](const QUrl &, QByteArray *body, QString *error) {
            // 自动模式会先问首选来源，失败后按来源顺序再问另一来源；
            // 这里让两个来源的首次尝试都失败，才真正进入界面的失败与重试路径。
            if (++*attempts <= 2) {
                *error = QStringLiteral("模拟断网");
                return false;
            }
            QFile file(manifest);
            if (!file.open(QIODevice::ReadOnly)) {
                *error = QStringLiteral("没有夹具");
                return false;
            }
            *body = file.readAll();
            return true;
        };
        home.setCatalogSetup({flaky, CatalogCache{sample.cache}, {}});
        QTest::mouseClick(home.findChild<QPushButton *>("browseVersions"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *status = dialog->findChild<QLabel *>("catalogStatus");
        auto *retry = dialog->findChild<QPushButton *>("retryCatalog");
        QVERIFY(status);
        QVERIFY(retry);
        QTRY_VERIFY_WITH_TIMEOUT(status->text().contains(QStringLiteral("无法")), 5000);
        QVERIFY(retry->isVisible());
        QCOMPARE(versionTree(dialog)->topLevelItemCount(), 0);

        QTest::mouseClick(retry, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(versionTree(dialog)->topLevelItemCount() > 0, 5000);
        QVERIFY(!retry->isVisible());
        QVERIFY(!status->text().contains(QStringLiteral("无法")));
    }

    void closingVersionBrowserLeavesGameFilesUntouched()
    {
        Sample sample;
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.game);
        home.setCatalogSetup({fixtureFetch(), CatalogCache{sample.cache}, sample.game});
        const auto before = treeSizes(sample.game);
        QTest::mouseClick(home.findChild<QPushButton *>("browseVersions"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = versionTree(dialog);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        tree->setCurrentItem(versionItem(*tree, QStringLiteral("1.20.1")));
        auto *title = dialog->findChild<QLabel *>("previewTitle");
        QVERIFY(title);
        QTRY_VERIFY_WITH_TIMEOUT(title->text().contains(QStringLiteral("1.20.1")), 5000);
        dialog->close();
        QTest::qWait(100);
        QVERIFY(treeSizes(sample.game) == before);
    }

    // 关闭版本浏览器时加载器元数据仍在后台取数：后台任务只能使用配置副本，
    // 不能读取已经随窗口销毁的成员（否则取数返回时会访问已释放内存）。
    void closingVersionBrowserWhileLoaderFetchIsInFlightDoesNotCrash()
    {
        Sample sample;
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.game);

        QSemaphore loaderStarted;
        QSemaphore loaderReleased;
        std::atomic<int> loaderCalls{0};
        const auto fixtures = fixtureFetch();
        CatalogFetch fetch = [fixtures, &loaderStarted, &loaderReleased, &loaderCalls](
                                 const QUrl &url, QByteArray *body, QString *error) {
            if (url.host().contains(QStringLiteral("fabricmc"))
                || url.host().contains(QStringLiteral("quiltmc"))) {
                loaderCalls.fetch_add(1);
                loaderStarted.release();
                loaderReleased.acquire();
                *error = QStringLiteral("模拟加载器元数据仍在取数");
                return false;
            }
            return fixtures(url, body, error);
        };
        home.setCatalogSetup({fetch, CatalogCache{sample.cache}, sample.game});
        QTest::mouseClick(home.findChild<QPushButton *>("browseVersions"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = versionTree(dialog);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        tree->setCurrentItem(versionItem(*tree, QStringLiteral("1.20.1")));

        // 先让 Fabric 加载器取数进入后台并卡住，再关闭并销毁版本浏览器。
        QVERIFY2(loaderStarted.tryAcquire(1, 8000), "后台没有开始读取加载器列表");
        dialog->close();
        QTRY_VERIFY_WITH_TIMEOUT(home.findChild<CatalogDialog *>("catalogDialog") == nullptr,
                                 5000);

        // 窗口销毁后再放行 Fabric 与 Quilt 两次取数；不能用已销毁窗口的配置取数。
        loaderReleased.release(2);
        QTRY_COMPARE_WITH_TIMEOUT(loaderCalls.load(), 2, 5000);
        QVERIFY(QThreadPool::globalInstance()->waitForDone(15000));
    }

    void accountSelectorUsesTheChosenIdentityToLaunch()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture");
        sample.captureJava(capture);
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        QVERIFY(combo(home, "account"));
        auto *save = home.findChild<QPushButton *>("save-account");
        QVERIFY(save);
        auto *launch = home.findChild<QPushButton *>("launch");
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);

        field(home, "离线玩家名")->setText(QStringLiteral("Alice"));
        QTest::mouseClick(save, Qt::LeftButton);
        QCOMPARE(combo(home, "account")->currentText(), QStringLiteral("Alice"));
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(capturedArgument(capture, "--username"),
                                  QStringLiteral("Alice"), 8000);
        QCOMPARE(capturedArgument(capture, "--uuid"), offlineUuid(QStringLiteral("Alice")));
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 8000);

        field(home, "离线玩家名")->setText(QStringLiteral("Bob"));
        QTest::mouseClick(save, Qt::LeftButton);
        const int bob = combo(home, "account")->findText(QStringLiteral("Bob"));
        QVERIFY(bob >= 0);
        combo(home, "account")->setCurrentIndex(bob);
        QCOMPARE(field(home, "离线玩家名")->text(), QStringLiteral("Bob"));
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(capturedArgument(capture, "--username"),
                                  QStringLiteral("Bob"), 8000);
        QCOMPARE(capturedArgument(capture, "--uuid"), offlineUuid(QStringLiteral("Bob")));
        QVERIFY(capturedArgument(capture, "--uuid") != offlineUuid(QStringLiteral("Alice")));
    }

    // 微软登录成功后自动选中对应在线身份，并用它启动已就绪的实例。
    void microsoftSignInLaunchesWithTheOnlineIdentity_data()
    {
        QTest::addColumn<bool>("persistAccount");
        QTest::newRow("session-only") << false;
        QTest::newRow("persistent") << true;
    }

    void microsoftSignInLaunchesWithTheOnlineIdentity()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        QFETCH(bool, persistAccount);
        const auto capture = sample.temp.filePath("capture-microsoft");
        sample.captureJava(capture);
        const auto previousDataHome = qgetenv("XDG_DATA_HOME");
        qputenv("XDG_DATA_HOME", sample.temp.filePath("app-data").toUtf8());
        const auto restoreDataHome = qScopeGuard([&] { qputenv("XDG_DATA_HOME", previousDataHome); });

        QString notifiedSelection;
        Home home;
        home.setAccountSelectionHandler([&] { notifiedSelection = loadCredentialSelection(); });
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *launch = home.findChild<QPushButton *>("launch");
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);

        FakeMicrosoft microsoft;
        auto setup = microsoft.setup();
        setup.enableCredentialPersistence = persistAccount;
        home.setMicrosoftAuthSetup(setup);
        auto *signIn = home.findChild<QPushButton *>("microsoft-sign-in");
        QVERIFY(signIn);
        QTest::mouseClick(signIn, Qt::LeftButton);
        auto *account = combo(home, "account");
        QTRY_VERIFY_WITH_TIMEOUT(account->currentText().contains(microsoft.profileName), 8000);
        QCOMPARE(notifiedSelection, persistAccount ? microsoft.profileId : QString());
        QVERIFY(account->currentText().contains(QStringLiteral("微软账号")));
        QVERIFY(label(home, "hint")->text().contains(QStringLiteral("微软账号")));

        // 系统浏览器打开微软官方授权页；全部登录请求只发往官方服务。
        QVERIFY(!microsoft.opened().isEmpty());
        QCOMPARE(microsoft.opened().first().host(), QStringLiteral("login.microsoftonline.com"));
        QVERIFY(microsoft.opened().first().path().endsWith(QStringLiteral("/authorize")));
        for (const auto &request : microsoft.recorded())
            QVERIFY2(msauth::officialHosts().contains(request.url.host()),
                     qPrintable(request.url.toString()));

        QVERIFY(launch->isEnabled());
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(capturedArgument(capture, "--username"),
                                  microsoft.profileName, 8000);
        QCOMPARE(capturedArgument(capture, "--uuid"), microsoft.profileId);
        QCOMPARE(capturedArgument(capture, "--accessToken"),
                 QString::fromLatin1(microsoft.minecraftToken));
        QCOMPARE(capturedArgument(capture, "--userType"), QStringLiteral("msa"));
        QCOMPARE(capturedArgument(capture, "--xuid"), QStringLiteral("fake-xuid"));
        QCOMPARE(capturedArgument(capture, "--clientId"), QStringLiteral("fake-client-id"));
    }

    // 登录失败时保留原来的离线选择；可以重试，也可以手动改选；在线身份只属于本次会话。
    void microsoftFailureKeepsTheChosenIdentityAndCanRetry()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture-microsoft-retry");
        sample.captureJava(capture);
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *launch = home.findChild<QPushButton *>("launch");
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);

        // 先保存并选中一个离线账号。
        field(home, "离线玩家名")->setText(QStringLiteral("Alice"));
        QTest::mouseClick(home.findChild<QPushButton *>("save-account"), Qt::LeftButton);
        auto *account = combo(home, "account");
        QCOMPARE(account->currentText(), QStringLiteral("Alice"));

        FakeMicrosoft microsoft;
        microsoft.networkFailure = true;
        home.setMicrosoftAuthSetup(microsoft.setup());
        auto *signIn = home.findChild<QPushButton *>("microsoft-sign-in");
        QTest::mouseClick(signIn, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(
            label(home, "hint")->text().contains(QStringLiteral("无法连接")), 8000);
        // 失败不改变当前身份，也不会自动改用离线身份。
        QCOMPARE(account->currentText(), QStringLiteral("Alice"));
        QCOMPARE(field(home, "离线玩家名")->text(), QStringLiteral("Alice"));
        QCOMPARE(label(home, "badge")->text(), QStringLiteral("微软登录未完成"));
        // 失败说明进入脱敏诊断：复制内容里没有登录凭据。
        auto *copy = home.findChild<QPushButton *>("copy-diagnostics");
        QVERIFY(copy->isVisible());
        QTest::mouseClick(copy, Qt::LeftButton);
        const auto copied = QGuiApplication::clipboard()->text();
        QVERIFY(copied.contains(QStringLiteral("恢复建议")));
        QVERIFY(!copied.contains(QStringLiteral("fake-microsoft-access-token")));
        QVERIFY(!copied.contains(QStringLiteral("fake-authorization-code")));

        // 重试成功：自动选中微软身份并以此启动。
        microsoft.networkFailure = false;
        QTest::mouseClick(signIn, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(account->currentText().contains(QStringLiteral("Alex")), 8000);
        QVERIFY(launch->isEnabled());
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(capturedArgument(capture, "--username"),
                                  QStringLiteral("Alex"), 8000);
        QCOMPARE(capturedArgument(capture, "--uuid"), microsoft.profileId);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 8000);

        // 手动改选离线账号：启动身份回到 Alice，不混用在线凭据。
        const int alice = account->findText(QStringLiteral("Alice"));
        QVERIFY(alice >= 0);
        account->setCurrentIndex(alice);
        QCOMPARE(field(home, "离线玩家名")->text(), QStringLiteral("Alice"));
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(capturedArgument(capture, "--username"),
                                  QStringLiteral("Alice"), 8000);
        QCOMPARE(capturedArgument(capture, "--uuid"), offlineUuid(QStringLiteral("Alice")));
        QCOMPARE(capturedArgument(capture, "--accessToken"), QStringLiteral("0"));
        QCOMPARE(capturedArgument(capture, "--userType"), QStringLiteral("legacy"));
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 8000);

        // 在线身份只属于本次会话：重启后恢复上次保存的离线账号。
        {
            Home restarted;
            restarted.show();
            QVERIFY(QTest::qWaitForWindowExposed(&restarted));
            QCOMPARE(combo(restarted, "account")->currentText(), QStringLiteral("Alice"));
        }
    }

    // 缺少项目接入配置：说明原因，不发出任何请求，也不改动当前身份。
    void microsoftSignInWithoutRegistrationExplainsTheGap()
    {
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "离线玩家名")->setText(QStringLiteral("Alice"));
        QTest::mouseClick(home.findChild<QPushButton *>("save-account"), Qt::LeftButton);

        FakeMicrosoft microsoft;
        microsoft.config.clientId.clear();
        home.setMicrosoftAuthSetup(microsoft.setup());
        QTest::mouseClick(home.findChild<QPushButton *>("microsoft-sign-in"), Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(),
                                  QStringLiteral("微软登录未完成"), 8000);
        QVERIFY(label(home, "description")->text().contains(QStringLiteral("Client ID")));
        QCOMPARE(combo(home, "account")->currentText(), QStringLiteral("Alice"));
        QVERIFY(microsoft.recorded().isEmpty());
        QVERIFY(microsoft.opened().isEmpty());
    }

    // 取消按钮在后台登录已经等待时生效，也保留原来的离线身份。
    void cancellingMicrosoftSignInKeepsTheChosenIdentity()
    {
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "离线玩家名")->setText(QStringLiteral("Alice"));
        QTest::mouseClick(home.findChild<QPushButton *>("save-account"), Qt::LeftButton);

        FakeMicrosoft microsoft;
        // 设备码流程且令牌响应较慢，确保取消发生在后台线程工作中。
        microsoft.listenerUnavailable = true;
        microsoft.deviceTokenDelayMs = 800;
        home.setMicrosoftAuthSetup(microsoft.setup());
        auto *signIn = home.findChild<QPushButton *>("microsoft-sign-in");
        QTest::mouseClick(signIn, Qt::LeftButton);
        QCOMPARE(signIn->text(), QStringLiteral("取消登录"));
        QTest::mouseClick(signIn, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(),
                                  QStringLiteral("微软登录未完成"), 8000);
        QVERIFY(detailsText(home).contains(QStringLiteral("取消")));
        QCOMPARE(combo(home, "account")->currentText(), QStringLiteral("Alice"));
        QCOMPARE(field(home, "离线玩家名")->text(), QStringLiteral("Alice"));
        // 取消可能发生在后台线程发出任何请求之前，也可能在请求之后：
        // 两种情况都不能继续确认资格或读取档案。
        for (const auto &request : microsoft.recorded()) {
            QVERIFY(!request.url.path().endsWith(QStringLiteral("/entitlements/mcstore")));
            QVERIFY(!request.url.path().endsWith(QStringLiteral("/minecraft/profile")));
        }
    }

    // 关闭窗口时后台登录仍能安全收尾：窗口析构不等待登录线程，也不访问已销毁的控件。
    void closingHomeDuringMicrosoftSignInReturnsImmediately()
    {
        auto home = std::make_unique<Home>();
        home->show();
        QVERIFY(QTest::qWaitForWindowExposed(home.get()));

        auto blocking = std::make_shared<BlockingMicrosoftCallback>();
        MicrosoftAuthSetup setup;
        setup.config.clientId = QStringLiteral("fake-client-id");
        setup.http = [](const AuthRequest &, AuthResponse *response) {
            response->error = QStringLiteral("测试中不应发出请求");
            return false;
        };
        setup.browser = [](const QUrl &) { return true; };
        setup.callback = [blocking](QString *) -> std::shared_ptr<AuthCallback> {
            return blocking;
        };
        home->setMicrosoftAuthSetup(setup);
        QTest::mouseClick(home->findChild<QPushButton *>("microsoft-sign-in"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(blocking->waitStarted.load(), 5000);

        QElapsedTimer closing;
        closing.start();
        home.reset();
        // 析构立即返回：不会在等登录线程，也不会与界面线程互相等待。
        QVERIFY2(closing.elapsed() < 2000, "closing waited for the sign-in worker");
        // 后台任务收到取消后自行结束，之后不再访问已销毁的窗口。
        QTRY_VERIFY_WITH_TIMEOUT(blocking->cancelled.load(), 5000);
        QTest::qWait(100);
    }

    // 先失败一次让首页持有失败诊断，再启动一个仍在运行且没有启动标记的游戏进程；
    // 此时销毁首页：进程收尾触发的阶段回调不能写已销毁的失败报告或更新界面。
    void closingHomeWhileLaunchIsRunningDoesNotTouchDestroyedState()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        auto home = std::make_unique<Home>();
        home->show();
        QVERIFY(QTest::qWaitForWindowExposed(home.get()));
        field(*home, "游戏目录")->setText(sample.version);
        field(*home, "Java 运行时")->setText(sample.java);
        auto *launch = home->findChild<QPushButton *>("launch");
        QVERIFY(launch);

        // 第一次启动失败：首页保存原因、恢复建议与日志片段。
        sample.scriptJava("printf 'Failed to create the game window\\n'\nexit 1\n");
        QTest::mouseClick(home->findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(label(*home, "badge")->text(),
                                  QStringLiteral("启动失败"), 8000);
        QVERIFY(label(*home, "hint")->text().contains(QStringLiteral("提前退出")));

        // 第二次启动保持运行、不输出启动标记；销毁首页时进程在 launcher 析构中收尾。
        sample.scriptJava("exec sleep 30\n");
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(label(*home, "badge")->text(),
                                  QStringLiteral("启动中"), 5000);
        QElapsedTimer closing;
        closing.start();
        home.reset();
        QVERIFY2(closing.elapsed() < 8000, "closing waited too long for the game process");
        QTest::qWait(100);
    }

    // 取消授权：说明已取消，保留原身份，不自动改用离线身份。
    void cancelledMicrosoftSignInKeepsTheChosenIdentity()
    {
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "离线玩家名")->setText(QStringLiteral("Alice"));
        QTest::mouseClick(home.findChild<QPushButton *>("save-account"), Qt::LeftButton);

        FakeMicrosoft microsoft;
        microsoft.cancelInBrowser = true;
        home.setMicrosoftAuthSetup(microsoft.setup());
        QTest::mouseClick(home.findChild<QPushButton *>("microsoft-sign-in"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(label(home, "hint")->text().contains(QStringLiteral("取消")), 8000);
        QCOMPARE(combo(home, "account")->currentText(), QStringLiteral("Alice"));
        QCOMPARE(field(home, "离线玩家名")->text(), QStringLiteral("Alice"));
        QVERIFY(microsoft.recorded().isEmpty());
    }

    // 无法建立本地回调时改用设备码：界面显示要输入的代码，浏览器打开验证地址。
    void deviceCodeFallbackShowsTheUserCode()
    {
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        FakeMicrosoft microsoft;
        microsoft.listenerUnavailable = true;
        microsoft.deviceTokenDelayMs = 300;
        home.setMicrosoftAuthSetup(microsoft.setup());
        QTest::mouseClick(home.findChild<QPushButton *>("microsoft-sign-in"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(
            label(home, "hint")->text().contains(QStringLiteral("FAKE-CODE")), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(
            combo(home, "account")->currentText().contains(QStringLiteral("Alex")), 8000);
        QVERIFY(!microsoft.opened().isEmpty());
        QCOMPARE(microsoft.opened().first(), QUrl(microsoft.verificationUri));
    }

    void explicitDeviceCodeLoginShowsPanelAndRestoresButtons()
    {
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        auto *browserButton = home.findChild<QPushButton *>("microsoft-sign-in");
        auto *deviceButton = home.findChild<QPushButton *>("microsoft-device-sign-in");
        QVERIFY(browserButton);
        QVERIFY(deviceButton);
        QCOMPARE(deviceButton->text(), QStringLiteral("设备码登录"));
        auto *panel = home.findChild<QWidget *>("device-code-panel");
        QVERIFY(panel);
        QVERIFY(!panel->isVisible());

        FakeMicrosoft microsoft;
        microsoft.deviceTokenDelayMs = 300;
        home.setMicrosoftAuthSetup(microsoft.setup());
        QTest::mouseClick(deviceButton, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(panel->isVisible(), 8000);
        QCOMPARE(home.findChild<QLabel *>("device-code")->text(),
                 QStringLiteral("FAKE-CODE"));
        QVERIFY(home.findChild<QLabel *>("device-code-countdown")->text().contains(
                    QStringLiteral("剩余")));
        QVERIFY(home.findChild<QPushButton *>("copy-device-code")->isEnabled());
        QVERIFY(home.findChild<QPushButton *>("open-device-uri")->isEnabled());
        QCOMPARE(browserButton->text(), QStringLiteral("取消登录"));
        QCOMPARE(deviceButton->text(), QStringLiteral("取消登录"));
        QTRY_VERIFY_WITH_TIMEOUT(
            combo(home, "account")->currentText().contains(QStringLiteral("Alex")), 8000);
        QVERIFY(!panel->isVisible());
        QCOMPARE(browserButton->text(), QStringLiteral("登录微软账号"));
        QCOMPARE(deviceButton->text(), QStringLiteral("设备码登录"));
    }

    void choosingAnInstanceLaunchesWithItsOwnGameDirectory()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture");
        sample.captureJava(capture);
        InstanceStore store;
        const auto survival = store.create(
            {sample.version, QStringLiteral("生存实例"), sample.java + "/bin/java"});
        const auto creative = store.create(
            {sample.version, QStringLiteral("创造实例"), sample.java + "/bin/java"});
        QVERIFY(survival.isValid());
        QVERIFY(creative.isValid());

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        auto *launch = home.findChild<QPushButton *>("launch");
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);

        auto *instance = combo(home, "instance");
        QVERIFY(instance);
        QVERIFY(instance->findData(survival.id) >= 0);
        QVERIFY(instance->findData(creative.id) >= 0);

        // 选择实例 1 启动：游戏拿到的是它自己的可写目录。
        instance->setCurrentIndex(instance->findData(survival.id));
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(capturedArgument(capture, "--gameDir"),
                                  survival.directory, 8000);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 8000);

        // 切换到实例 2 后启动命令改用实例 2 的目录，两者不共享可写内容。
        instance->setCurrentIndex(instance->findData(creative.id));
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(capturedArgument(capture, "--gameDir"),
                                  creative.directory, 8000);
        QVERIFY(survival.directory != creative.directory);

        // 重启启动器后恢复上次选择的实例。
        Home restarted;
        restarted.show();
        QVERIFY(QTest::qWaitForWindowExposed(&restarted));
        QCOMPARE(combo(restarted, "instance")->currentData().toString(), creative.id);
    }

    void creatingAndDeletingAnInstanceFromTheHomepage()
    {
        Sample sample;
        sample.complete();
        InstanceStore store;
        const auto kept = store.create(
            {sample.version, QStringLiteral("保留实例"), sample.java + "/bin/java"});
        QVERIFY(kept.isValid());
        const auto gameBefore = treeSizes(sample.game);

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        auto *launch = home.findChild<QPushButton *>("launch");
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);

        // 通过首页新建一个可命名的实例（应答模态输入框）。
        answerModal(&home, [](QWidget *modal) {
            if (auto *dialog = qobject_cast<QInputDialog *>(modal)) {
                dialog->setTextValue(QStringLiteral("试装模组"));
                dialog->accept();
            }
        });
        QTest::mouseClick(home.findChild<QPushButton *>("new-instance"), Qt::LeftButton);
        auto *instance = combo(home, "instance");
        QVERIFY(instance);
        const auto createdId = instance->currentData().toString();
        QVERIFY(!createdId.isEmpty());
        InstanceStore reloaded;
        const auto created = reloaded.instance(createdId);
        QVERIFY2(created.isValid(), qPrintable(createdId));
        QCOMPARE(created.name, QStringLiteral("试装模组"));
        QVERIFY(QFileInfo(created.savesDirectory()).isDir());
        QVERIFY(QFileInfo(created.modsDirectory()).isDir());
        QVERIFY(QFileInfo(created.configDirectory()).isDir());
        // 新建实例不复制共享资源和 Java。
        QVERIFY(treeSizes(sample.game) == gameBefore);
        QVERIFY(!QFileInfo::exists(created.directory + "/assets"));
        QVERIFY(!QFileInfo::exists(created.directory + "/libraries"));

        // 删除这个实例（应答确认框）：只删它自己的目录，保留实例与共享内容不受影响。
        answerModal(&home, [](QWidget *modal) {
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                if (auto *yes = box->button(QMessageBox::Yes)) yes->click();
            }
        });
        QTest::mouseClick(home.findChild<QPushButton *>("delete-instance"), Qt::LeftButton);
        InstanceStore afterDelete;
        QVERIFY(!afterDelete.instance(createdId).isValid());
        QVERIFY(!QFileInfo::exists(created.directory));
        QCOMPARE(afterDelete.instance(kept.id).directory, kept.directory);
        QVERIFY(QFileInfo(afterDelete.instance(kept.id).savesDirectory()).isDir());
        QVERIFY(treeSizes(sample.game) == gameBefore);
        QVERIFY(QFileInfo(kept.javaExecutable).isFile());
    }

    void importingFromTheHomepageLaunchesTheNewInstance()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture-import");
        sample.captureJava(capture);
        sample.put(sample.game + "/saves/世界甲/level.dat", "level-甲");
        sample.put(sample.game + "/saves/世界乙/level.dat", "level-乙");
        sample.put(sample.game + "/mods/example.jar", "mod");
        sample.put(sample.game + "/config/options.txt", "fov=90");
        const auto gameBefore = treeSizes(sample.game);

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *launch = home.findChild<QPushButton *>("launch");
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);

        // 通过首页的「导入实例」打开真实导入窗口：只保留一个存档，其余保持勾选。
        answerModal(&home, [](QWidget *modal) {
            auto *dialog = qobject_cast<ImportDialog *>(modal);
            if (!dialog) return;
            auto *items = dialog->findChild<QTreeWidget *>("importItems");
            if (auto *unselected = importItem(items, "saves/世界乙"))
                unselected->setCheckState(0, Qt::Unchecked);
            dialog->findChild<QLineEdit *>("importName")->setText(QStringLiteral("导入实例"));
            dialog->findChild<QPushButton *>("importStart")->click();
        });
        QTest::mouseClick(home.findChild<QPushButton *>("import-instance"), Qt::LeftButton);

        // 首页切换到新实例；检查通过后可以从它启动。
        auto *instance = combo(home, "instance");
        QVERIFY(instance);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        InstanceStore reloaded;
        const auto created = reloaded.instance(instance->currentData().toString());
        QVERIFY2(created.isValid(), qPrintable(instance->currentData().toString()));
        QCOMPARE(created.name, QStringLiteral("导入实例"));
        QCOMPARE(created.gameVersion, QStringLiteral("1.20.1"));
        QCOMPARE(created.versionDirectory, QDir(sample.version).absolutePath());
        QVERIFY2(instance->currentText().contains(QStringLiteral("导入实例")),
                 qPrintable(instance->currentText()));
        // 只复制选定的存档；未选的存档与原件都没有被改动。
        QVERIFY(QFileInfo(created.savesDirectory() + "/世界甲/level.dat").isFile());
        QVERIFY(!QFileInfo::exists(created.savesDirectory() + "/世界乙"));
        QVERIFY(QFileInfo(created.modsDirectory() + "/example.jar").isFile());
        QVERIFY(QFileInfo(created.configDirectory() + "/options.txt").isFile());
        QVERIFY(treeSizes(sample.game) == gameBefore);
        QVERIFY(!QFileInfo::exists(created.directory + "/versions"));
        QVERIFY(!QFileInfo::exists(created.directory + "/assets"));
        QVERIFY(!QFileInfo::exists(created.directory + "/libraries"));

        // 从新实例启动一次：--gameDir 指向实例目录。
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 8000);
        QCOMPARE(capturedArgument(capture, "--gameDir"), created.directory);
    }

    void cancelingImportFromTheHomepageKeepsOriginals()
    {
        Sample sample;
        sample.complete();
        sample.put(sample.game + "/saves/世界甲/level.dat", "level-甲");
        sample.put(sample.game + "/mods/example.jar", "mod");
        const auto gameBefore = treeSizes(sample.game);

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *launch = home.findChild<QPushButton *>("launch");
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        auto *instance = combo(home, "instance");
        QVERIFY(instance);
        const int saved = instance->count();

        // 在导入窗口里取消：首页不出现半成品实例，原有状态保持可启动。
        answerModal(&home, [](QWidget *modal) {
            auto *dialog = qobject_cast<ImportDialog *>(modal);
            if (!dialog) return;
            dialog->findChild<QPushButton *>("importCancel")->click();
        });
        QTest::mouseClick(home.findChild<QPushButton *>("import-instance"), Qt::LeftButton);

        QCOMPARE(instance->count(), saved);
        QVERIFY2(label(home, "hint")->text().contains("取消导入"), qPrintable(label(home, "hint")->text()));
        QVERIFY(launch->isEnabled());
        QVERIFY(treeSizes(sample.game) == gameBefore);
    }

    // 旧版正式版与现代版本在同一首页交替启动：各自使用自己的实例、Java 与启动参数，
    // 选择旧版不会改写现代实例的存档、模组或配置。
    void legacyAndModernVersionsLaunchAlternatelyWithoutSharingState()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const QString legacyVersion = sample.game + "/versions/1.12.2";
        const QString legacyHash = QStringLiteral("a9993e364706816aba3e25717850c26c9cd0d89d");
        sample.put(legacyVersion + "/1.12.2.json", R"({
            "id":"1.12.2","type":"release","mainClass":"net.minecraft.client.main.Main",
            "minecraftArguments":"--username ${auth_player_name} --version ${version_name} --gameDir ${game_directory} --assetsDir ${assets_root} --assetIndex ${assets_index_name}",
            "javaVersion":{"component":"jre-legacy","majorVersion":8},
            "downloads":{"client":{"size":3}},
            "libraries":[{"name":"legacy:lib:1.0",
                          "downloads":{"artifact":{"path":"legacy-lib.jar","size":3}}}],
            "assetIndex":{"id":"1.12"}
        })");
        sample.put(legacyVersion + "/1.12.2.jar", "abc");
        sample.put(sample.game + "/libraries/legacy-lib.jar", "lib");
        sample.put(sample.game + "/assets/indexes/1.12.json", R"({"objects":{"a.ogg":{"hash":")"
            R"(a9993e364706816aba3e25717850c26c9cd0d89d","size":3}}})");
        sample.put(sample.game + "/assets/objects/a9/a9993e364706816aba3e25717850c26c9cd0d89d",
                   "abc");
        const auto java8 = sample.temp.filePath("jre-legacy");
        const auto captureModern = sample.temp.filePath("capture-modern");
        const auto captureLegacy = sample.temp.filePath("capture-legacy");
        sample.captureJava(captureModern);
        fakeRuntime(java8 + "/bin/java", captureLegacy);
        sample.put(java8 + "/release", "JAVA_VERSION=\"1.8.0_202\"\nOS_ARCH=\""
            + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
        // 两个版本各有一个实例，首页在检查后会选中与当前版本匹配的那个。
        InstanceStore store;
        const auto legacyInstance =
            store.create({legacyVersion, QStringLiteral("旧版实例"), java8 + "/bin/java"});
        const auto modernInstance =
            store.create({sample.version, QStringLiteral("现代实例"), sample.java + "/bin/java"});
        QVERIFY(legacyInstance.isValid());
        QVERIFY(modernInstance.isValid());

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "离线玩家名")->setText(QStringLiteral("Player"));
        auto *launch = home.findChild<QPushButton *>("launch");
        auto *instance = combo(home, "instance");
        QVERIFY(launch);
        QVERIFY(instance);

        // 先启动现代版本，拿到它自动创建的实例目录。
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(capturedArgument(captureModern, "--username"),
                                  QStringLiteral("Player"), 8000);
        // 等这次启动结束、按钮恢复，再切换版本；游戏运行中检查按钮不可用。
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 8000);
        QCOMPARE(capturedArgument(captureModern, "--gameDir"), modernInstance.directory);
        // 现代实例里放一份可辨认的状态，供旧版启动后核对没有被改动。
        sample.put(modernInstance.directory + "/saves/marker.dat", "modern-world");
        sample.put(modernInstance.directory + "/mods/marker.jar", "modern-mod");
        sample.put(modernInstance.directory + "/config/marker.cfg", "modern-config");

        // 切到旧版：检查通过后用 Java 8 启动，参数走 minecraftArguments。
        field(home, "游戏目录")->setText(legacyVersion);
        field(home, "Java 运行时")->setText(java8);
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(capturedArgument(captureLegacy, "--version"),
                                  QStringLiteral("1.12.2"), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 8000);
        const auto legacyDir = capturedArgument(captureLegacy, "--gameDir");
        QVERIFY2(!legacyDir.isEmpty(), readText(captureLegacy + "/args.txt").toUtf8());
        QCOMPARE(legacyDir, legacyInstance.directory);
        QVERIFY(legacyDir != modernInstance.directory);
        QCOMPARE(capturedArgument(captureLegacy, "--username"), QStringLiteral("Player"));
        QCOMPARE(capturedArgument(captureLegacy, "--assetsDir"), sample.game + "/assets");
        QCOMPARE(capturedArgument(captureLegacy, "--assetIndex"), QStringLiteral("1.12"));
        // 现代实例的存档、模组与配置原样保留。
        QCOMPARE(readText(modernInstance.directory + "/saves/marker.dat"),
                 QStringLiteral("modern-world"));
        QCOMPARE(readText(modernInstance.directory + "/mods/marker.jar"),
                 QStringLiteral("modern-mod"));
        QCOMPARE(readText(modernInstance.directory + "/config/marker.cfg"),
                 QStringLiteral("modern-config"));
        // 同一套件里其他用例可能已经留下实例；只核对两个版本各自的实例都在列表里。
        QVERIFY(instance->findData(legacyInstance.id) >= 0);
        QVERIFY(instance->findData(modernInstance.id) >= 0);

        // 旧版实例里再放一份状态；切回现代版本启动后它也不能被改写。
        sample.put(legacyDir + "/saves/marker.dat", "legacy-world");
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(capturedArgument(captureModern, "--gameDir"),
                                  modernInstance.directory, 8000);
        QCOMPARE(readText(legacyDir + "/saves/marker.dat"), QStringLiteral("legacy-world"));
        QCOMPARE(readText(modernInstance.directory + "/saves/marker.dat"),
                 QStringLiteral("modern-world"));
    }

    void launchUsesTheJavaRecordedByTheInstance()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto readinessCapture = sample.temp.filePath("capture-readiness");
        const auto instanceCapture = sample.temp.filePath("capture-instance");
        sample.captureJava(readinessCapture);
        // 实例记录的运行时与检查用的运行时不同：各自记录收到的参数。
        const auto recorded = sample.temp.filePath("jdk-recorded/bin/java");
        fakeRuntime(recorded, instanceCapture);
        InstanceStore store;
        const auto instance = store.create(
            {sample.version, QStringLiteral("实例 Java"), recorded});
        QVERIFY(instance.isValid());

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        field(home, "离线玩家名")->setText(QStringLiteral("Player"));
        auto *launch = home.findChild<QPushButton *>("launch");
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        QTest::mouseClick(launch, Qt::LeftButton);

        // 实际执行的是实例记录的 Java，检查用的 Java 没有被拿来启动。
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(instanceCapture + "/args.txt"), 8000);
        QVERIFY(!QFileInfo::exists(readinessCapture + "/args.txt"));
        QCOMPARE(capturedArgument(instanceCapture, "--username"), QStringLiteral("Player"));
        QCOMPARE(capturedArgument(instanceCapture, "--gameDir"), instance.directory);
    }

    void missingInstanceJavaFallsBackToTheCheckedRuntime()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture");
        sample.captureJava(capture);
        // 实例记录的 Java 文件随后消失，启动时回落到本轮检查的 Java 并写回实例。
        const auto stale = sample.temp.filePath("stale-jdk/bin/java");
        sample.put(stale, "#!/bin/sh\nexit 0\n");
        QVERIFY(QFile::setPermissions(stale, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                              | QFileDevice::ExeOwner));
        InstanceStore store;
        const auto instance = store.create(
            {sample.version, QStringLiteral("回落实例"), stale});
        QVERIFY(instance.isValid());
        QVERIFY(QFile::remove(stale));

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *launch = home.findChild<QPushButton *>("launch");
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        QTest::mouseClick(launch, Qt::LeftButton);

        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 8000);
        InstanceStore reloaded;
        QCOMPARE(QFileInfo(reloaded.instance(instance.id).javaExecutable).absoluteFilePath(),
                 QFileInfo(sample.java + "/bin/java").absoluteFilePath());
    }

    void deletingTheSelectedInstanceDisablesLaunch()
    {
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture");
        sample.captureJava(capture);
        InstanceStore store;
        const auto instance = store.create(
            {sample.version, QStringLiteral("待删除实例"), sample.java + "/bin/java"});
        QVERIFY(instance.isValid());

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *launch = home.findChild<QPushButton *>("launch");
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);

        // 应答确认框后删除选中的实例。
        answerModal(&home, [](QWidget *modal) {
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                if (auto *yes = box->button(QMessageBox::Yes)) yes->click();
            }
        });
        QTest::mouseClick(home.findChild<QPushButton *>("delete-instance"), Qt::LeftButton);
        // 删除后不能靠「启动游戏」把刚删掉的实例静默重建。
        QVERIFY(!launch->isEnabled());
        QVERIFY2(label(home, "hint")->text().contains(QStringLiteral("已删除")),
                 qPrintable(label(home, "hint")->text()));
        QTest::qWait(200);
        QVERIFY(!QFileInfo::exists(capture + "/args.txt"));
        InstanceStore afterDelete;
        QVERIFY(!afterDelete.instance(instance.id).isValid());
        QVERIFY(!QFileInfo::exists(instance.directory));

        // 玩家明确重新检查之后，才重新建立实例并启动。
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 8000);
        InstanceStore rebuilt;
        bool recreated = false;
        for (const auto &item : rebuilt.instances()) {
            if (item.versionDirectory != sample.version) continue;
            recreated = QFileInfo(item.savesDirectory()).isDir();
        }
        QVERIFY(recreated);
    }

    void instanceOfAnotherVersionIsNotSilentlyReplaced()
    {
        Sample sample;
        sample.complete();
        // 另一个游戏版本：实例接口只需要版本目录存在。
        sample.put(sample.game + "/versions/1.21/1.21.json", "{}");
        const auto capture = sample.temp.filePath("capture");
        sample.captureJava(capture);
        InstanceStore store;
        const auto other = store.create(
            {sample.game + "/versions/1.21", QStringLiteral("另一版本实例"),
             sample.java + "/bin/java"});
        QVERIFY(other.isValid());
        const auto before = store.instances().size();

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *launch = home.findChild<QPushButton *>("launch");
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);

        auto *instance = combo(home, "instance");
        QVERIFY(instance->findData(other.id) >= 0);
        instance->setCurrentIndex(instance->findData(other.id));
        QTest::mouseClick(launch, Qt::LeftButton);

        // 版本不符时说明原因，不静默建立替代实例，也不启动进程。
        QVERIFY2(label(home, "hint")->text().contains(QStringLiteral("不同")),
                 qPrintable(label(home, "hint")->text()));
        QTest::qWait(300);
        QVERIFY(!QFileInfo::exists(capture + "/args.txt"));
        InstanceStore reloaded;
        QCOMPARE(reloaded.instances().size(), before);
        QCOMPARE(reloaded.selected().id, other.id);
        // 没有为当前检查的版本建立替代实例。
        for (const auto &item : reloaded.instances())
            QVERIFY(item.versionDirectory != sample.version);
    }


    // 工单 07 主路径：手动选择的运行时经校验后指定给单个实例；首页显示实际生效的
    // Java 版本与架构，重启后该实例沿用指定，另一个实例和系统默认 Java 不变。
    void assigningJavaToAnInstancePersistsAndIsUsedAfterRestart()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto nativeArchitecture = QSysInfo::currentCpuArchitecture();
        const auto checkCapture = sample.temp.filePath("capture-check");
        const auto assignedCapture = sample.temp.filePath("capture-assigned");
        sample.captureJava(checkCapture);
        const auto assignedJdk = sample.temp.filePath("assigned-jdk");
        fakeJdk(assignedJdk, assignedCapture, QStringLiteral("17.0.21.1"), nativeArchitecture);
        InstanceStore store;
        const auto followed = store.create(
            {sample.version, QStringLiteral("跟随检查的实例"), sample.java + "/bin/java"});
        const auto designated = store.create(
            {sample.version, QStringLiteral("指定 Java 的实例"), sample.java + "/bin/java"});
        QVERIFY(followed.isValid() && designated.isValid());
        // 检查用的 Java 是外部环境的一部分：记录它的内容与 JAVA_HOME，稍后核对没有被改动。
        const auto checkedJavaBefore = treeSizes(sample.java);
        const auto javaHomeBefore = qEnvironmentVariable("JAVA_HOME");

        {
            Home home;
            home.show();
            QVERIFY(QTest::qWaitForWindowExposed(&home));
            field(home, "游戏目录")->setText(sample.version);
            field(home, "Java 运行时")->setText(sample.java);
            auto *launch = home.findChild<QPushButton *>("launch");
            auto *check = home.findChild<QPushButton *>("check");
            QVERIFY(launch && check);
            QTest::mouseClick(check, Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);

            // 首页显示实际生效的 Java 版本与架构。
            const auto description = label(home, "description")->text();
            QVERIFY2(description.contains(QStringLiteral("17.0.9")), qPrintable(description));
            QVERIFY2(description.contains(nativeArchitecture), qPrintable(description));
            QVERIFY(label(home, "instanceJava"));

            auto *instance = combo(home, "instance");
            QVERIFY(instance);
            instance->setCurrentIndex(instance->findData(designated.id));
            QVERIFY2(label(home, "instanceJava")->text().contains(QStringLiteral("跟随检查结果")),
                     qPrintable(label(home, "instanceJava")->text()));

            // 手动选择另一个运行时并只指定给所选实例。
            field(home, "Java 运行时")->setText(assignedJdk);
            auto *assign = home.findChild<QPushButton *>("assign-java");
            QVERIFY(assign);
            QTest::mouseClick(assign, Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(
                label(home, "instanceJava")->text().contains(QStringLiteral("17.0.21.1")), 5000);
            QVERIFY2(label(home, "instanceJava")->text().contains(QStringLiteral("已指定")),
                     qPrintable(label(home, "instanceJava")->text()));
            QVERIFY2(label(home, "instanceJava")->text().contains(nativeArchitecture),
                     qPrintable(label(home, "instanceJava")->text()));

            InstanceStore reloaded;
            QCOMPARE(reloaded.instance(designated.id).javaChoice,
                     QFileInfo(assignedJdk + "/bin/java").absoluteFilePath());
            // 另一个实例没有被这次指定影响。
            QVERIFY(!reloaded.instance(followed.id).hasJavaChoice());
            QCOMPARE(reloaded.instance(followed.id).javaExecutable,
                     QFileInfo(sample.java + "/bin/java").absoluteFilePath());

            // 换回检查用的 Java 重新检查：启动时仍使用实例指定的运行时。
            field(home, "Java 运行时")->setText(sample.java);
            QTest::mouseClick(check, Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
            instance->setCurrentIndex(instance->findData(designated.id));
            QTest::mouseClick(launch, Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(assignedCapture + "/args.txt"), 8000);
            QVERIFY2(!QFileInfo::exists(checkCapture + "/args.txt"),
                     "指定了实例 Java 时不应改用检查用的 Java 启动");
            QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 8000);

            // 另一个实例仍用跟随检查的 Java 启动。
            instance->setCurrentIndex(instance->findData(followed.id));
            QTest::mouseClick(launch, Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(checkCapture + "/args.txt"), 8000);
        }

        // 重启启动器：指定仍在，实例 Java 展示与启动所用运行时都不变。
        QFile::remove(assignedCapture + "/args.txt");
        QFile::remove(checkCapture + "/args.txt");
        Home restarted;
        restarted.show();
        QVERIFY(QTest::qWaitForWindowExposed(&restarted));
        field(restarted, "游戏目录")->setText(sample.version);
        field(restarted, "Java 运行时")->setText(sample.java);
        auto *launch = restarted.findChild<QPushButton *>("launch");
        auto *instance = combo(restarted, "instance");
        QVERIFY(launch && instance);
        instance->setCurrentIndex(instance->findData(designated.id));
        QVERIFY2(label(restarted, "instanceJava")->text().contains(QStringLiteral("已指定")),
                 qPrintable(label(restarted, "instanceJava")->text()));
        QVERIFY(label(restarted, "instanceJava")->text().contains(QStringLiteral("17.0.21.1")));
        QTest::mouseClick(restarted.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        instance->setCurrentIndex(instance->findData(designated.id));
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(assignedCapture + "/args.txt"), 8000);
        QVERIFY(!QFileInfo::exists(checkCapture + "/args.txt"));

        // 系统默认 Java 与检查用的运行时保持原样：内容没有变化，JAVA_HOME 没有被改写。
        QCOMPARE(treeSizes(sample.java), checkedJavaBefore);
        QCOMPARE(qEnvironmentVariable("JAVA_HOME"), javaHomeBefore);
        InstanceStore finalState;
        QCOMPARE(finalState.instance(designated.id).javaChoice,
                 QFileInfo(assignedJdk + "/bin/java").absoluteFilePath());
        QVERIFY(!finalState.instance(followed.id).hasJavaChoice());
    }

    // 工单 07 三条错误路径：指定的运行时缺失、版本不符、架构不符时都在启动前说明
    // 具体问题并列出兼容选择；不启动进程，不改变其他实例的设置。
    void unusableAssignedJavaBlocksLaunchWithReasonAndChoices()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto nativeArchitecture = QSysInfo::currentCpuArchitecture();
        const auto otherArchitecture = nativeArchitecture == QStringLiteral("arm64")
            ? QStringLiteral("x86_64") : QStringLiteral("aarch64");
        const auto capture = sample.temp.filePath("capture-blocked");
        sample.captureJava(capture);

        // 三个实例：指定分别在之后被删除、被改为低版本、被改为其他架构。
        InstanceStore store;
        const auto missing = store.create(
            {sample.version, QStringLiteral("运行时已删除"), sample.java + "/bin/java"});
        const auto older = store.create(
            {sample.version, QStringLiteral("版本不符"), sample.java + "/bin/java"});
        const auto foreign = store.create(
            {sample.version, QStringLiteral("架构不符"), sample.java + "/bin/java"});
        QVERIFY(missing.isValid() && older.isValid() && foreign.isValid());

        const auto missingJdk = sample.temp.filePath("missing-jdk");
        fakeJdk(missingJdk, capture, QStringLiteral("17.0.21.1"), nativeArchitecture);
        QVERIFY(store.designateJava(missing.id, missingJdk + "/bin/java"));
        QVERIFY(QFile::remove(missingJdk + "/bin/java"));

        const auto olderJdk = sample.temp.filePath("older-jdk");
        fakeJdk(olderJdk, capture, QStringLiteral("17.0.21.1"), nativeArchitecture);
        QVERIFY(store.designateJava(older.id, olderJdk + "/bin/java"));
        sample.put(olderJdk + "/release",
                   QStringLiteral("JAVA_VERSION=\"1.8.0_202\"\nOS_ARCH=\"%1\"\n")
                       .arg(nativeArchitecture).toUtf8());

        const auto foreignJdk = sample.temp.filePath("foreign-jdk");
        fakeJdk(foreignJdk, capture, QStringLiteral("17.0.21.1"), nativeArchitecture);
        QVERIFY(store.designateJava(foreign.id, foreignJdk + "/bin/java"));
        sample.put(foreignJdk + "/release",
                   QStringLiteral("JAVA_VERSION=\"17.0.21.1\"\nOS_ARCH=\"%1\"\n")
                       .arg(otherArchitecture).toUtf8());

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *launch = home.findChild<QPushButton *>("launch");
        auto *instance = combo(home, "instance");
        QVERIFY(launch && instance);
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);

        struct Case {
            QString id;
            QString keyword;
            QString label;
        };
        const QVector<Case> cases{
            {missing.id, QStringLiteral("不存在"), QStringLiteral("运行时已删除")},
            {older.id, QStringLiteral("Java 8"), QStringLiteral("版本不符")},
            {foreign.id, QStringLiteral("架构"), QStringLiteral("架构不符")},
        };
        for (const auto &current : cases) {
            instance->setCurrentIndex(instance->findData(current.id));
            QTest::mouseClick(launch, Qt::LeftButton);
            QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(),
                                      QStringLiteral("需要处理"), 3000);
            const auto hint = label(home, "hint")->text();
            QVERIFY2(hint.contains(current.keyword), qPrintable(current.label + "：" + hint));
            QVERIFY(home.findChild<QPushButton *>("details")->isVisible());
            // 详情里给出兼容选择：本轮检查的 Java 可用于这个游戏版本。
            const auto shown = detailsText(home);
            QVERIFY2(shown.contains(QStringLiteral("可用选择")), qPrintable(shown));
            QVERIFY2(shown.contains(sample.java + "/bin/java"), qPrintable(shown));
            // 启动被阻止：没有创建 Java 进程。
            QTest::qWait(150);
            QVERIFY2(!QFileInfo::exists(capture + "/args.txt"),
                     qPrintable(QStringLiteral("不应启动：") + current.label));

            // 三次阻止都没有改变任何实例的指定，其他实例保持原样。
            InstanceStore reloaded;
            QCOMPARE(reloaded.instance(missing.id).javaChoice,
                     QFileInfo(missingJdk + "/bin/java").absoluteFilePath());
            QCOMPARE(reloaded.instance(older.id).javaChoice,
                     QFileInfo(olderJdk + "/bin/java").absoluteFilePath());
            QCOMPARE(reloaded.instance(foreign.id).javaChoice,
                     QFileInfo(foreignJdk + "/bin/java").absoluteFilePath());
        }

        // 玩家改用兼容选择：把检查用的 Java 指定给该实例后即可启动。
        instance->setCurrentIndex(instance->findData(older.id));
        field(home, "Java 运行时")->setText(sample.java);
        QTest::mouseClick(home.findChild<QPushButton *>("assign-java"), Qt::LeftButton);
        InstanceStore afterRepair;
        QCOMPARE(afterRepair.instance(older.id).javaChoice,
                 QFileInfo(sample.java + "/bin/java").absoluteFilePath());
        // 其他两个实例的指定保持不变。
        QCOMPARE(afterRepair.instance(missing.id).javaChoice,
                 QFileInfo(missingJdk + "/bin/java").absoluteFilePath());
        QCOMPARE(afterRepair.instance(foreign.id).javaChoice,
                 QFileInfo(foreignJdk + "/bin/java").absoluteFilePath());
        field(home, "Java 运行时")->setText(sample.java);
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        instance->setCurrentIndex(instance->findData(older.id));
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 8000);
    }

    // 指定本身也先校验：版本或架构不符时说明原因，并直接给出兼容运行时供选择。
    void assigningAnIncompatibleJavaExplainsAndOffersCompatibleChoices()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto nativeArchitecture = QSysInfo::currentCpuArchitecture();
        const auto capture = sample.temp.filePath("capture-assign");
        sample.captureJava(capture);
        const auto incompatibleJdk = sample.temp.filePath("incompatible-jdk");
        fakeJdk(incompatibleJdk, capture, QStringLiteral("1.8.0_202"), nativeArchitecture);
        InstanceStore store;
        const auto instance = store.create(
            {sample.version, QStringLiteral("校验实例"), sample.java + "/bin/java"});
        QVERIFY(instance.isValid());

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        auto *launch = home.findChild<QPushButton *>("launch");
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        auto *combo = home.findChild<QComboBox *>("instance");
        QVERIFY(combo);
        combo->setCurrentIndex(combo->findData(instance.id));

        // 选择 Java 8 后点「指定此 Java」：不能直接生效，界面列出兼容运行时供选择。
        field(home, "Java 运行时")->setText(incompatibleJdk);
        QStringList offered;
        answerModal(&home, [&offered](QWidget *modal) {
            if (auto *dialog = qobject_cast<QInputDialog *>(modal)) {
                offered = dialog->comboBoxItems();
                dialog->accept();
            }
        });
        QTest::mouseClick(home.findChild<QPushButton *>("assign-java"), Qt::LeftButton);
        QVERIFY2(!offered.isEmpty(), "应列出兼容的运行时供选择");
        // 兼容选择包含本轮检查过的 Java，并标出实际版本与架构。
        QVERIFY(offered.join('\n').contains(sample.java + "/bin/java"));
        QVERIFY(offered.join('\n').contains(QStringLiteral("17.0.9")));
        InstanceStore afterChoice;
        QCOMPARE(afterChoice.instance(instance.id).javaChoice,
                 QFileInfo(sample.java + "/bin/java").absoluteFilePath());
        QVERIFY(label(home, "instanceJava")->text().contains(QStringLiteral("已指定")));
        QVERIFY2(label(home, "instanceJava")->text().contains(QStringLiteral("17.0.9")),
                 qPrintable(label(home, "instanceJava")->text()));

        // 取消选择时仍说明具体问题，并保留实例原有的指定。
        field(home, "Java 运行时")->setText(incompatibleJdk);
        answerModal(&home, [](QWidget *modal) {
            if (auto *dialog = qobject_cast<QInputDialog *>(modal)) dialog->reject();
        });
        QTest::mouseClick(home.findChild<QPushButton *>("assign-java"), Qt::LeftButton);
        QVERIFY2(label(home, "hint")->text().contains(QStringLiteral("Java 8")),
                 qPrintable(label(home, "hint")->text()));
        const auto shown = detailsText(home);
        QVERIFY2(shown.contains(QStringLiteral("可用选择")), qPrintable(shown));
        InstanceStore afterCancel;
        QCOMPARE(afterCancel.instance(instance.id).javaChoice,
                 QFileInfo(sample.java + "/bin/java").absoluteFilePath());
        QVERIFY(!label(home, "hint")->text().contains(QStringLiteral("已为实例")));
    }

    // 运行时架构无法识别时不能显示成已核验：指定可用（版本相符），但界面必须
    // 明确写「架构未核验」，启动前只核对了版本。
    void unknownAssignedArchitectureIsShownAsUnverified()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture-unverified");
        sample.captureJava(capture);
        // release 没有 OS_ARCH，可执行文件是脚本、没有平台元数据。
        const auto unverifiedJdk = sample.temp.filePath("unverified-jdk");
        fakeRuntime(unverifiedJdk + "/bin/java", capture);
        sample.put(unverifiedJdk + "/release", "JAVA_VERSION=\"17.0.4\"\n");
        InstanceStore store;
        const auto instance = store.create(
            {sample.version, QStringLiteral("架构未核验实例"), sample.java + "/bin/java"});
        QVERIFY(instance.isValid());

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *check = home.findChild<QPushButton *>("check");
        auto *launch = home.findChild<QPushButton *>("launch");
        QVERIFY(check && launch);
        QTest::mouseClick(check, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        auto *combo = home.findChild<QComboBox *>("instance");
        combo->setCurrentIndex(combo->findData(instance.id));

        // 版本满足要求，可以指定；但界面不能把无法识别的架构说成已核验。
        field(home, "Java 运行时")->setText(unverifiedJdk);
        QTest::mouseClick(home.findChild<QPushButton *>("assign-java"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(
            label(home, "instanceJava")->text().contains(QStringLiteral("架构未核验")), 5000);
        QVERIFY2(label(home, "hint")->text().contains(QStringLiteral("架构未核验")),
                 qPrintable(label(home, "hint")->text()));
        InstanceStore reloaded;
        QCOMPARE(reloaded.instance(instance.id).javaChoice,
                 QFileInfo(unverifiedJdk + "/bin/java").absoluteFilePath());
        // 首页检查结果的说明也必须是「架构未核验」，不能显示成某个架构。
        field(home, "Java 运行时")->setText(sample.java);
        QTest::mouseClick(check, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);

        // 已知信息没有冲突，指定运行时仍可用于该实例。
        combo->setCurrentIndex(combo->findData(instance.id));
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 8000);
    }

    void restartRestoresTheLastChosenAccount()
    {
        {
            Home home;
            home.show();
            QVERIFY(QTest::qWaitForWindowExposed(&home));
            auto *account = combo(home, "account");
            auto *save = home.findChild<QPushButton *>("save-account");
            QVERIFY(account);
            QVERIFY(save);
            field(home, "离线玩家名")->setText(QStringLiteral("Alice"));
            QTest::mouseClick(save, Qt::LeftButton);
            field(home, "离线玩家名")->setText(QStringLiteral("Bob"));
            QTest::mouseClick(save, Qt::LeftButton);
            const int alice = account->findText(QStringLiteral("Alice"));
            QVERIFY(alice >= 0);
            account->setCurrentIndex(alice);
            QCOMPARE(field(home, "离线玩家名")->text(), QStringLiteral("Alice"));
        }
        {
            // 重启启动器后恢复上次的有效选择。
            Home restarted;
            restarted.show();
            QVERIFY(QTest::qWaitForWindowExposed(&restarted));
            auto *account = combo(restarted, "account");
            QCOMPARE(account->currentText(), QStringLiteral("Alice"));
            QCOMPARE(field(restarted, "离线玩家名")->text(), QStringLiteral("Alice"));
            const int bob = account->findText(QStringLiteral("Bob"));
            QVERIFY(bob >= 0);
            account->setCurrentIndex(bob);
            QCOMPARE(field(restarted, "离线玩家名")->text(), QStringLiteral("Bob"));
        }
        {
            Home again;
            again.show();
            QVERIFY(QTest::qWaitForWindowExposed(&again));
            QCOMPARE(combo(again, "account")->currentText(), QStringLiteral("Bob"));
        }
    }

    // 重启后首页直接恢复上次的实例并完成必要检查：不点「开始检查」也能启动。
    void restartRestoresTheReadyInstanceWithoutAnotherCheckClick()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture-restart");
        sample.captureJava(capture);
        InstanceStore store;
        const auto instance = store.create(
            {sample.version, QStringLiteral("上次实例"), sample.java + "/bin/java"});
        QVERIFY(instance.isValid());

        Home restarted;
        restarted.show();
        QVERIFY(QTest::qWaitForWindowExposed(&restarted));

        // 首页优先展示本地有效选择：游戏目录、Java、实例都已恢复。
        QCOMPARE(field(restarted, "游戏目录")->text(),
                 QDir::toNativeSeparators(sample.version));
        QCOMPARE(field(restarted, "Java 运行时")->text(),
                 QDir::toNativeSeparators(sample.java + "/bin/java"));
        QCOMPARE(combo(restarted, "instance")->currentData().toString(), instance.id);

        auto *launch = restarted.findChild<QPushButton *>("launch");
        QVERIFY(launch);
        QTRY_COMPARE_WITH_TIMEOUT(label(restarted, "badge")->text(),
                                  QStringLiteral("文件检查通过"), 5000);
        QVERIFY(launch->isEnabled());
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(capturedArgument(capture, "--gameDir"),
                                  instance.directory, 8000);
    }

    // 上次的实例指向已经不存在的游戏版本目录：不自动使用，交给玩家重新选择。
    void invalidRestoredInstanceAsksThePlayerToChooseAgain()
    {
        Sample sample;
        sample.complete();
        InstanceStore store;
        const auto stale = store.create(
            {sample.version, QStringLiteral("失效实例"), sample.java + "/bin/java"});
        QVERIFY(stale.isValid());
        QVERIFY(QDir(sample.version).removeRecursively());

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        QVERIFY(field(home, "游戏目录")->text().isEmpty());
        QVERIFY2(label(home, "hint")->text().contains(QStringLiteral("已不存在")),
                 qPrintable(label(home, "hint")->text()));
        QCOMPARE(label(home, "badge")->text(), QStringLiteral("需要处理"));
        QVERIFY(!home.findChild<QPushButton *>("launch")->isEnabled());
        // 实例仍列出来，由玩家决定重新选择游戏目录还是重建实例。
        QCOMPARE(combo(home, "instance")->currentData().toString(), stale.id);
    }

    // 恢复的实例确实缺文件时，仍然逐项提示缺项，而不是当成可启动。
    void restoredInstanceReportsItsMissingFiles()
    {
        Sample sample;
        sample.complete();
        InstanceStore store;
        const auto instance = store.create(
            {sample.version, QStringLiteral("缺件实例"), sample.java + "/bin/java"});
        QVERIFY(instance.isValid());
        QVERIFY(QFile::remove(sample.version + "/1.20.1.jar"));

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(),
                                  QStringLiteral("需要处理"), 5000);
        QVERIFY2(label(home, "hint")->text().contains(QStringLiteral("1.20.1.jar")),
                 qPrintable(label(home, "hint")->text()));
        QVERIFY(home.findChild<QPushButton *>("details")->isVisible());
        QVERIFY(!home.findChild<QPushButton *>("launch")->isEnabled());
    }

    // 自动检查还在等待时玩家改选：迟到的检查结果不覆盖新选择，也不把首页改成就绪。
    void lateAutomaticCheckDoesNotOverwriteANewSelection()
    {
        Sample sample;
        sample.complete();
        InstanceStore store;
        const auto instance = store.create(
            {sample.version, QStringLiteral("恢复实例"), sample.java + "/bin/java"});
        QVERIFY(instance.isValid());

        QSemaphore gate;
        Home home;
        home.setReadinessCheck([&gate, &sample, &instance](const QString &, const QString &) {
            return QtConcurrent::run([&gate, &sample, &instance] {
                gate.acquire();
                Readiness ready;
                ready.version = QStringLiteral("1.20.1");
                ready.versionDirectory = instance.versionDirectory;
                ready.gameRoot = sample.game;
                ready.javaExecutable = sample.java + "/bin/java";
                return ready;
            });
        });
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(), QStringLiteral("检查中"), 5000);

        // 玩家直接改选 Java（没有重新检查）：自动检查仍在等待返回。
        const auto changedJava = sample.java + "/";
        field(home, "Java 运行时")->setText(QDir::toNativeSeparators(changedJava));
        QCOMPARE(label(home, "badge")->text(), QStringLiteral("等待检查"));

        gate.release();
        QTest::qWait(200);
        // 迟到结果被丢弃：首页保持玩家改选后的状态。
        QCOMPARE(label(home, "badge")->text(), QStringLiteral("等待检查"));
        QVERIFY(!home.findChild<QPushButton *>("launch")->isEnabled());
        QCOMPARE(field(home, "游戏目录")->text(),
                 QDir::toNativeSeparators(sample.version));
        QCOMPARE(field(home, "Java 运行时")->text(),
                 QDir::toNativeSeparators(changedJava));
    }

    // 主动改选另一个游戏版本的实例：首页自己填入该实例的目录并做必要检查，无需手动改目录。
    void choosingAnotherVersionInstanceChecksItWithoutManualPaths()
    {
        Sample sample;
        sample.complete();
        const auto otherVersion = sample.game + "/versions/1.21";
        sample.put(otherVersion + "/1.21.json",
                   readText(sample.version + "/1.20.1.json").toUtf8());
        sample.put(otherVersion + "/1.21.jar", "abc");
        InstanceStore store;
        const auto restored = store.create(
            {sample.version, QStringLiteral("恢复实例"), sample.java + "/bin/java"});
        const auto other = store.create(
            {otherVersion, QStringLiteral("另一版本"), sample.java + "/bin/java"});
        QVERIFY(restored.isValid());
        QVERIFY(other.isValid());
        store.select(restored.id);

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(),
                                  QStringLiteral("文件检查通过"), 5000);

        auto *instance = combo(home, "instance");
        instance->setCurrentIndex(instance->findData(other.id));
        QTRY_COMPARE_WITH_TIMEOUT(field(home, "游戏目录")->text(),
                                  QDir::toNativeSeparators(otherVersion), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(),
                                  QStringLiteral("文件检查通过"), 5000);
        QCOMPARE(instance->currentData().toString(), other.id);
        QVERIFY(home.findChild<QPushButton *>("launch")->isEnabled());
    }

    // 后台版本查询一直等待时，恢复的已就绪实例仍能完成必要检查并启动；
    // 迟到的查询结果只写入缓存，不改写玩家的选择。
    void slowVersionRefreshDoesNotDelayReadyInstance()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture-refresh");
        sample.captureJava(capture);
        InstanceStore store;
        const auto instance = store.create(
            {sample.version, QStringLiteral("已就绪实例"), sample.java + "/bin/java"});
        QVERIFY(instance.isValid());

        QSemaphore gate;
        QSemaphore started;
        const CatalogFetch fetch = [&gate, &started](const QUrl &, QByteArray *body, QString *error) {
            started.release();
            gate.acquire();
            QFile file(fixturePath(QStringLiteral("version_manifest_v2.json")));
            if (!file.open(QIODevice::ReadOnly)) {
                *error = QStringLiteral("没有夹具");
                return false;
            }
            *body = file.readAll();
            return true;
        };
        Home home;
        home.setCatalogSetup({fetch, CatalogCache{sample.cache}, {}});
        home.setVersionRefreshDelay(0);
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));

        // 后台版本查询已经发起并且一直等待。
        QTRY_VERIFY_WITH_TIMEOUT(started.available() > 0, 5000);
        started.acquire();
        auto *launch = home.findChild<QPushButton *>("launch");
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        QCOMPARE(label(home, "badge")->text(), QStringLiteral("文件检查通过"));
        QCOMPARE(combo(home, "instance")->currentData().toString(), instance.id);
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(capturedArgument(capture, "--gameDir"),
                                  instance.directory, 8000);
        // 等假 Java 正常退出后再记录提示，避免把启动阶段的变化当成刷新结果。
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(),
                                  QStringLiteral("游戏已退出"), 8000);

        // 查询没返回时首页和启动都已完成：本地就绪不受后台版本查询影响。
        QVERIFY(!QFileInfo(sample.cache + "/version_manifest_v2.json").isFile());
        const auto hintBefore = label(home, "hint")->text();
        gate.release();
        QTRY_VERIFY_WITH_TIMEOUT(
            QFileInfo(sample.cache + "/version_manifest_v2.json").isFile(), 5000);
        QTest::qWait(100);
        // 迟到的刷新结果不改写当前选择与提示。
        QCOMPARE(combo(home, "instance")->currentData().toString(), instance.id);
        QCOMPARE(field(home, "游戏目录")->text(),
                 QDir::toNativeSeparators(instance.versionDirectory));
        QCOMPARE(label(home, "hint")->text(), hintBefore);
    }

    // 断网时后台版本刷新失败：首页仍用本地实例完成检查并启动，不显示取数错误。
    void failedVersionRefreshLeavesLocalLaunchUsable()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture-offline");
        sample.captureJava(capture);
        InstanceStore store;
        const auto instance = store.create(
            {sample.version, QStringLiteral("离线实例"), sample.java + "/bin/java"});
        QVERIFY(instance.isValid());

        QSemaphore tries;
        const CatalogFetch fetch = [&tries](const QUrl &, QByteArray *, QString *error) {
            tries.release();
            *error = QStringLiteral("无法连接网络");
            return false;
        };
        Home home;
        home.setCatalogSetup({fetch, CatalogCache{sample.cache}, {}});
        home.setVersionRefreshDelay(0);
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        QTRY_VERIFY_WITH_TIMEOUT(tries.available() > 0, 5000);
        tries.acquire();
        auto *launch = home.findChild<QPushButton *>("launch");
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        QTest::qWait(100);
        QCOMPARE(label(home, "badge")->text(), QStringLiteral("文件检查通过"));
        QVERIFY2(!label(home, "hint")->text().contains(QStringLiteral("无法获取")),
                 qPrintable(label(home, "hint")->text()));
        QTest::mouseClick(launch, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(capturedArgument(capture, "--gameDir"),
                                  instance.directory, 8000);
    }

    // 下载安装占着后台线程时，首页的点击、滚动和切换实例仍然有反馈，安装结果照常回到首页。
    void homepageStaysResponsiveWhileAnotherInstallRuns()
    {
        Sample sample;
        sample.complete();
        // 两个同版本实例：安装期间切换实例只改变启动目标，不触发重新检查。
        InstanceStore store;
        const auto survival = store.create(
            {sample.version, QStringLiteral("生存实例"), sample.java + "/bin/java"});
        const auto creative = store.create(
            {sample.version, QStringLiteral("创造实例"), sample.java + "/bin/java"});
        QVERIFY(survival.isValid());
        QVERIFY(creative.isValid());

        QTemporaryDir managed;
        QVERIFY(managed.isValid());
        const auto installRoot = managed.filePath("managed");
        const auto cacheRoot = managed.filePath("catalog");
        const QByteArray clientBytes = "abc";
        const QByteArray libraryBytes = "xy";
        const QByteArray assetBytes = "a";
        const auto clientSha = QString::fromLatin1(
            QCryptographicHash::hash(clientBytes, QCryptographicHash::Sha1).toHex());
        const auto librarySha = QString::fromLatin1(
            QCryptographicHash::hash(libraryBytes, QCryptographicHash::Sha1).toHex());
        const auto assetSha = QString::fromLatin1(
            QCryptographicHash::hash(assetBytes, QCryptographicHash::Sha1).toHex());
        const auto assetDirectory = assetSha.left(2);
        const auto indexBody = QJsonDocument(QJsonObject{{"objects", QJsonObject{
            {"test.txt", QJsonObject{{"hash", assetSha}, {"size", assetBytes.size()}}}}}}).toJson();
        const auto indexSha = QString::fromLatin1(
            QCryptographicHash::hash(indexBody, QCryptographicHash::Sha1).toHex());
        const auto clientUrl = QStringLiteral(
            "https://piston-data.mojang.com/v1/objects/c/client.jar");
        const auto libraryUrl = QStringLiteral(
            "https://libraries.minecraft.net/a/b/1/b-1.jar");
        const auto indexUrl = QStringLiteral(
            "https://piston-meta.mojang.com/v1/packages/i/5.json");
        const auto versionUrl = QStringLiteral(
            "https://piston-meta.mojang.com/v1/packages/v/1.20.1.json");
        const auto assetUrl = QStringLiteral("https://resources.download.minecraft.net/%1/%2")
                                  .arg(assetDirectory, assetSha);
        const auto versionBody = QJsonDocument(QJsonObject{
            {"id", "1.20.1"},
            {"type", "release"},
            {"mainClass", "net.minecraft.client.main.Main"},
            {"javaVersion", QJsonObject{{"majorVersion", 17}}},
            {"arguments", QJsonObject{{"game", QJsonArray{}}, {"jvm", QJsonArray{}}}},
            {"downloads", QJsonObject{{"client", QJsonObject{
                {"url", clientUrl}, {"sha1", clientSha}, {"size", clientBytes.size()}}}}},
            {"libraries", QJsonArray{QJsonObject{
                {"name", "a:b:1"},
                {"downloads", QJsonObject{{"artifact", QJsonObject{
                    {"path", "a/b/1/b-1.jar"}, {"url", libraryUrl},
                    {"sha1", librarySha}, {"size", libraryBytes.size()}}}}}}}},
            {"assetIndex", QJsonObject{{"id", "5"}, {"url", indexUrl},
                                       {"sha1", indexSha}, {"size", indexBody.size()}}}}).toJson();
        // 足够多的版本条目，让版本列表在安装期间仍有可滚动的内容。
        QJsonArray versions{QJsonObject{{"id", "1.20.1"}, {"type", "release"},
                                        {"url", versionUrl}, {"sha1", QString::fromLatin1(
                                            QCryptographicHash::hash(
                                                versionBody, QCryptographicHash::Sha1).toHex())}}};
        for (int index = 0; index < 40; ++index) {
            versions.append(QJsonObject{
                {"id", QStringLiteral("24w%1a").arg(index, 2, 10, QLatin1Char('0'))},
                {"type", "snapshot"},
                {"url", QStringLiteral("https://piston-meta.mojang.com/v1/packages/%1.json")
                            .arg(index)},
                {"sha1", QString()}});
        }
        const auto manifestBody = QJsonDocument(QJsonObject{
            {"latest", QJsonObject{{"release", "1.20.1"}, {"snapshot", "1.20.1"}}},
            {"versions", versions}}).toJson();
        QHash<QString, QByteArray> bodies{
            {"https://piston-meta.mojang.com/mc/game/version_manifest_v2.json", manifestBody},
            {versionUrl, versionBody},
            {indexUrl, indexBody},
            {clientUrl, clientBytes},
            {libraryUrl, libraryBytes},
            {assetUrl, assetBytes}};
        const CatalogFetch fetch = [bodies](const QUrl &url, QByteArray *body, QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
        QSemaphore downloadStarted;
        QSemaphore releaseDownload;
        const DownloadFetch download = [bodies, &downloadStarted, &releaseDownload](
                                           const QUrl &url, const DownloadResume &resume,
                                           DownloadResponse *response, QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            if (url.fileName(QUrl::FullyDecoded).endsWith(QStringLiteral("client.jar"))) {
                downloadStarted.release();
                releaseDownload.acquire();
            }
            const auto content = bodies.value(url.toString());
            const auto offset = resume.offset;
            response->body = offset > 0 ? content.mid(offset) : content;
            response->partial = offset > 0;
            response->totalSize = content.size();
            return true;
        };

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{cacheRoot}, {}});
        home.setInstallSetup({fetch, download, DownloadSource::Official, installRoot,
                              managed.filePath("java"), sample.java + "/bin/java"});
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(),
                                  QStringLiteral("文件检查通过"), 5000);
        auto *instance = combo(home, "instance");
        QVERIFY(instance->findData(survival.id) >= 0);
        QVERIFY(instance->findData(creative.id) >= 0);

        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = versionTree(dialog);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 1, 5000);
        tree->setCurrentItem(versionItem(*tree, QStringLiteral("1.20.1")));
        auto *installButton = dialog->findChild<QPushButton *>("installVersion");
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible() && installButton->isEnabled(), 5000);
        answerModal(&home, [](QWidget *modal) {
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                if (auto *yes = box->button(QMessageBox::Yes)) yes->click();
            }
        });
        QTest::mouseClick(installButton, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(downloadStarted.available() > 0, 8000);
        downloadStarted.acquire();
        // 任何断言失败都不能把安装线程永远挡在信号量上（否则进程退出会等它）。
        bool downloadReleased = false;
        auto releaseGuard = qScopeGuard([&] {
            if (!downloadReleased) releaseDownload.release();
        });

        // 下载被挡在后台线程里：首页的实例切换、按钮和版本列表仍然响应。
        QVERIFY(home.findChild<QPushButton *>("check")->isEnabled());
        instance->setCurrentIndex(instance->findData(creative.id));
        QCOMPARE(instance->currentData().toString(), creative.id);
        instance->setCurrentIndex(instance->findData(survival.id));
        QCOMPARE(instance->currentData().toString(), survival.id);
        auto *scroll = tree->verticalScrollBar();
        QVERIFY(scroll);
        QVERIFY2(scroll->maximum() > 0, "版本列表在安装期间应保持可滚动");
        // 安装进行中，版本列表本身仍接受点击与滚轮：点是真实点击到行上的。
        QVERIFY2(tree->isEnabled(), "安装期间版本列表应保持可交互，而不是整块禁用");
        auto *installStatus = dialog->findChild<QLabel *>("installStatus");
        QVERIFY(installStatus);
        auto *other = versionItem(*tree, QStringLiteral("24w00a"));
        QVERIFY(other);
        scroll->setValue(scroll->minimum());
        const QRect rowRect = tree->visualItemRect(other);
        QVERIFY2(!rowRect.isEmpty(), "待点击的版本行应在可视区域内");
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, rowRect.center());
        QCOMPARE(tree->currentItem(),
                 static_cast<QTreeWidgetItem *>(other));
        // 改选另一个版本看预览时，正在进行的安装仍显示进度与禁用按钮，不被预览刷新盖掉。
        QTRY_VERIFY_WITH_TIMEOUT(installButton->text().contains(QStringLiteral("正在安装")), 2000);
        QVERIFY(installButton->isVisible());
        QVERIFY(!installButton->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(!installStatus->text().isEmpty(), 2000);
        const int beforeWheel = scroll->value();
        const QPointF viewportCenter(tree->viewport()->rect().center());
        QWheelEvent wheel(viewportCenter,
                          tree->viewport()->mapToGlobal(viewportCenter.toPoint()),
                          QPoint(), QPoint(0, -120), Qt::NoButton, Qt::NoModifier,
                          Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(tree->viewport(), &wheel);
        QVERIFY2(scroll->value() > beforeWheel,
                 "安装期间在版本列表上滚动滚轮应改变列表位置");
        // 安装按钮在任务结束前保持禁用，避免重复提交；首页入口不受影响。
        QVERIFY(!installButton->isEnabled());
        QVERIFY(home.findChild<QPushButton *>("install-game")->isEnabled());

        // 放开下载后安装照常完成，并像工单 05 一样把首页指向新安装的版本。
        downloadReleased = true;
        releaseDownload.release();
        QTRY_VERIFY_WITH_TIMEOUT(installStatus->text().contains(QStringLiteral("已安装")), 8000);
        QTRY_COMPARE_WITH_TIMEOUT(field(home, "游戏目录")->text(),
                                  QDir::toNativeSeparators(installRoot + "/versions/1.20.1"),
                                  5000);
        QTRY_VERIFY_WITH_TIMEOUT(home.findChild<QPushButton *>("launch")->isEnabled(), 8000);
    }

    void windowPreferenceDefaultsToKeepAndIsRemembered()
    {
        {
            Home home;
            home.show();
            QVERIFY(QTest::qWaitForWindowExposed(&home));
            auto *preference = combo(home, "windowPreference");
            QVERIFY(preference);
            QCOMPARE(preference->count(), 3);
            QCOMPARE(preference->currentData().toInt(), int(WindowPreference::Keep));
            QVERIFY(preference->currentText().contains(QStringLiteral("保持原样")));
            preference->setCurrentIndex(preference->findData(int(WindowPreference::HideUntilExit)));
            QCOMPARE(preference->currentData().toInt(), int(WindowPreference::HideUntilExit));
        }
        {
            // 重启启动器后恢复上次的窗口偏好。
            Home restarted;
            restarted.show();
            QVERIFY(QTest::qWaitForWindowExposed(&restarted));
            QCOMPARE(combo(restarted, "windowPreference")->currentData().toInt(),
                     int(WindowPreference::HideUntilExit));
        }
    }

    void hideModeHidesOnlyAfterTheGameStartsThenRestores()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        sample.scriptJava("printf 'Setting user: Steve\\n'\n"
                          "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                          "sleep 1\n");
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        QVector<WindowIntent> intents;
        home.setWindowIntentHandler([&intents](WindowIntent intent) { intents.append(intent); });
        auto *preference = combo(home, "windowPreference");
        preference->setCurrentIndex(preference->findData(int(WindowPreference::HideUntilExit)));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *launch = home.findChild<QPushButton *>("launch");
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        QTest::mouseClick(launch, Qt::LeftButton);

        // 取得游戏已开始运行的信号后隐藏，游戏结束后恢复：测试只记录意图，窗口本身保持可见。
        QTRY_VERIFY_WITH_TIMEOUT(intentNames(intents).contains(QStringLiteral("Restore")), 8000);
        QCOMPARE(intentNames(intents),
                 (QStringList{QStringLiteral("Keep"), QStringLiteral("Hide"), QStringLiteral("Restore")}));
        QVERIFY(home.isVisible());
    }

    void hideModeRestoresAfterTheGameCrashes()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        // 取得游戏已开始运行的信号后再崩溃，与正常结束一样恢复窗口。
        sample.scriptJava("printf 'Setting user: Steve\\n'\n"
                          "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                          "sleep 1\nkill -9 $$\n");
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        QVector<WindowIntent> intents;
        home.setWindowIntentHandler([&intents](WindowIntent intent) { intents.append(intent); });
        auto *preference = combo(home, "windowPreference");
        preference->setCurrentIndex(preference->findData(int(WindowPreference::HideUntilExit)));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *launch = home.findChild<QPushButton *>("launch");
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        QTest::mouseClick(launch, Qt::LeftButton);

        QTRY_VERIFY_WITH_TIMEOUT(intentNames(intents).contains(QStringLiteral("Restore")), 8000);
        QCOMPARE(intentNames(intents),
                 (QStringList{QStringLiteral("Keep"), QStringLiteral("Hide"), QStringLiteral("Restore")}));
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(), QStringLiteral("游戏已退出"), 5000);
        QVERIFY(home.isVisible());
    }

    void quitModeQuitsOnlyAfterTheGameStarts()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        sample.scriptJava("printf 'Setting user: Steve\\n'\n"
                          "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
                          "sleep 1\n");
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        QVector<WindowIntent> intents;
        home.setWindowIntentHandler([&intents](WindowIntent intent) { intents.append(intent); });
        auto *preference = combo(home, "windowPreference");
        preference->setCurrentIndex(preference->findData(int(WindowPreference::QuitOnSuccess)));
        field(home, "游戏目录")->setText(sample.version);
        field(home, "Java 运行时")->setText(sample.java);
        auto *launch = home.findChild<QPushButton *>("launch");
        QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
        QTest::mouseClick(launch, Qt::LeftButton);

        QTRY_VERIFY_WITH_TIMEOUT(intents.contains(WindowIntent::Quit), 8000);
        QTest::qWait(1200);
        // 完全退出模式：退出后启动器保持退出状态，不再恢复窗口。
        QCOMPARE(intentNames(intents),
                 (QStringList{QStringLiteral("Keep"), QStringLiteral("Quit")}));
        QVERIFY(home.isVisible());
    }

    void failedLaunchKeepsTheWindowWithRedactedDiagnostics()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        const QStringList secrets{QStringLiteral("fictional-token-one"),
                                  QStringLiteral("fictional-token-two"),
                                  QStringLiteral("fictional-credential-six")};
        const QVector<WindowPreference> modes{WindowPreference::Keep,
                                              WindowPreference::HideUntilExit,
                                              WindowPreference::QuitOnSuccess};
        for (const auto mode : modes) {
            Sample sample;
            sample.complete();
            // 虚构的访问令牌、刷新令牌和登录凭据混在提前退出的输出里。
            sample.scriptJava(
                "printf 'Preparing Minecraft client\\n'\n"
                "printf 'accessToken=fictional-token-one\\n'\n"
                "printf 'refresh_token=fictional-token-two\\n'\n"
                "printf '%s\\n' 'passwd=fictional-credential-six'\n"
                "printf 'Error: could not find or load main class\\n'\n"
                "exit 1\n");
            Home home;
            home.show();
            QVERIFY(QTest::qWaitForWindowExposed(&home));
            QVector<WindowIntent> intents;
            home.setWindowIntentHandler([&intents](WindowIntent intent) { intents.append(intent); });
            auto *preference = combo(home, "windowPreference");
            preference->setCurrentIndex(preference->findData(int(mode)));
            QCOMPARE(preference->currentData().toInt(), int(mode));
            field(home, "游戏目录")->setText(sample.version);
            field(home, "Java 运行时")->setText(sample.java);
            auto *launch = home.findChild<QPushButton *>("launch");
            QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
            QTest::mouseClick(launch, Qt::LeftButton);
            QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(), QStringLiteral("启动失败"), 8000);

            // 启动成功前失败：三种偏好都保留可操作的窗口，不隐藏也不退出。
            QVERIFY(home.isVisible());
            QVERIFY2(!intents.contains(WindowIntent::Hide), qPrintable(intentNames(intents).join(',')));
            QVERIFY(!intents.contains(WindowIntent::Quit));
            QVERIFY(intents.contains(WindowIntent::Keep));
            QCOMPARE(label(home, "title")->text(), QStringLiteral("启动失败"));
            QVERIFY2(label(home, "hint")->text().contains(QStringLiteral("提前退出")),
                     qPrintable(label(home, "hint")->text()));
            QVERIFY2(label(home, "description")->text().contains(QStringLiteral("恢复建议")),
                     qPrintable(label(home, "description")->text()));

            // 详情窗口显示原因、恢复建议和日志，全部经过脱敏。
            const auto shown = detailsText(home);
            QVERIFY2(shown.contains(QStringLiteral("恢复建议")), qPrintable(shown));
            QVERIFY2(shown.contains(QStringLiteral("Preparing Minecraft client")), qPrintable(shown));
            QVERIFY2(shown.contains(QStringLiteral("已隐藏")), qPrintable(shown));

            // 复制出的诊断内容同样脱敏。
            auto *copy = home.findChild<QPushButton *>("copy-diagnostics");
            QVERIFY(copy);
            QVERIFY(copy->isVisible());
            QTest::mouseClick(copy, Qt::LeftButton);
            const auto copied = QGuiApplication::clipboard()->text();
            QVERIFY2(copied.contains(QStringLiteral("恢复建议")), qPrintable(copied));
            QVERIFY(copied.contains(QStringLiteral("已隐藏")));
            QVERIFY(copied.contains(QStringLiteral("Preparing Minecraft client")));

            for (const auto &secret : secrets) {
                QVERIFY2(!label(home, "hint")->text().contains(secret), qPrintable(secret));
                QVERIFY2(!label(home, "description")->text().contains(secret), qPrintable(secret));
                QVERIFY2(!shown.contains(secret), qPrintable(secret));
                QVERIFY2(!copied.contains(secret), qPrintable(secret));
            }
            // 写出的日志文件也脱敏：应用数据目录里不出现任何虚构凭据。
            for (const auto &file : filesUnder(qEnvironmentVariable("HOME"))) {
                const auto content = readText(file);
                for (const auto &secret : secrets)
                    QVERIFY2(!content.contains(secret), qPrintable(file + " 中含 " + secret));
            }
        }
    }

    void initializationFailureAfterEarlyLogLinesKeepsTheWindowInEveryPreference()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        // 工单 17 C05：Java 进程已创建、甚至已经打印早期日志行，但游戏初始化失败。
        // 三种偏好都必须保留可操作窗口，不能隐藏或退出。
        const QVector<WindowPreference> modes{WindowPreference::Keep,
                                              WindowPreference::HideUntilExit,
                                              WindowPreference::QuitOnSuccess};
        for (const auto mode : modes) {
            Sample sample;
            sample.complete();
            // 1.20.1 的早期行先出现，随后窗口/渲染初始化失败并以非零码退出。
            sample.scriptJava(
                "printf 'Setting user: Steve\\n'\n"
                "printf 'Backend library: LWJGL version 3.3.1 build 7\\n'\n"
                "printf 'LWJGL Version: 3.3.1\\n'\n"
                "printf 'Failed to create the game window\\n'\n"
                "exit 1\n");
            Home home;
            home.show();
            QVERIFY(QTest::qWaitForWindowExposed(&home));
            QVector<WindowIntent> intents;
            home.setWindowIntentHandler([&intents](WindowIntent intent) { intents.append(intent); });
            auto *preference = combo(home, "windowPreference");
            preference->setCurrentIndex(preference->findData(int(mode)));
            QCOMPARE(preference->currentData().toInt(), int(mode));
            field(home, "游戏目录")->setText(sample.version);
            field(home, "Java 运行时")->setText(sample.java);
            auto *launch = home.findChild<QPushButton *>("launch");
            QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
            QTest::mouseClick(launch, Qt::LeftButton);

            QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(), QStringLiteral("启动失败"), 8000);
            QVERIFY(home.isVisible());
            QVERIFY2(!intents.contains(WindowIntent::Hide), qPrintable(intentNames(intents).join(',')));
            QVERIFY2(!intents.contains(WindowIntent::Quit), qPrintable(intentNames(intents).join(',')));
            QVERIFY(intents.contains(WindowIntent::Keep));
            QVERIFY2(label(home, "hint")->text().contains(QStringLiteral("提前退出")),
                     qPrintable(label(home, "hint")->text()));
            QVERIFY2(label(home, "description")->text().contains(QStringLiteral("恢复建议")),
                     qPrintable(label(home, "description")->text()));
        }
    }

    // 旧格式版本的假 Java 只输出前置日志后就初始化失败：必须按启动失败保留窗口，
    // 不能把 Setting user:/LWJGL Version 当成运行信号；三种窗口偏好都不隐藏、不退出。
    void legacyPreludeOnlyFailureKeepsWindowWithoutRunning()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        const QVector<WindowPreference> modes{WindowPreference::Keep,
                                              WindowPreference::HideUntilExit,
                                              WindowPreference::QuitOnSuccess};
        for (const auto mode : modes) {
            Sample sample;
            sample.complete();
            const QString legacyVersion = sample.game + "/versions/1.12.2";
            sample.put(legacyVersion + "/1.12.2.json", R"({
                "id":"1.12.2","type":"release","mainClass":"net.minecraft.client.main.Main",
                "minecraftArguments":"--username ${auth_player_name} --version ${version_name} --gameDir ${game_directory} --assetsDir ${assets_root} --assetIndex ${assets_index_name}",
                "javaVersion":{"component":"jre-legacy","majorVersion":8},
                "downloads":{"client":{"size":3}},
                "libraries":[{"name":"legacy:lib:1.0",
                              "downloads":{"artifact":{"path":"legacy-lib.jar","size":3}}}],
                "assetIndex":{"id":"1.12"}
            })");
            sample.put(legacyVersion + "/1.12.2.jar", "abc");
            sample.put(sample.game + "/libraries/legacy-lib.jar", "lib");
            sample.put(sample.game + "/assets/indexes/1.12.json", R"({"objects":{"a.ogg":{"hash":")"
                R"(a9993e364706816aba3e25717850c26c9cd0d89d","size":3}}})");
            sample.put(sample.game + "/assets/objects/a9/"
                       "a9993e364706816aba3e25717850c26c9cd0d89d", "abc");
            const auto java8 = sample.temp.filePath("jre-legacy");
            sample.put(java8 + "/bin/java",
                       "#!/bin/sh\nprintf 'Setting user: Steve\\n'\n"
                       "printf 'LWJGL Version: 2.9.0\\n'\n"
                       "printf 'Failed to create the game window\\n'\n"
                       "exit 1\n");
            QVERIFY(QFile::setPermissions(java8 + "/bin/java",
                                          QFileDevice::ReadOwner | QFileDevice::ExeOwner));
            sample.put(java8 + "/release", "JAVA_VERSION=\"1.8.0_202\"\nOS_ARCH=\""
                + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");

            Home home;
            home.show();
            QVERIFY(QTest::qWaitForWindowExposed(&home));
            QVector<WindowIntent> intents;
            home.setWindowIntentHandler([&intents](WindowIntent intent) { intents.append(intent); });
            auto *preference = combo(home, "windowPreference");
            preference->setCurrentIndex(preference->findData(int(mode)));
            QCOMPARE(preference->currentData().toInt(), int(mode));
            field(home, "游戏目录")->setText(legacyVersion);
            field(home, "Java 运行时")->setText(java8);
            auto *launch = home.findChild<QPushButton *>("launch");
            QTest::mouseClick(home.findChild<QPushButton *>("check"), Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(launch->isEnabled(), 5000);
            QTest::mouseClick(launch, Qt::LeftButton);
            QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(), QStringLiteral("启动失败"), 8000);
            QVERIFY(home.isVisible());
            QVERIFY2(!intents.contains(WindowIntent::Hide), qPrintable(intentNames(intents).join(',')));
            QVERIFY2(!intents.contains(WindowIntent::Quit), qPrintable(intentNames(intents).join(',')));
            QVERIFY(intents.contains(WindowIntent::Keep));
            QVERIFY2(label(home, "hint")->text().contains(QStringLiteral("提前退出")),
                     qPrintable(label(home, "hint")->text()));
            QVERIFY2(detailsText(home).contains(QStringLiteral("Failed to create the game window")),
                     qPrintable(label(home, "hint")->text()));
        }
    }

    // 首页「安装」入口：确认一次后从注入的来源把版本装到启动器管理的目录，
    // 界面显示进度与来源，完成后首页自动检查并准备可启动实例。测试不联网。
    void installEntryDownloadsManagedVersion()
    {
        Sample sample;
        sample.complete();
        QTemporaryDir managed;
        QVERIFY(managed.isValid());
        const auto installRoot = managed.filePath("managed");
        const auto cacheRoot = managed.filePath("catalog");

        const QByteArray clientBytes = "abc";
        const QByteArray libraryBytes = "xy";
        const QByteArray assetBytes = "a";
        const auto clientSha = QString::fromLatin1(
            QCryptographicHash::hash(clientBytes, QCryptographicHash::Sha1).toHex());
        const auto librarySha = QString::fromLatin1(
            QCryptographicHash::hash(libraryBytes, QCryptographicHash::Sha1).toHex());
        const auto assetSha = QString::fromLatin1(
            QCryptographicHash::hash(assetBytes, QCryptographicHash::Sha1).toHex());
        const auto assetDirectory = assetSha.left(2);
        const auto indexBody = QJsonDocument(QJsonObject{{"objects", QJsonObject{
            {"test.txt", QJsonObject{{"hash", assetSha}, {"size", assetBytes.size()}}}}}}).toJson();
        const auto indexSha = QString::fromLatin1(
            QCryptographicHash::hash(indexBody, QCryptographicHash::Sha1).toHex());

        const auto clientUrl = QStringLiteral(
            "https://piston-data.mojang.com/v1/objects/c/client.jar");
        const auto libraryUrl = QStringLiteral(
            "https://libraries.minecraft.net/a/b/1/b-1.jar");
        const auto indexUrl = QStringLiteral(
            "https://piston-meta.mojang.com/v1/packages/i/5.json");
        const auto versionUrl = QStringLiteral(
            "https://piston-meta.mojang.com/v1/packages/v/1.20.1.json");
        const auto assetUrl = QStringLiteral("https://resources.download.minecraft.net/%1/%2")
                                  .arg(assetDirectory, assetSha);

        const auto versionBody = QJsonDocument(QJsonObject{
            {"id", "1.20.1"},
            {"type", "release"},
            {"mainClass", "net.minecraft.client.main.Main"},
            {"javaVersion", QJsonObject{{"majorVersion", 17}}},
            {"arguments", QJsonObject{{"game", QJsonArray{}}, {"jvm", QJsonArray{}}}},
            {"downloads", QJsonObject{{"client", QJsonObject{
                {"url", clientUrl}, {"sha1", clientSha}, {"size", clientBytes.size()}}}}},
            {"libraries", QJsonArray{QJsonObject{
                {"name", "a:b:1"},
                {"downloads", QJsonObject{{"artifact", QJsonObject{
                    {"path", "a/b/1/b-1.jar"}, {"url", libraryUrl},
                    {"sha1", librarySha}, {"size", libraryBytes.size()}}}}}}}},
            {"assetIndex", QJsonObject{{"id", "5"}, {"url", indexUrl},
                                       {"sha1", indexSha}, {"size", indexBody.size()}}}}).toJson();
        const auto manifestBody = QJsonDocument(QJsonObject{
            {"latest", QJsonObject{{"release", "1.20.1"}, {"snapshot", "1.20.1"}}},
            {"versions", QJsonArray{QJsonObject{
                {"id", "1.20.1"}, {"type", "release"}, {"url", versionUrl},
                {"sha1", QString::fromLatin1(QCryptographicHash::hash(
                             versionBody, QCryptographicHash::Sha1).toHex())}}}}}).toJson();

        QHash<QString, QByteArray> bodies{
            {"https://piston-meta.mojang.com/mc/game/version_manifest_v2.json", manifestBody},
            {versionUrl, versionBody},
            {indexUrl, indexBody},
            {clientUrl, clientBytes},
            {libraryUrl, libraryBytes},
            {assetUrl, assetBytes}};
        const CatalogFetch fetch = [bodies](const QUrl &url, QByteArray *body, QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
        const DownloadFetch download = [bodies](const QUrl &url, const DownloadResume &resume,
                                                DownloadResponse *response, QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            const auto content = bodies.value(url.toString());
            const auto offset = resume.offset;
            if (offset > 0) {
                response->body = content.mid(offset);
                response->partial = true;
            } else {
                response->body = content;
                response->partial = false;
            }
            response->totalSize = content.size();
            return true;
        };

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{cacheRoot}, {}});
        home.setInstallSetup({fetch, download, DownloadSource::Official, installRoot,
                              managed.filePath("java"), sample.java + "/bin/java"});
        auto *install = home.findChild<QPushButton *>("install-game");
        QVERIFY(install);
        QVERIFY(install->isVisible());
        QTest::mouseClick(install, Qt::LeftButton);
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
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible() && installButton->isEnabled(), 5000);

        // 应答确认框后开始安装：进度与来源显示在安装窗口，同时更新首页提示。
        answerModal(&home, [](QWidget *modal) {
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                if (auto *yes = box->button(QMessageBox::Yes)) yes->click();
            }
        });
        QTest::mouseClick(installButton, Qt::LeftButton);

        const auto versionDirectory = installRoot + "/versions/1.20.1";
        auto *installStatus = dialog->findChild<QLabel *>("installStatus");
        QVERIFY(installStatus);
        // 安装文件由后台并发下载：先等安装完成（此时所有文件已校验落盘），
        // 再核对每个文件，避免只看到客户端 jar 就断言其它并发文件。
        QTRY_VERIFY_WITH_TIMEOUT(installStatus->text().contains(QStringLiteral("已安装")), 8000);
        QVERIFY(QFileInfo(versionDirectory + "/1.20.1.jar").isFile());
        QVERIFY(QFileInfo(versionDirectory + "/1.20.1.json").isFile());
        QVERIFY(QFileInfo(installRoot + "/libraries/a/b/1/b-1.jar").isFile());
        QVERIFY(QFileInfo(installRoot + "/assets/objects/" + assetDirectory + "/" + assetSha)
                    .isFile());
        QVERIFY(installStatus->text().contains(QStringLiteral("官方源")));

        // 首页接收安装结果：游戏目录改成新版本，检查通过后自动准备实例。
        QTRY_COMPARE_WITH_TIMEOUT(field(home, "游戏目录")->text(),
                                  QDir::toNativeSeparators(versionDirectory), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(home.findChild<QPushButton *>("launch")->isEnabled(), 8000);
        QCOMPARE(field(home, "Java 运行时")->text(),
                 QDir::toNativeSeparators(sample.java + "/bin/java"));
        QVERIFY(label(home, "hint")->text().contains(QStringLiteral("已准备可启动的游戏实例")));
    }

    // 首页「安装」入口的加载器选择：预览区分 Fabric Loader 与 Fabric API，
    // 确认清单写明加载器；取消确认不写入任何文件。
    void installEntryPreviewsFabricAndCancelKeepsFiles()
    {
        QTemporaryDir managed;
        const auto installRoot = managed.filePath("managed");
        const auto clientBytes = QByteArrayLiteral("abc");
        const auto clientSha = QString::fromLatin1(
            QCryptographicHash::hash(clientBytes, QCryptographicHash::Sha1).toHex());
        const auto indexBody = QByteArrayLiteral("{\"objects\":{}}");
        const auto indexSha = QString::fromLatin1(
            QCryptographicHash::hash(indexBody, QCryptographicHash::Sha1).toHex());
        const auto clientUrl = QStringLiteral("https://piston-data.mojang.com/v1/objects/c/c.jar");
        const auto versionUrl = QStringLiteral(
            "https://piston-meta.mojang.com/v1/packages/v/1.20.1.json");
        const auto indexUrl = QStringLiteral(
            "https://piston-meta.mojang.com/v1/packages/i/5.json");

        QJsonObject clientDownload;
        clientDownload.insert(QStringLiteral("url"), clientUrl);
        clientDownload.insert(QStringLiteral("sha1"), clientSha);
        clientDownload.insert(QStringLiteral("size"), clientBytes.size());
        QJsonObject assetIndex;
        assetIndex.insert(QStringLiteral("id"), QStringLiteral("5"));
        assetIndex.insert(QStringLiteral("url"), indexUrl);
        assetIndex.insert(QStringLiteral("sha1"), indexSha);
        assetIndex.insert(QStringLiteral("size"), indexBody.size());
        QJsonObject javaVersion;
        javaVersion.insert(QStringLiteral("majorVersion"), 17);
        QJsonObject versionObject;
        versionObject.insert(QStringLiteral("id"), QStringLiteral("1.20.1"));
        versionObject.insert(QStringLiteral("type"), QStringLiteral("release"));
        versionObject.insert(QStringLiteral("mainClass"),
                             QStringLiteral("net.minecraft.client.main.Main"));
        versionObject.insert(QStringLiteral("javaVersion"), javaVersion);
        versionObject.insert(QStringLiteral("downloads"),
                             QJsonObject{{QStringLiteral("client"), clientDownload}});
        versionObject.insert(QStringLiteral("libraries"), QJsonArray{});
        versionObject.insert(QStringLiteral("assetIndex"), assetIndex);
        const auto versionBody = QJsonDocument(versionObject).toJson();
        const auto manifestBody = QJsonDocument(QJsonObject{
            {QStringLiteral("latest"),
             QJsonObject{{QStringLiteral("release"), QStringLiteral("1.20.1")},
                         {QStringLiteral("snapshot"), QStringLiteral("1.20.1")}}},
            {QStringLiteral("versions"),
             QJsonArray{QJsonObject{
                 {QStringLiteral("id"), QStringLiteral("1.20.1")},
                 {QStringLiteral("type"), QStringLiteral("release")},
                 {QStringLiteral("url"), versionUrl},
                 {QStringLiteral("sha1"), QString::fromLatin1(
                      QCryptographicHash::hash(versionBody, QCryptographicHash::Sha1).toHex())}}}}}).toJson();

        const QString listUrl =
            QStringLiteral("https://meta.fabricmc.net/v2/versions/loader/1.20.1");
        const QString singleUrl = listUrl + QStringLiteral("/0.20.1");
        const QString profileUrl = singleUrl + QStringLiteral("/profile/json");
        QHash<QString, QByteArray> bodies{
            {QStringLiteral("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json"),
             manifestBody},
            {versionUrl, versionBody},
            {listUrl, fabricFixture(QStringLiteral("loader-list-1.20.1.json"))},
            {singleUrl, fabricFixture(QStringLiteral("loader-1.20.1-0.20.1.json"))},
            {profileUrl, fabricFixture(QStringLiteral("profile-1.20.1-0.20.1.json"))},
            {QStringLiteral("https://maven.fabricmc.net/net/fabricmc/intermediary/1.20.1/"
                            "intermediary-1.20.1.jar.sha1"),
             fabricFixture(QStringLiteral("intermediary-1.20.1.jar.sha1"))},
            {QStringLiteral("https://maven.fabricmc.net/net/fabricmc/fabric-loader/0.20.1/"
                            "fabric-loader-0.20.1.jar.sha1"),
             fabricFixture(QStringLiteral("fabric-loader-0.20.1.jar.sha1"))}};
        const CatalogFetch fetch = [bodies](const QUrl &url, QByteArray *body, QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{managed.filePath("cache")}, {}});
        home.setInstallSetup({fetch,
                              [](const QUrl &, const DownloadResume &, DownloadResponse *, QString *error) {
                                  *error = QStringLiteral("取消确认时不应下载");
                                  return false;
                              },
                              DownloadSource::Official, installRoot,
                              managed.filePath("java"), sampleJava(managed)});
        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = dialog->findChild<QTreeWidget *>("versionTree");
        QVERIFY(tree);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        auto *item = versionItem(*tree, QStringLiteral("1.20.1"));
        QVERIFY(item);
        tree->setCurrentItem(item);

        auto *loaderChoice = dialog->findChild<QComboBox *>("loaderChoice");
        QVERIFY(loaderChoice);
        auto *installButton = dialog->findChild<QPushButton *>("installVersion");
        QVERIFY(installButton);
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(loaderChoice->count() > 1, 5000);
        int fabricIndex = -1;
        for (int index = 0; index < loaderChoice->count(); ++index) {
            if (loaderChoice->itemText(index).contains(QStringLiteral("0.20.1"))) {
                fabricIndex = index;
                break;
            }
        }
        QVERIFY(fabricIndex > 0);
        loaderChoice->setCurrentIndex(fabricIndex);
        auto *details = dialog->findChild<QPlainTextEdit *>("previewDetails");
        QVERIFY(details);
        QTRY_VERIFY_WITH_TIMEOUT(
            details->toPlainText().contains(QStringLiteral("Fabric Loader 0.20.1")), 5000);
        QVERIFY(details->toPlainText().contains(QStringLiteral("Fabric API")));
        auto *loaderStatus = dialog->findChild<QLabel *>("loaderStatus");
        QVERIFY(loaderStatus);
        QVERIFY(loaderStatus->text().contains(QStringLiteral("Fabric Loader")));
        QVERIFY(installButton->isEnabled());

        QString confirmation;
        answerModal(&home, [&confirmation](QWidget *modal) {
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                confirmation = box->text();
                if (auto *no = box->button(QMessageBox::No)) no->click();
            }
        });
        QTest::mouseClick(installButton, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!confirmation.isEmpty(), 3000);
        QVERIFY2(confirmation.contains(QStringLiteral("Fabric Loader 0.20.1")),
                 qPrintable(confirmation));
        QVERIFY(confirmation.contains(QStringLiteral("Fabric API")));
        auto *installStatus = dialog->findChild<QLabel *>("installStatus");
        QVERIFY(installStatus);
        QTRY_VERIFY_WITH_TIMEOUT(
            installStatus->text().contains(QStringLiteral("已取消安装")), 3000);
        QVERIFY(!QFileInfo::exists(installRoot + "/versions"));
    }


    // 工单 10：安装失败时安装窗口直接给出可执行的恢复操作，首页提示同步说明；
    // 已下载内容不会被当成可用资源，也不会出现半成品文件。
    void installFailureShowsRecoveryActions()
    {
        Sample sample;
        sample.complete();
        QTemporaryDir managed;
        QVERIFY(managed.isValid());
        const auto installRoot = managed.filePath("managed");
        const auto cacheRoot = managed.filePath("catalog");

        const QByteArray clientBytes = "abc";
        const QByteArray assetBytes = "a";
        const auto clientSha = QString::fromLatin1(
            QCryptographicHash::hash(clientBytes, QCryptographicHash::Sha1).toHex());
        const auto assetSha = QString::fromLatin1(
            QCryptographicHash::hash(assetBytes, QCryptographicHash::Sha1).toHex());
        const auto assetDirectory = assetSha.left(2);
        const auto indexBody = QJsonDocument(QJsonObject{{"objects", QJsonObject{
            {"test.txt", QJsonObject{{"hash", assetSha}, {"size", assetBytes.size()}}}}}}).toJson();
        const auto indexSha = QString::fromLatin1(
            QCryptographicHash::hash(indexBody, QCryptographicHash::Sha1).toHex());
        const auto clientUrl = QStringLiteral(
            "https://piston-data.mojang.com/v1/objects/c/client.jar");
        const auto indexUrl = QStringLiteral(
            "https://piston-meta.mojang.com/v1/packages/i/5.json");
        const auto versionUrl = QStringLiteral(
            "https://piston-meta.mojang.com/v1/packages/v/1.20.1.json");
        const auto assetUrl = QStringLiteral("https://resources.download.minecraft.net/%1/%2")
                                  .arg(assetDirectory, assetSha);
        const auto versionBody = QJsonDocument(QJsonObject{
            {"id", "1.20.1"},
            {"type", "release"},
            {"mainClass", "net.minecraft.client.main.Main"},
            {"javaVersion", QJsonObject{{"majorVersion", 17}}},
            {"arguments", QJsonObject{{"game", QJsonArray{}}, {"jvm", QJsonArray{}}}},
            {"downloads", QJsonObject{{"client", QJsonObject{
                {"url", clientUrl}, {"sha1", clientSha}, {"size", clientBytes.size()}}}}},
            {"libraries", QJsonArray{}},
            {"assetIndex", QJsonObject{{"id", "5"}, {"url", indexUrl},
                                       {"sha1", indexSha}, {"size", indexBody.size()}}}}).toJson();
        const auto manifestBody = QJsonDocument(QJsonObject{
            {"latest", QJsonObject{{"release", "1.20.1"}, {"snapshot", "1.20.1"}}},
            {"versions", QJsonArray{QJsonObject{
                {"id", "1.20.1"}, {"type", "release"}, {"url", versionUrl},
                {"sha1", QString::fromLatin1(QCryptographicHash::hash(
                             versionBody, QCryptographicHash::Sha1).toHex())}}}}}).toJson();
        QHash<QString, QByteArray> bodies{
            {"https://piston-meta.mojang.com/mc/game/version_manifest_v2.json", manifestBody},
            {versionUrl, versionBody},
            {indexUrl, indexBody},
            {assetUrl, assetBytes}};
        const CatalogFetch fetch = [bodies](const QUrl &url, QByteArray *body, QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
        // 客户端文件始终 404：安装必须失败，但其他文件不受影响。
        const DownloadFetch download = [bodies](const QUrl &url, const DownloadResume &,
                                                DownloadResponse *response, QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            const auto content = bodies.value(url.toString());
            response->body = content;
            response->partial = false;
            response->totalSize = content.size();
            return true;
        };

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{cacheRoot}, {}});
        home.setInstallSetup({fetch, download, DownloadSource::Official, installRoot,
                              managed.filePath("java"), sample.java + "/bin/java"});
        auto *install = home.findChild<QPushButton *>("install-game");
        QVERIFY(install);
        QTest::mouseClick(install, Qt::LeftButton);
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
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible() && installButton->isEnabled(), 5000);
        answerModal(&home, [](QWidget *modal) {
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                if (auto *yes = box->button(QMessageBox::Yes)) yes->click();
            }
        });
        QTest::mouseClick(installButton, Qt::LeftButton);
        auto *installStatus = dialog->findChild<QLabel *>("installStatus");
        QVERIFY(installStatus);
        QTRY_VERIFY_WITH_TIMEOUT(installStatus->text().contains(QStringLiteral("未能安装")), 8000);
        const auto text = installStatus->text();
        QVERIFY2(text.contains(QStringLiteral("重试安装")), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("原有游戏实例")), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("存档")), qPrintable(text));
        QCOMPARE(installButton->text(), QStringLiteral("重试安装"));
        QTRY_VERIFY_WITH_TIMEOUT(
            label(home, "hint")->text().contains(QStringLiteral("安装失败")), 5000);
        // 失败文件没有落成目标文件，也没有留下 .part。
        QVERIFY(!QFileInfo::exists(installRoot + "/versions/1.20.1/1.20.1.jar"));
        QVERIFY(!QFileInfo::exists(installRoot + "/versions/1.20.1/1.20.1.jar.part"));
    }

    // 锁定来源缺文件时安装窗口指出暂停项与原因，提供重试、本地补件与
    // 仅为该文件临时换源；未授权前不向另一来源请求该文件。
    void lockedInstallShowsPausedFileAndRecoveryChoices()
    {
        SourcePreferenceStore().save(DownloadSourceMode::OfficialOnly);
        Sample sample;
        QTemporaryDir managed;
        QVERIFY(managed.isValid());
        const auto installRoot = managed.filePath("managed");
        const auto cacheRoot = managed.filePath("catalog");
        const QByteArray clientBytes = "abc";
        const QByteArray libraryBytes = "xy";
        const QByteArray assetBytes = "a";
        const auto sha = [](const QByteArray &bytes) {
            return QString::fromLatin1(
                QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
        };
        const auto clientSha = sha(clientBytes);
        const auto librarySha = sha(libraryBytes);
        const auto assetSha = sha(assetBytes);
        const auto assetDirectory = assetSha.left(2);
        const auto indexBody = QJsonDocument(QJsonObject{{"objects", QJsonObject{
            {"test.txt",
             QJsonObject{{"hash", assetSha}, {"size", assetBytes.size()}}}}}}).toJson();
        const auto indexSha = sha(indexBody);
        const auto clientUrl =
            QStringLiteral("https://piston-data.mojang.com/v1/objects/c/client.jar");
        const auto libraryUrl = QStringLiteral("https://libraries.minecraft.net/a/b/1/b-1.jar");
        const auto indexUrl =
            QStringLiteral("https://piston-meta.mojang.com/v1/packages/i/5.json");
        const auto versionUrl =
            QStringLiteral("https://piston-meta.mojang.com/v1/packages/v/1.20.1.json");
        const auto assetUrl = QStringLiteral("https://resources.download.minecraft.net/%1/%2")
                                  .arg(assetDirectory, assetSha);
        const auto mirrorLibrary = sourceUrl(QUrl(libraryUrl),
                                             DownloadSource::BmclApi).toString();
        const auto versionBody = QJsonDocument(QJsonObject{
            {"id", "1.20.1"},
            {"type", "release"},
            {"mainClass", "net.minecraft.client.main.Main"},
            {"javaVersion", QJsonObject{{"majorVersion", 17}}},
            {"arguments", QJsonObject{{"game", QJsonArray{}}, {"jvm", QJsonArray{}}}},
            {"downloads", QJsonObject{{"client", QJsonObject{
                {"url", clientUrl}, {"sha1", clientSha}, {"size", clientBytes.size()}}}}},
            {"libraries", QJsonArray{QJsonObject{
                {"name", "a:b:1"},
                {"downloads", QJsonObject{{"artifact", QJsonObject{
                    {"path", "a/b/1/b-1.jar"}, {"url", libraryUrl},
                    {"sha1", librarySha}, {"size", libraryBytes.size()}}}}}}}},
            {"assetIndex", QJsonObject{{"id", "5"}, {"url", indexUrl},
                                       {"sha1", indexSha}, {"size", indexBody.size()}}}}).toJson();
        const auto manifestBody = QJsonDocument(QJsonObject{
            {"latest", QJsonObject{{"release", "1.20.1"}, {"snapshot", "1.20.1"}}},
            {"versions", QJsonArray{QJsonObject{
                {"id", "1.20.1"}, {"type", "release"}, {"url", versionUrl},
                {"sha1", sha(versionBody)}}}}}).toJson();
        // 官方源缺少依赖库；BMCLAPI 有它，但锁定官方源时不得请求。
        QHash<QString, QByteArray> bodies{
            {"https://piston-meta.mojang.com/mc/game/version_manifest_v2.json", manifestBody},
            {versionUrl, versionBody},
            {indexUrl, indexBody},
            {clientUrl, clientBytes},
            {assetUrl, assetBytes},
            {mirrorLibrary, libraryBytes}};
        auto requested = std::make_shared<RequestLog>();
        const CatalogFetch fetch = [bodies](const QUrl &url, QByteArray *body, QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
        const DownloadFetch download = [bodies, requested](const QUrl &url,
                                                          const DownloadResume &resume,
                                                          DownloadResponse *response,
                                                          QString *error) {
            requested->record(url);
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            const auto content = bodies.value(url.toString());
            const auto offset = resume.offset;
            response->body = offset > 0 ? content.mid(offset) : content;
            response->partial = offset > 0;
            response->totalSize = content.size();
            return true;
        };

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{cacheRoot}, {}});
        home.setInstallSetup({fetch, download, DownloadSource::Official, installRoot,
                              managed.filePath("java"), sample.java + "/bin/java"});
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
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible() && installButton->isEnabled(), 5000);
        answerModal(&home, [](QWidget *modal) {
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                if (auto *yes = box->button(QMessageBox::Yes)) yes->click();
            }
        });
        QTest::mouseClick(installButton, Qt::LeftButton);

        auto *installStatus = dialog->findChild<QLabel *>("installStatus");
        QVERIFY(installStatus);
        QTRY_COMPARE_WITH_TIMEOUT(installButton->text(), QStringLiteral("重试安装"), 8000);
        QVERIFY2(installStatus->text().contains(QStringLiteral("暂停")),
                 qPrintable(installStatus->text()));
        QVERIFY2(installStatus->text().contains(QStringLiteral("b-1.jar")),
                 qPrintable(installStatus->text()));
        QVERIFY(installStatus->text().contains(QStringLiteral("本地补件")));
        QVERIFY(!requested->contains(mirrorLibrary));
        auto *pausedFiles = dialog->findChild<QComboBox *>("pausedFiles");
        QVERIFY(pausedFiles);
        QVERIFY(pausedFiles->isVisible());
        QCOMPARE(pausedFiles->count(), 1);
        QCOMPARE(pausedFiles->itemData(0).toString(), QStringLiteral("libraries/a/b/1/b-1.jar"));
        auto *local = dialog->findChild<QPushButton *>("recoverLocalFile");
        auto *other = dialog->findChild<QPushButton *>("recoverOtherSource");
        QVERIFY(local && local->isVisible());
        QVERIFY(other && other->isVisible());
        QCOMPARE(installButton->text(), QStringLiteral("重试安装"));
        QVERIFY(QFileInfo::exists(installRoot + "/versions/1.20.1/1.20.1.jar"));
        QVERIFY(!QFileInfo::exists(installRoot + "/libraries/a/b/1/b-1.jar"));
    }

    // 锁定来源缺少版本描述时，预览指出原因并提供「仅为版本描述改用其他来源」；
    // 点击后才向另一来源请求，且预览说明这次换源只影响该元数据。
    void lockedPreviewOffersMetadataRecovery()
    {
        SourcePreferenceStore().save(DownloadSourceMode::OfficialOnly);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QFile manifestFile(fixturePath(QStringLiteral("version_manifest_v2.json")));
        QVERIFY(manifestFile.open(QIODevice::ReadOnly));
        const auto manifestBody = manifestFile.readAll();
        QUrl versionUrl;
        const auto versions = QJsonDocument::fromJson(manifestBody).object()
                                  .value(QStringLiteral("versions")).toArray();
        for (const auto &entry : versions) {
            const auto object = entry.toObject();
            if (object.value(QStringLiteral("id")).toString() != QStringLiteral("1.20.1")) continue;
            versionUrl = QUrl(object.value(QStringLiteral("url")).toString());
            break;
        }
        QVERIFY(versionUrl.isValid());
        const auto mirrorVersion = sourceUrl(versionUrl, DownloadSource::BmclApi).toString();
        QByteArray versionBody;
        {
            QFile file(fixturePath(QStringLiteral("1.20.1.json")));
            QVERIFY(file.open(QIODevice::ReadOnly));
            versionBody = file.readAll();
        }
        auto requested = std::make_shared<RequestLog>();
        const CatalogFetch fetch = [requested, manifestBody, versionUrl, mirrorVersion,
                                    versionBody](const QUrl &url, QByteArray *body,
                                                 QString *error) {
            requested->record(url);
            if (url.path().endsWith(QStringLiteral("version_manifest_v2.json"))) {
                *body = manifestBody;
                return true;
            }
            if (url.toString() == mirrorVersion) {
                *body = versionBody;
                return true;
            }
            if (url == versionUrl) {
                *error = QStringLiteral("模拟官方源超时");
                return false;
            }
            *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
            return false;
        };

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{temp.filePath("cache")}, {}});
        QTest::mouseClick(home.findChild<QPushButton *>("browseVersions"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = dialog->findChild<QTreeWidget *>("versionTree");
        QVERIFY(tree);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        auto *item = versionItem(*tree, QStringLiteral("1.20.1"));
        QVERIFY(item);
        tree->setCurrentItem(item);
        auto *recover = dialog->findChild<QPushButton *>("retryPreviewMetadata");
        QVERIFY(recover);
        QTRY_VERIFY_WITH_TIMEOUT(recover->isVisible(), 5000);
        QVERIFY(!requested->contains(mirrorVersion));
        auto *details = dialog->findChild<QPlainTextEdit *>("previewDetails");
        QVERIFY(details);
        QTest::mouseClick(recover, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(
            details->toPlainText().contains(QStringLiteral("仅为该元数据临时换源")), 5000);
        QCOMPARE(requested->count(mirrorVersion), 1);
    }

    // 首页的下载源选择会保存并在重启后沿用；锁定官方源时版本清单失败也不静默
    // 改问 BMCLAPI，改回自动后才允许镜像补齐。
    void sourceSelectionPersistsAndCapsCatalogRequests()
    {
        SourcePreferenceStore().save(DownloadSourceMode::Auto);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto officialManifest = QStringLiteral(
            "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json");
        const auto mirrorManifest = sourceUrl(QUrl(officialManifest),
                                              DownloadSource::BmclApi).toString();
        auto requested = std::make_shared<RequestLog>();
        const auto manifest = [=] {
            QFile file(fixturePath(QStringLiteral("version_manifest_v2.json")));
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        }();
        CatalogFetch fetch = [requested, officialManifest, mirrorManifest, manifest](
                                 const QUrl &url, QByteArray *body, QString *error) {
            requested->record(url);
            if (url.toString() == mirrorManifest) {
                *body = manifest;
                return true;
            }
            *error = QStringLiteral("模拟官方源超时：%1").arg(url.toString());
            return false;
        };

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{temp.filePath("cache")}, {}});
        auto *combo = home.findChild<QComboBox *>("sourceMode");
        QVERIFY(combo);
        QCOMPARE(combo->count(), 3);
        QVERIFY(combo->findData(int(DownloadSourceMode::Auto)) >= 0);
        QVERIFY(combo->findData(int(DownloadSourceMode::OfficialOnly)) >= 0);
        QVERIFY(combo->findData(int(DownloadSourceMode::BmclApiOnly)) >= 0);
        combo->setCurrentIndex(combo->findData(int(DownloadSourceMode::OfficialOnly)));
        QVERIFY(label(home, "hint")->text().contains(QStringLiteral("仅官方源")));

        // 重启后恢复同一选择。
        Home restored;
        auto *restoredCombo = restored.findChild<QComboBox *>("sourceMode");
        QVERIFY(restoredCombo);
        QCOMPARE(restoredCombo->currentData().toInt(), int(DownloadSourceMode::OfficialOnly));

        // 锁定官方源：只请求官方地址，失败时界面可重试，不向镜像发请求。
        QTest::mouseClick(home.findChild<QPushButton *>("browseVersions"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *status = dialog->findChild<QLabel *>("catalogStatus");
        QVERIFY(status);
        QTRY_VERIFY_WITH_TIMEOUT(status->text().contains(QStringLiteral("无法")), 5000);
        QVERIFY(requested->contains(officialManifest));
        QVERIFY(!requested->contains(mirrorManifest));
        dialog->close();

        // 改回自动：首选官方源失败后允许同一地址改用 BMCLAPI 补齐清单。
        combo->setCurrentIndex(combo->findData(int(DownloadSourceMode::Auto)));
        Home automatic;
        automatic.show();
        automatic.setCatalogSetup({fetch, CatalogCache{temp.filePath("cache2")}, {}});
        QTest::mouseClick(automatic.findChild<QPushButton *>("browseVersions"), Qt::LeftButton);
        auto *autoDialog = automatic.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(autoDialog);
        auto *tree = autoDialog->findChild<QTreeWidget *>("versionTree");
        QVERIFY(tree);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        QVERIFY(requested->contains(mirrorManifest));
    }

    // 下载界面显示实际短缺来源：首选 BMCLAPI 时由官方源补齐，界面同时标明
    // 首选来源、实际来源与换源文件，安装仍得到可启动实例。
    void installShowsActualAndSwitchedDownloadSources()
    {
        Sample sample;
        sample.complete();
        QTemporaryDir managed;
        QVERIFY(managed.isValid());
        const auto installRoot = managed.filePath("managed");
        const auto cacheRoot = managed.filePath("catalog");

        const QByteArray clientBytes = "client";
        const QByteArray libraryBytes = "lib";
        const QByteArray assetBytes = "asset";
        const auto sha = [](const QByteArray &bytes) {
            return QString::fromLatin1(
                QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
        };
        const auto clientSha = sha(clientBytes);
        const auto librarySha = sha(libraryBytes);
        const auto assetSha = sha(assetBytes);
        const auto assetDirectory = assetSha.left(2);
        const auto indexBody = QJsonDocument(QJsonObject{{"objects", QJsonObject{
            {"sound/test.ogg",
             QJsonObject{{"hash", assetSha}, {"size", assetBytes.size()}}}}}}).toJson();
        const auto indexSha = sha(indexBody);

        const auto clientUrl = QStringLiteral(
            "https://piston-data.mojang.com/v1/objects/c/client.jar");
        const auto libraryUrl =
            QStringLiteral("https://libraries.minecraft.net/a/b/1/b-1.jar");
        const auto indexUrl =
            QStringLiteral("https://piston-meta.mojang.com/v1/packages/i/5.json");
        const auto versionUrl =
            QStringLiteral("https://piston-meta.mojang.com/v1/packages/v/1.20.1.json");
        const auto assetUrl = QStringLiteral("https://resources.download.minecraft.net/%1/%2")
                                  .arg(assetDirectory, assetSha);
        const auto manifestUrl = QStringLiteral(
            "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json");

        const auto versionBody = QJsonDocument(QJsonObject{
            {"id", "1.20.1"},
            {"type", "release"},
            {"mainClass", "net.minecraft.client.main.Main"},
            {"javaVersion", QJsonObject{{"majorVersion", 17}}},
            {"arguments", QJsonObject{{"game", QJsonArray{}}, {"jvm", QJsonArray{}}}},
            {"downloads", QJsonObject{{"client", QJsonObject{
                {"url", clientUrl}, {"sha1", clientSha}, {"size", clientBytes.size()}}}}},
            {"libraries", QJsonArray{QJsonObject{
                {"name", "a:b:1"},
                {"downloads", QJsonObject{{"artifact", QJsonObject{
                    {"path", "a/b/1/b-1.jar"}, {"url", libraryUrl},
                    {"sha1", librarySha}, {"size", libraryBytes.size()}}}}}}}},
            {"assetIndex", QJsonObject{{"id", "5"}, {"url", indexUrl},
                                       {"sha1", indexSha}, {"size", indexBody.size()}}}}).toJson();
        const auto manifestBody = QJsonDocument(QJsonObject{
            {"latest", QJsonObject{{"release", "1.20.1"}, {"snapshot", "1.20.1"}}},
            {"versions", QJsonArray{QJsonObject{
                {"id", "1.20.1"}, {"type", "release"}, {"url", versionUrl},
                {"sha1", sha(versionBody)}}}}}).toJson();

        // 只有官方源响应：首选 BMCLAPI 的每个地址都返回 404，触发逐文件换源。
        QHash<QString, QByteArray> bodies{
            {manifestUrl, manifestBody},
            {versionUrl, versionBody},
            {indexUrl, indexBody},
            {clientUrl, clientBytes},
            {libraryUrl, libraryBytes},
            {assetUrl, assetBytes}};
        const CatalogFetch fetch = [bodies](const QUrl &url, QByteArray *body, QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
        const DownloadFetch download = [bodies](const QUrl &url, const DownloadResume &resume,
                                                DownloadResponse *response, QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            const auto content = bodies.value(url.toString());
            const auto offset = resume.offset;
            response->body = offset > 0 ? content.mid(offset) : content;
            response->partial = offset > 0;
            response->totalSize = content.size();
            return true;
        };

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{cacheRoot}, {}});
        home.setInstallSetup({fetch, download, DownloadSource::BmclApi, installRoot,
                              managed.filePath("java"), sample.java + "/bin/java"});
        auto *install = home.findChild<QPushButton *>("install-game");
        QVERIFY(install);
        QTest::mouseClick(install, Qt::LeftButton);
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
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible() && installButton->isEnabled(), 5000);

        answerModal(&home, [](QWidget *modal) {
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                if (auto *yes = box->button(QMessageBox::Yes)) yes->click();
            }
        });
        QTest::mouseClick(installButton, Qt::LeftButton);

        auto *installStatus = dialog->findChild<QLabel *>("installStatus");
        QVERIFY(installStatus);
        QTRY_VERIFY_WITH_TIMEOUT(installStatus->text().contains(QStringLiteral("已安装")), 10000);
        const auto status = installStatus->text();
        // 同时显示首选来源、实际来源和换源文件，而不是只显示配置里的来源。
        QVERIFY2(status.contains(QStringLiteral("首选 BMCLAPI")), qPrintable(status));
        QVERIFY2(status.contains(QStringLiteral("官方源")), qPrintable(status));
        QVERIFY2(status.contains(QStringLiteral("换源")), qPrintable(status));
        QVERIFY2(status.contains(QStringLiteral("→官方源")), qPrintable(status));
        QTRY_COMPARE_WITH_TIMEOUT(field(home, "游戏目录")->text(),
                                  QDir::toNativeSeparators(installRoot + "/versions/1.20.1"),
                                  5000);
        QTRY_VERIFY_WITH_TIMEOUT(home.findChild<QPushButton *>("launch")->isEnabled(), 8000);
    }

    // 版本浏览器列出 Quilt 的可用构建：预览列出 Quilt Loader、依赖与将下载项，
    // 单独说明 QSL 是前置库；确认清单写明 Quilt，取消不写入文件。
    void installEntryPreviewsQuiltAndCancelKeepsFiles()
    {
        InstallEntrySource source;
        source.addQuilt(QStringLiteral("0.24.0"));
        const CatalogFetch fetch = [bodies = source.bodies](const QUrl &url, QByteArray *body,
                                                            QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{source.managed.filePath("cache")}, {}});
        home.setInstallSetup({fetch,
                              [](const QUrl &, const DownloadResume &, DownloadResponse *, QString *error) {
                                  *error = QStringLiteral("取消确认时不应下载");
                                  return false;
                              },
                              DownloadSource::Official, source.installRoot,
                              source.managed.filePath("java"), sampleJava(source.managed)});
        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = dialog->findChild<QTreeWidget *>("versionTree");
        QVERIFY(tree);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        auto *item = versionItem(*tree, QStringLiteral("1.20.1"));
        QVERIFY(item);
        tree->setCurrentItem(item);

        auto *loaderChoice = dialog->findChild<QComboBox *>("loaderChoice");
        auto *loaderStatus = dialog->findChild<QLabel *>("loaderStatus");
        auto *details = dialog->findChild<QPlainTextEdit *>("previewDetails");
        auto *installButton = dialog->findChild<QPushButton *>("installVersion");
        QVERIFY(loaderChoice);
        QVERIFY(loaderStatus);
        QVERIFY(details);
        QVERIFY(installButton);
        QTRY_VERIFY_WITH_TIMEOUT(loaderChoice->count() > 1, 5000);
        int quiltIndex = -1;
        for (int index = 0; index < loaderChoice->count(); ++index) {
            if (loaderChoice->itemText(index).contains(QStringLiteral("Quilt Loader 0.24.0"))) {
                quiltIndex = index;
                break;
            }
        }
        QVERIFY2(quiltIndex > 0, qPrintable(loaderChoice->currentText()));
        loaderChoice->setCurrentIndex(quiltIndex);
        QTRY_VERIFY_WITH_TIMEOUT(
            details->toPlainText().contains(QStringLiteral("Quilt Loader 0.24.0")), 5000);
        QVERIFY(details->toPlainText().contains(QStringLiteral("Quilt 标准库（QSL）")));
        QVERIFY(details->toPlainText().contains(QStringLiteral("Quilt Loader：")));
        QVERIFY(details->toPlainText().contains(QStringLiteral("Quilt 依赖库：")));
        // 同一列表里 Fabric 没有可取响应时仍可选择 Quilt，并显示 Fabric 的原因。
        QVERIFY(loaderStatus->text().contains(QStringLiteral("Quilt Loader")));
        QVERIFY(loaderStatus->text().contains(QStringLiteral("Fabric Loader")));
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible(), 5000);
        QVERIFY(installButton->isEnabled());

        QString confirmation;
        answerModal(&home, [&confirmation](QWidget *modal) {
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                confirmation = box->text();
                if (auto *no = box->button(QMessageBox::No)) no->click();
            }
        });
        QTest::mouseClick(installButton, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!confirmation.isEmpty(), 3000);
        QVERIFY2(confirmation.contains(QStringLiteral("Quilt Loader 0.24.0")),
                 qPrintable(confirmation));
        QVERIFY(confirmation.contains(QStringLiteral("Quilt 标准库（QSL）")));
        auto *installStatus = dialog->findChild<QLabel *>("installStatus");
        QVERIFY(installStatus);
        QTRY_VERIFY_WITH_TIMEOUT(
            installStatus->text().contains(QStringLiteral("已取消安装")), 3000);
        QVERIFY(!QFileInfo::exists(source.installRoot + "/versions"));
    }

    // 没有适用发行版或加载器配置不可用时：保留玩家当前选择并说明原因；
    // 原版仍可安装；预览出错时禁用安装，不把原版成功当成 Quilt 成功。
    void installEntryExplainsUnavailableQuiltAndKeepsSelection()
    {
        InstallEntrySource empty;
        const CatalogFetch emptyFetch = [bodies = empty.bodies](const QUrl &url, QByteArray *body,
                                                                QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({emptyFetch, CatalogCache{empty.managed.filePath("cache")}, {}});
        home.setInstallSetup({emptyFetch,
                              [](const QUrl &, const DownloadResume &, DownloadResponse *, QString *error) {
                                  *error = QStringLiteral("取消确认时不应下载");
                                  return false;
                              },
                              DownloadSource::Official, empty.installRoot,
                              empty.managed.filePath("java"), sampleJava(empty.managed)});
        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = dialog->findChild<QTreeWidget *>("versionTree");
        QVERIFY(tree);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        auto *item = versionItem(*tree, QStringLiteral("1.20.1"));
        QVERIFY(item);
        tree->setCurrentItem(item);
        auto *loaderChoice = dialog->findChild<QComboBox *>("loaderChoice");
        auto *loaderStatus = dialog->findChild<QLabel *>("loaderStatus");
        auto *installButton = dialog->findChild<QPushButton *>("installVersion");
        QVERIFY(loaderChoice);
        QVERIFY(loaderStatus);
        QVERIFY(installButton);
        QTRY_VERIFY_WITH_TIMEOUT(
            loaderStatus->text().contains(QStringLiteral("Quilt Loader"))
                && loaderStatus->text().contains(QStringLiteral("没有适用于 Minecraft 1.20.1")),
            5000);
        QVERIFY(loaderStatus->text().contains(QStringLiteral("Fabric Loader")));
        QCOMPARE(loaderChoice->count(), 1);
        QVERIFY(tree->currentItem() == item);
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible(), 5000);
        QVERIFY(installButton->isEnabled());
        dialog->close();
        QTRY_VERIFY_WITH_TIMEOUT(home.findChild<CatalogDialog *>() == nullptr, 3000);

        // 有发行版但安装配置取不到：预览说明原因，保留已选的 Quilt 构建并禁用安装。
        InstallEntrySource partial;
        partial.addQuilt(QStringLiteral("0.24.0"), false);
        const CatalogFetch partialFetch =
            [bodies = partial.bodies](const QUrl &url, QByteArray *body, QString *error) {
                if (!bodies.contains(url.toString())) {
                    *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                    return false;
                }
                *body = bodies.value(url.toString());
                return true;
            };
        home.setCatalogSetup({partialFetch, CatalogCache{partial.managed.filePath("cache2")}, {}});
        home.setInstallSetup({partialFetch,
                              [](const QUrl &, const DownloadResume &, DownloadResponse *, QString *error) {
                                  *error = QStringLiteral("取消确认时不应下载");
                                  return false;
                              },
                              DownloadSource::Official, partial.installRoot,
                              partial.managed.filePath("java"), sampleJava(partial.managed)});
        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *second = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(second);
        auto *secondTree = second->findChild<QTreeWidget *>("versionTree");
        QVERIFY(secondTree);
        QTRY_VERIFY_WITH_TIMEOUT(secondTree->topLevelItemCount() > 0, 5000);
        auto *secondItem = versionItem(*secondTree, QStringLiteral("1.20.1"));
        QVERIFY(secondItem);
        secondTree->setCurrentItem(secondItem);
        auto *secondChoice = second->findChild<QComboBox *>("loaderChoice");
        auto *secondUnknown = second->findChild<QLabel *>("previewUnknown");
        auto *secondButton = second->findChild<QPushButton *>("installVersion");
        QVERIFY(secondChoice);
        QVERIFY(secondUnknown);
        QVERIFY(secondButton);
        QTRY_VERIFY_WITH_TIMEOUT(secondChoice->count() > 1, 5000);
        int quiltIndex = -1;
        for (int index = 0; index < secondChoice->count(); ++index) {
            if (secondChoice->itemText(index).contains(QStringLiteral("Quilt Loader 0.24.0"))) {
                quiltIndex = index;
                break;
            }
        }
        QVERIFY2(quiltIndex > 0, qPrintable(secondChoice->currentText()));
        secondChoice->setCurrentIndex(quiltIndex);
        QTRY_VERIFY_WITH_TIMEOUT(
            secondUnknown->text().contains(QStringLiteral("加载器不可用"))
                && secondUnknown->text().contains(QStringLiteral("Quilt Loader 0.24.0")),
            5000);
        QVERIFY(secondChoice->currentText().contains(QStringLiteral("Quilt Loader 0.24.0")));
        QVERIFY(!secondButton->isVisible());
        QVERIFY(!QFileInfo::exists(partial.installRoot + "/versions"));
    }

    // 版本浏览器列出 LiteLoader 的可用历史构建：预览说明 launchwrapper、Java 8、
    // 依赖库与模组前置库边界；确认清单写明 LiteLoader，取消不写入文件。
    void installEntryPreviewsLiteLoaderAndCancelKeepsFiles()
    {
        InstallEntrySource source;
        source.addLiteLoader();
        const CatalogFetch fetch = [bodies = source.bodies](const QUrl &url, QByteArray *body,
                                                            QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{source.managed.filePath("cache")}, {}});
        home.setInstallSetup({fetch,
                              [](const QUrl &, const DownloadResume &, DownloadResponse *, QString *error) {
                                  *error = QStringLiteral("取消确认时不应下载");
                                  return false;
                              },
                              DownloadSource::Official, source.installRoot,
                              source.managed.filePath("java"), sampleJava(source.managed)});
        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = dialog->findChild<QTreeWidget *>("versionTree");
        QVERIFY(tree);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        auto *item = versionItem(*tree, QStringLiteral("1.12.2"));
        QVERIFY(item);
        tree->setCurrentItem(item);

        auto *loaderChoice = dialog->findChild<QComboBox *>("loaderChoice");
        auto *loaderStatus = dialog->findChild<QLabel *>("loaderStatus");
        auto *details = dialog->findChild<QPlainTextEdit *>("previewDetails");
        auto *installButton = dialog->findChild<QPushButton *>("installVersion");
        QVERIFY(loaderChoice);
        QVERIFY(loaderStatus);
        QVERIFY(details);
        QVERIFY(installButton);
        QTRY_VERIFY_WITH_TIMEOUT(loaderChoice->count() > 1, 5000);
        int liteIndex = -1;
        for (int index = 0; index < loaderChoice->count(); ++index) {
            if (loaderChoice->itemText(index).contains(QStringLiteral("LiteLoader 1.12.2-SNAPSHOT"))) {
                liteIndex = index;
                break;
            }
        }
        QVERIFY2(liteIndex > 0, qPrintable(loaderChoice->currentText()));
        loaderChoice->setCurrentIndex(liteIndex);
        QTRY_VERIFY_WITH_TIMEOUT(
            details->toPlainText().contains(QStringLiteral("LiteLoader 1.12.2-SNAPSHOT")), 5000);
        QVERIFY(details->toPlainText().contains(QStringLiteral("LiteLoader 加载器：")));
        QVERIFY(details->toPlainText().contains(QStringLiteral("LiteLoader 依赖库：")));
        QVERIFY(details->toPlainText().contains(QStringLiteral("LiteLoader 模组（.litemod）")));
        QVERIFY(details->toPlainText().contains(QStringLiteral("launchwrapper")));
        QVERIFY(details->toPlainText().contains(QStringLiteral("Java 8")));
        QVERIFY(loaderStatus->text().contains(QStringLiteral("LiteLoader")));
        QVERIFY(loaderStatus->text().contains(QStringLiteral("1 个可用构建")));
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible(), 5000);
        QVERIFY(installButton->isEnabled());

        QString confirmation;
        answerModal(&home, [&confirmation](QWidget *modal) {
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                confirmation = box->text();
                if (auto *no = box->button(QMessageBox::No)) no->click();
            }
        });
        QTest::mouseClick(installButton, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!confirmation.isEmpty(), 3000);
        QVERIFY2(confirmation.contains(QStringLiteral("LiteLoader 1.12.2-SNAPSHOT")),
                 qPrintable(confirmation));
        QVERIFY(confirmation.contains(QStringLiteral("LiteLoader 模组（.litemod）")));
        auto *installStatus = dialog->findChild<QLabel *>("installStatus");
        QVERIFY(installStatus);
        QTRY_VERIFY_WITH_TIMEOUT(installStatus->text().contains(QStringLiteral("已取消安装")), 3000);
        QVERIFY(!QFileInfo::exists(source.installRoot + "/versions"));
    }

    // 1.20.1 没有 LiteLoader 发行版：保留游戏版本选择并说明原因，原版仍可安装。
    void installEntryExplainsLiteLoaderHasNoModernRelease()
    {
        InstallEntrySource source;
        source.addLiteLoader();
        const CatalogFetch fetch = [bodies = source.bodies](const QUrl &url, QByteArray *body,
                                                            QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{source.managed.filePath("cache")}, {}});
        home.setInstallSetup({fetch,
                              [](const QUrl &, const DownloadResume &, DownloadResponse *, QString *error) {
                                  *error = QStringLiteral("取消确认时不应下载");
                                  return false;
                              },
                              DownloadSource::Official, source.installRoot,
                              source.managed.filePath("java"), sampleJava(source.managed)});
        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = dialog->findChild<QTreeWidget *>("versionTree");
        QVERIFY(tree);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        auto *item = versionItem(*tree, QStringLiteral("1.20.1"));
        QVERIFY(item);
        tree->setCurrentItem(item);
        auto *loaderChoice = dialog->findChild<QComboBox *>("loaderChoice");
        auto *loaderStatus = dialog->findChild<QLabel *>("loaderStatus");
        auto *installButton = dialog->findChild<QPushButton *>("installVersion");
        QVERIFY(loaderChoice);
        QVERIFY(loaderStatus);
        QVERIFY(installButton);
        QTRY_VERIFY_WITH_TIMEOUT(
            loaderStatus->text().contains(QStringLiteral("LiteLoader"))
                && loaderStatus->text().contains(QStringLiteral("没有适用于 Minecraft 1.20.1")),
            5000);
        QCOMPARE(loaderChoice->count(), 1);
        QVERIFY(tree->currentItem() == item);
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible(), 5000);
        QVERIFY(installButton->isEnabled());
    }


    // 版本浏览器列出 Legacy Fabric 的可用构建：预览列出加载器、Legacy 映射、
    // LWJGL 2 兼容库与将写入的层描述，单独说明 Legacy Fabric API 是前置库；
    // 确认清单写明 Legacy Fabric，取消不写入文件。
    void installEntryPreviewsLegacyFabricAndCancelKeepsFiles()
    {
        InstallEntrySource source;
        source.addLegacyVanillaVersion();
        source.addLegacyFabric(QStringLiteral("0.20.1"));
        const CatalogFetch fetch = [bodies = source.bodies](const QUrl &url, QByteArray *body,
                                                            QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{source.managed.filePath("cache")}, {}});
        home.setInstallSetup({fetch,
                              [](const QUrl &, const DownloadResume &, DownloadResponse *, QString *error) {
                                  *error = QStringLiteral("取消确认时不应下载");
                                  return false;
                              },
                              DownloadSource::Official, source.installRoot,
                              source.managed.filePath("java"), sampleJava(source.managed)});
        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = dialog->findChild<QTreeWidget *>("versionTree");
        QVERIFY(tree);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        auto *item = versionItem(*tree, QStringLiteral("1.12.2"));
        QVERIFY(item);
        tree->setCurrentItem(item);

        auto *loaderChoice = dialog->findChild<QComboBox *>("loaderChoice");
        auto *loaderStatus = dialog->findChild<QLabel *>("loaderStatus");
        auto *details = dialog->findChild<QPlainTextEdit *>("previewDetails");
        auto *installButton = dialog->findChild<QPushButton *>("installVersion");
        QVERIFY(loaderChoice);
        QVERIFY(loaderStatus);
        QVERIFY(details);
        QVERIFY(installButton);
        QTRY_VERIFY_WITH_TIMEOUT(loaderChoice->count() > 1, 5000);
        int legacyIndex = -1;
        for (int index = 0; index < loaderChoice->count(); ++index) {
            if (loaderChoice->itemText(index).contains(QStringLiteral("Legacy Fabric 0.20.1"))) {
                legacyIndex = index;
                break;
            }
        }
        QVERIFY2(legacyIndex > 0, qPrintable(loaderChoice->currentText()));
        loaderChoice->setCurrentIndex(legacyIndex);
        QTRY_VERIFY_WITH_TIMEOUT(
            details->toPlainText().contains(QStringLiteral("Legacy Fabric 0.20.1")), 5000);
        QVERIFY(details->toPlainText().contains(QStringLiteral("Legacy Fabric API")));
        QVERIFY(details->toPlainText().contains(QStringLiteral("Legacy Fabric Loader：")));
        QVERIFY(details->toPlainText().contains(QStringLiteral("Legacy Fabric 依赖库：")));
        QVERIFY(details->toPlainText().contains(QStringLiteral("旧版启动参数")));
        QVERIFY(details->toPlainText().contains(QStringLiteral("net.legacyfabric:intermediary")));
        // 同一列表里 Fabric/Quilt 没有适用发行版时仍可选择 Legacy Fabric，并显示原因。
        QVERIFY(loaderStatus->text().contains(QStringLiteral("Legacy Fabric")));
        QVERIFY(loaderStatus->text().contains(QStringLiteral("Fabric Loader")));
        QVERIFY(loaderStatus->text().contains(QStringLiteral("Quilt Loader")));
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible(), 5000);
        QVERIFY(installButton->isEnabled());

        QString confirmation;
        answerModal(&home, [&confirmation](QWidget *modal) {
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                confirmation = box->text();
                if (auto *no = box->button(QMessageBox::No)) no->click();
            }
        });
        QTest::mouseClick(installButton, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!confirmation.isEmpty(), 3000);
        QVERIFY2(confirmation.contains(QStringLiteral("Legacy Fabric 0.20.1")),
                 qPrintable(confirmation));
        QVERIFY(confirmation.contains(QStringLiteral("Legacy Fabric API")));
        QVERIFY(confirmation.contains(QStringLiteral("Legacy Fabric 依赖库与版本配置")));
        auto *installStatus = dialog->findChild<QLabel *>("installStatus");
        QVERIFY(installStatus);
        QTRY_VERIFY_WITH_TIMEOUT(
            installStatus->text().contains(QStringLiteral("已取消安装")), 3000);
        QVERIFY(!QFileInfo::exists(source.installRoot + "/versions"));
    }

    // 没有适用发行版或加载器配置不可用时：保留玩家当前选择并说明原因；
    // 原版仍可安装；预览出错时禁用安装，不把原版成功当成 Legacy Fabric 成功。
    void installEntryExplainsUnavailableLegacyFabricAndKeepsSelection()
    {
        InstallEntrySource empty;
        empty.addLegacyVanillaVersion();
        const CatalogFetch emptyFetch = [bodies = empty.bodies](const QUrl &url, QByteArray *body,
                                                                QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({emptyFetch, CatalogCache{empty.managed.filePath("cache")}, {}});
        home.setInstallSetup({emptyFetch,
                              [](const QUrl &, const DownloadResume &, DownloadResponse *, QString *error) {
                                  *error = QStringLiteral("取消确认时不应下载");
                                  return false;
                              },
                              DownloadSource::Official, empty.installRoot,
                              empty.managed.filePath("java"), sampleJava(empty.managed)});
        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = dialog->findChild<QTreeWidget *>("versionTree");
        QVERIFY(tree);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        auto *item = versionItem(*tree, QStringLiteral("1.12.2"));
        QVERIFY(item);
        tree->setCurrentItem(item);
        auto *loaderChoice = dialog->findChild<QComboBox *>("loaderChoice");
        auto *loaderStatus = dialog->findChild<QLabel *>("loaderStatus");
        auto *installButton = dialog->findChild<QPushButton *>("installVersion");
        QVERIFY(loaderChoice);
        QVERIFY(loaderStatus);
        QVERIFY(installButton);
        QTRY_VERIFY_WITH_TIMEOUT(
            loaderStatus->text().contains(QStringLiteral("Legacy Fabric"))
                && loaderStatus->text().contains(QStringLiteral("没有适用于 Minecraft 1.12.2")),
            5000);
        QCOMPARE(loaderChoice->count(), 1);
        QVERIFY(tree->currentItem() == item);
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible(), 5000);
        QVERIFY(installButton->isEnabled());
        dialog->close();
        QTRY_VERIFY_WITH_TIMEOUT(home.findChild<CatalogDialog *>() == nullptr, 3000);

        // 有发行版但安装配置取不到：预览说明原因，保留已选的 Legacy Fabric 构建并禁用安装。
        InstallEntrySource partial;
        partial.addLegacyVanillaVersion();
        partial.addLegacyFabric(QStringLiteral("0.20.1"), false);
        const CatalogFetch partialFetch =
            [bodies = partial.bodies](const QUrl &url, QByteArray *body, QString *error) {
                if (!bodies.contains(url.toString())) {
                    *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                    return false;
                }
                *body = bodies.value(url.toString());
                return true;
            };
        home.setCatalogSetup({partialFetch, CatalogCache{partial.managed.filePath("cache2")}, {}});
        home.setInstallSetup({partialFetch,
                              [](const QUrl &, const DownloadResume &, DownloadResponse *, QString *error) {
                                  *error = QStringLiteral("取消确认时不应下载");
                                  return false;
                              },
                              DownloadSource::Official, partial.installRoot,
                              partial.managed.filePath("java"), sampleJava(partial.managed)});
        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *second = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(second);
        auto *secondTree = second->findChild<QTreeWidget *>("versionTree");
        QVERIFY(secondTree);
        QTRY_VERIFY_WITH_TIMEOUT(secondTree->topLevelItemCount() > 0, 5000);
        auto *secondItem = versionItem(*secondTree, QStringLiteral("1.12.2"));
        QVERIFY(secondItem);
        secondTree->setCurrentItem(secondItem);
        auto *secondChoice = second->findChild<QComboBox *>("loaderChoice");
        auto *secondUnknown = second->findChild<QLabel *>("previewUnknown");
        auto *secondButton = second->findChild<QPushButton *>("installVersion");
        QVERIFY(secondChoice);
        QVERIFY(secondUnknown);
        QVERIFY(secondButton);
        QTRY_VERIFY_WITH_TIMEOUT(secondChoice->count() > 1, 5000);
        int legacyIndex = -1;
        for (int index = 0; index < secondChoice->count(); ++index) {
            if (secondChoice->itemText(index).contains(QStringLiteral("Legacy Fabric 0.20.1"))) {
                legacyIndex = index;
                break;
            }
        }
        QVERIFY2(legacyIndex > 0, qPrintable(secondChoice->currentText()));
        secondChoice->setCurrentIndex(legacyIndex);
        QTRY_VERIFY_WITH_TIMEOUT(
            secondUnknown->text().contains(QStringLiteral("加载器不可用"))
                && secondUnknown->text().contains(QStringLiteral("Legacy Fabric 0.20.1")),
            5000);
        QVERIFY(secondChoice->currentText().contains(QStringLiteral("Legacy Fabric 0.20.1")));
        QVERIFY(!secondButton->isVisible());
        QVERIFY(!QFileInfo::exists(partial.installRoot + "/versions"));
    }

    // 界面加载器选择器列出 NeoForge 并允许选择：预览标出实际构建与版本配置，
    // 确认清单写明 NeoForge，取消不写入任何文件。
    void installEntryPreviewsNeoForgeAndCancelKeepsFiles()
    {
        InstallEntrySource source;
        source.addNeoForge(QStringLiteral("47.1.106"));
        const CatalogFetch fetch = [bodies = source.bodies](const QUrl &url, QByteArray *body,
                                                            QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{source.managed.filePath("cache")}, {}});
        home.setInstallSetup({fetch,
                              [](const QUrl &, const DownloadResume &, DownloadResponse *,
                                 QString *error) {
                                  *error = QStringLiteral("取消确认时不应下载");
                                  return false;
                              },
                              DownloadSource::Official, source.installRoot,
                              source.managed.filePath("java"), sampleJava(source.managed)});
        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = dialog->findChild<QTreeWidget *>("versionTree");
        QVERIFY(tree);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        auto *item = versionItem(*tree, QStringLiteral("1.20.1"));
        QVERIFY(item);
        tree->setCurrentItem(item);

        auto *loaderChoice = dialog->findChild<QComboBox *>("loaderChoice");
        auto *loaderStatus = dialog->findChild<QLabel *>("loaderStatus");
        auto *details = dialog->findChild<QPlainTextEdit *>("previewDetails");
        auto *installButton = dialog->findChild<QPushButton *>("installVersion");
        QVERIFY(loaderChoice);
        QVERIFY(loaderStatus);
        QVERIFY(details);
        QVERIFY(installButton);
        QTRY_VERIFY_WITH_TIMEOUT(loaderChoice->count() > 1, 5000);
        int neoIndex = -1;
        for (int index = 0; index < loaderChoice->count(); ++index) {
            if (loaderChoice->itemText(index).contains(QStringLiteral("NeoForge 47.1.106"))) {
                neoIndex = index;
                break;
            }
        }
        QVERIFY2(neoIndex > 0, qPrintable(loaderChoice->currentText()));
        QVERIFY2(loaderChoice->itemText(neoIndex).contains(QStringLiteral("推荐")),
                 qPrintable(loaderChoice->itemText(neoIndex)));
        loaderChoice->setCurrentIndex(neoIndex);
        QTRY_VERIFY_WITH_TIMEOUT(
            details->toPlainText().contains(QStringLiteral("NeoForge 47.1.106")), 5000);
        QVERIFY(details->toPlainText().contains(QStringLiteral("1.20.1-forge-47.1.106")));
        QVERIFY(details->toPlainText().contains(QStringLiteral("不随 NeoForge 安装")));
        QVERIFY(details->toPlainText().contains(QStringLiteral("NeoForge 安装器")));
        QVERIFY(loaderStatus->text().contains(QStringLiteral("NeoForge")));
        QVERIFY(loaderStatus->text().contains(QStringLiteral("最新稳定版 47.1.106")));
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible(), 5000);
        QVERIFY(installButton->isEnabled());

        QString confirmation;
        answerModal(&home, [&confirmation](QWidget *modal) {
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                confirmation = box->text();
                if (auto *no = box->button(QMessageBox::No)) no->click();
            }
        });
        QTest::mouseClick(installButton, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!confirmation.isEmpty(), 3000);
        QVERIFY2(confirmation.contains(
                     QStringLiteral("模组加载器：NeoForge 47.1.106（1.20.1-forge-47.1.106）")),
                 qPrintable(confirmation));
        QVERIFY(confirmation.contains(QStringLiteral("不随 NeoForge 安装")));
        QVERIFY(confirmation.contains(QStringLiteral("NeoForge 依赖库与版本配置")));
        auto *installStatus = dialog->findChild<QLabel *>("installStatus");
        QVERIFY(installStatus);
        QTRY_VERIFY_WITH_TIMEOUT(
            installStatus->text().contains(QStringLiteral("已取消安装")), 3000);
        QVERIFY(!QFileInfo::exists(source.installRoot + "/versions"));
    }

    // NeoForge 元数据里没有与所选游戏版本配对的发行版时：保留当前选择并说明原因，
    // 不退回只装原版再当成 NeoForge 成功。
    void installEntryExplainsUnavailableNeoForgeAndKeepsSelection()
    {
        InstallEntrySource source;
        // 官方元数据只有 1.21.1 的 21.1.209，没有 1.20.1 可配对的 47.1.x。
        source.bodies.insert(
            QStringLiteral("https://maven.neoforged.net/releases/net/neoforged/forge/"
                           "maven-metadata.xml"),
            QByteArray("<metadata><versioning><versions><version>21.1.209</version>"
                       "</versions></versioning></metadata>"));
        const CatalogFetch fetch = [bodies = source.bodies](const QUrl &url, QByteArray *body,
                                                            QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{source.managed.filePath("cache")}, {}});
        home.setInstallSetup({fetch,
                              [](const QUrl &, const DownloadResume &, DownloadResponse *,
                                 QString *error) {
                                  *error = QStringLiteral("不应下载");
                                  return false;
                              },
                              DownloadSource::Official, source.installRoot,
                              source.managed.filePath("java"), sampleJava(source.managed)});
        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = dialog->findChild<QTreeWidget *>("versionTree");
        QVERIFY(tree);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        auto *item = versionItem(*tree, QStringLiteral("1.20.1"));
        QVERIFY(item);
        tree->setCurrentItem(item);
        auto *loaderChoice = dialog->findChild<QComboBox *>("loaderChoice");
        auto *loaderStatus = dialog->findChild<QLabel *>("loaderStatus");
        auto *installButton = dialog->findChild<QPushButton *>("installVersion");
        QVERIFY(loaderChoice);
        QVERIFY(loaderStatus);
        QVERIFY(installButton);
        QTRY_VERIFY_WITH_TIMEOUT(
            loaderStatus->text().contains(QStringLiteral("NeoForge"))
                && loaderStatus->text().contains(QStringLiteral("没有适用于 Minecraft 1.20.1")),
            5000);
        // 其他加载器也没有可用发行版时仍可只装原版，不把原版成功当成 NeoForge 成功。
        QCOMPARE(loaderChoice->count(), 1);
        QVERIFY(tree->currentItem() == item);
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible(), 5000);
        QVERIFY(installButton->isEnabled());
    }

    void addingModsFromHomepagePreviewsAndInstallsDependencies()
    {
        Sample sample;
        sample.complete();
        const auto fabricVersion = addFabricLayer(sample);
        InstanceStore store;
        const auto created = store.create(
            {fabricVersion, QStringLiteral("模组实例"), sample.java + "/bin/java"});
        QVERIFY(created.isValid());
        const auto gameBefore = treeSizes(sample.game);

        const auto apiJar = testFabricApiJar();
        const auto appleJar = testAppleSkinJar();
        const auto applePath = sample.temp.filePath("AppleSkin.jar");
        sample.put(applePath, appleJar);
        ModTestSource source;
        source.response = testModrinthResponse(apiJar);
        source.downloadBody = apiJar;

        Home home;
        home.setModDependencySetup(source.setup(sample.temp.filePath("modcache")));
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        auto *addMods = home.findChild<QPushButton *>("add-mods");
        QVERIFY(addMods);
        QTRY_VERIFY_WITH_TIMEOUT(addMods->isEnabled(), 5000);

        // 首页「添加模组」打开真实预览/确认窗口：选择 AppleSkin，预览显示 Fabric API 待下载，
        // 点击确认后只写实例 mods 目录；来源游戏目录保持不变。
        driveModDialog(applePath, true, &home);
        QTest::mouseClick(addMods, Qt::LeftButton);

        QVERIFY2(label(home, "hint")->text().contains(QStringLiteral("已向实例")),
                 qPrintable(label(home, "hint")->text()));
        QVERIFY2(label(home, "hint")->text().contains(QStringLiteral("fabric-api-0.92.13+1.20.1.jar")),
                 qPrintable(label(home, "hint")->text()));
        QCOMPARE(modReadFile(created.modsDirectory() + "/AppleSkin.jar"), appleJar);
        QCOMPARE(modReadFile(created.modsDirectory() + "/fabric-api-0.92.13+1.20.1.jar"), apiJar);
        QCOMPARE(QDir(created.modsDirectory()).entryList(QDir::Files | QDir::Hidden).size(), 2);
        QCOMPARE(source.downloads, 1);
        QVERIFY(source.apiRequests >= 1);
        QVERIFY(treeSizes(sample.game) == gameBefore);
    }

    void cancelingOrConflictingModsFromHomepageKeepsOriginals()
    {
        Sample sample;
        sample.complete();
        const auto fabricVersion = addFabricLayer(sample);
        InstanceStore store;
        const auto created = store.create(
            {fabricVersion, QStringLiteral("模组实例"), sample.java + "/bin/java"});
        QVERIFY(created.isValid());
        // 已有同名但内容不同的文件：预览必须指出冲突并禁用确认，取消后旧文件保持原样。
        sample.put(created.modsDirectory() + "/AppleSkin.jar", QByteArrayLiteral("旧模组内容"));
        const auto oldBytes = modReadFile(created.modsDirectory() + "/AppleSkin.jar");
        const auto appleJar = testAppleSkinJar();
        const auto applePath = sample.temp.filePath("AppleSkin.jar");
        sample.put(applePath, appleJar);
        ModTestSource source;
        source.response = testModrinthResponse(testFabricApiJar());
        source.downloadBody = testFabricApiJar();

        Home home;
        home.setModDependencySetup(source.setup(sample.temp.filePath("modcache")));
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        auto *addMods = home.findChild<QPushButton *>("add-mods");
        QVERIFY(addMods);
        QTRY_VERIFY_WITH_TIMEOUT(addMods->isEnabled(), 5000);

        driveModDialog(applePath, true, &home);
        QTest::mouseClick(addMods, Qt::LeftButton);

        // 冲突时确认按钮不可用，驱动函数会取消窗口；不写任何文件，旧文件不变。
        QVERIFY2(label(home, "hint")->text().contains(QStringLiteral("已取消添加模组")),
                 qPrintable(label(home, "hint")->text()));
        QCOMPARE(modReadFile(created.modsDirectory() + "/AppleSkin.jar"), oldBytes);
        QCOMPARE(QDir(created.modsDirectory()).entryList(QDir::Files | QDir::Hidden).size(), 1);
        QCOMPARE(source.downloads, 0);
    }

    void optifineStandaloneGuidanceAndManualPackageContinuation()
    {
        QTemporaryDir managed;
        QVERIFY(managed.isValid());
        const auto installRoot = managed.filePath("managed");
        const auto cacheRoot = managed.filePath("catalog");
        const QByteArray clientBytes = "client";
        const QByteArray libraryBytes = "lib";
        const QByteArray assetBytes = "asset";
        const auto sha = [](const QByteArray &bytes) {
            return QString::fromLatin1(
                QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
        };
        const auto clientSha = sha(clientBytes);
        const auto librarySha = sha(libraryBytes);
        const auto assetSha = sha(assetBytes);
        const auto assetDirectory = assetSha.left(2);
        const auto indexBody = QJsonDocument(QJsonObject{{"objects", QJsonObject{
            {"sound/test.ogg",
             QJsonObject{{"hash", assetSha}, {"size", assetBytes.size()}}}}}}).toJson();
        const auto indexSha = sha(indexBody);
        const auto clientUrl = QStringLiteral(
            "https://piston-data.mojang.com/v1/objects/c/client.jar");
        const auto libraryUrl =
            QStringLiteral("https://libraries.minecraft.net/a/b/1/b-1.jar");
        const auto indexUrl =
            QStringLiteral("https://piston-meta.mojang.com/v1/packages/i/5.json");
        const auto versionUrl =
            QStringLiteral("https://piston-meta.mojang.com/v1/packages/v/1.20.1.json");
        const auto assetUrl = QStringLiteral("https://resources.download.minecraft.net/%1/%2")
                                  .arg(assetDirectory, assetSha);
        const auto manifestUrl = QStringLiteral(
            "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json");
        const auto versionBody = QJsonDocument(QJsonObject{
            {"id", "1.20.1"},
            {"type", "release"},
            {"mainClass", "net.minecraft.client.main.Main"},
            {"javaVersion", QJsonObject{{"majorVersion", 17}}},
            {"arguments", QJsonObject{{"game", QJsonArray{}}, {"jvm", QJsonArray{}}}},
            {"downloads", QJsonObject{{"client", QJsonObject{
                {"url", clientUrl}, {"sha1", clientSha}, {"size", clientBytes.size()}}}}},
            {"libraries", QJsonArray{QJsonObject{
                {"name", "a:b:1"},
                {"downloads", QJsonObject{{"artifact", QJsonObject{
                    {"path", "a/b/1/b-1.jar"}, {"url", libraryUrl},
                    {"sha1", librarySha}, {"size", libraryBytes.size()}}}}}}}},
            {"assetIndex", QJsonObject{{"id", "5"}, {"url", indexUrl},
                                       {"sha1", indexSha}, {"size", indexBody.size()}}}}).toJson();
        const auto manifestBody = QJsonDocument(QJsonObject{
            {"latest", QJsonObject{{"release", "1.20.1"}, {"snapshot", "1.20.1"}}},
            {"versions", QJsonArray{QJsonObject{
                {"id", "1.20.1"}, {"type", "release"}, {"url", versionUrl},
                {"sha1", sha(versionBody)}}}}}).toJson();
        QFile downloadsFile(optifineFixturePath("downloads.html"));
        QVERIFY(downloadsFile.open(QIODevice::ReadOnly));
        const QByteArray downloadsHtml = downloadsFile.readAll();
        QHash<QString, QByteArray> bodies{
            {manifestUrl, manifestBody},
            {versionUrl, versionBody},
            {indexUrl, indexBody},
            {QStringLiteral("https://optifine.net/downloads"), downloadsHtml}};
        const CatalogFetch fetch = [bodies](const QUrl &url, QByteArray *body, QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{cacheRoot}, {}});
        home.setInstallSetup({fetch,
                              [](const QUrl &, const DownloadResume &, DownloadResponse *,
                                 QString *error) {
                                  *error = QStringLiteral("未选择本地安装包时不应下载");
                                  return false;
                              },
                              DownloadSource::Official, installRoot,
                              managed.filePath("java"), sampleJava(managed)});
        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = dialog->findChild<QTreeWidget *>("versionTree");
        QVERIFY(tree);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        auto *item = versionItem(*tree, QStringLiteral("1.20.1"));
        QVERIFY(item);
        tree->setCurrentItem(item);

        auto *optifineChoice = dialog->findChild<QComboBox *>("optifineChoice");
        auto *optifineStatus = dialog->findChild<QLabel *>("optifineStatus");
        auto *optifinePackage = dialog->findChild<QLineEdit *>("optifinePackage");
        auto *installButton = dialog->findChild<QPushButton *>("installVersion");
        auto *installStatus = dialog->findChild<QLabel *>("installStatus");
        QVERIFY(optifineChoice);
        QVERIFY(optifineStatus);
        QVERIFY(optifinePackage);
        QVERIFY(installButton);
        QVERIFY(installStatus);
        QTRY_VERIFY_WITH_TIMEOUT(optifineChoice->count() > 1, 5000);
        int i6Index = -1;
        for (int index = 0; index < optifineChoice->count(); ++index) {
            if (optifineChoice->itemText(index).contains(QStringLiteral("HD U I6"))) {
                i6Index = index;
                break;
            }
        }
        QVERIFY2(i6Index > 0, qPrintable(optifineChoice->currentText()));
        optifineChoice->setCurrentIndex(i6Index);
        QTRY_VERIFY_WITH_TIMEOUT(
            optifineStatus->text().contains(QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar")), 5000);
        QVERIFY(optifineStatus->text().contains(QStringLiteral("官方下载页")));
        QVERIFY(optifineStatus->text().contains(QStringLiteral("独立安装")));
        QVERIFY(optifinePackage->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible() && installButton->isEnabled(), 5000);

        // 还没选择本地安装包：点击安装只给出官网指引，保留选择，不写任何文件。
        QTest::mouseClick(installButton, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(
            installStatus->text().contains(QStringLiteral("未登记允许自动获取 OptiFine 安装包")), 3000);
        QVERIFY(installStatus->text().contains(QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar")));
        QVERIFY(installStatus->text().contains(QStringLiteral("官方下载页")));
        QVERIFY(!QFileInfo::exists(installRoot + "/versions"));
        QCOMPARE(optifineChoice->currentIndex(), i6Index);

        // 错误文件：不存在、损坏、选错构建都在写入前拦下并说明原因。
        optifinePackage->setText(managed.filePath("missing.jar"));
        QTRY_VERIFY_WITH_TIMEOUT(
            optifineStatus->text().contains(QStringLiteral("找不到所选 OptiFine 安装包")), 3000);
        QVERIFY(!installButton->isEnabled());
        const auto corrupt = managed.filePath("corrupt.jar");
        {
            QFile file(corrupt);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("not a jar");
        }
        optifinePackage->setText(corrupt);
        QTRY_VERIFY_WITH_TIMEOUT(
            optifineStatus->text().contains(QStringLiteral("无法使用所选安装包")), 3000);
        QVERIFY(!installButton->isEnabled());
        optifinePackage->setText(optifineFixturePath("OptiFine_1.20.1_HD_U_I5.synthetic.jar"));
        QTRY_VERIFY_WITH_TIMEOUT(
            optifineStatus->text().contains(QStringLiteral("HD_U_I5"))
                && optifineStatus->text().contains(QStringLiteral("不匹配"))
                && optifineStatus->text().contains(QStringLiteral("HD_U_I6")),
            3000);
        QVERIFY(!installButton->isEnabled());
        QVERIFY(!QFileInfo::exists(installRoot + "/versions"));

        // 选对本地包：核对通过并允许安装；确认清单里出现游戏、OptiFine、方式与安装包。
        optifinePackage->setText(optifineFixturePath("OptiFine_1.20.1_HD_U_I6.synthetic.jar"));
        QTRY_VERIFY_WITH_TIMEOUT(
            optifineStatus->text().contains(QStringLiteral("已核对本地安装包")), 3000);
        QVERIFY(optifineStatus->text().contains(QStringLiteral("SHA1")));
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible() && installButton->isEnabled(), 5000);
        QString confirmation;
        QTimer::singleShot(100, [&confirmation] {
            for (auto *widget : QApplication::topLevelWidgets()) {
                if (auto *box = qobject_cast<QMessageBox *>(widget)) {
                    confirmation = box->text();
                    if (auto *no = box->button(QMessageBox::No)) no->click();
                }
            }
        });
        QTest::mouseClick(installButton, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!confirmation.isEmpty(), 3000);
        QVERIFY2(confirmation.contains(QStringLiteral("OptiFine HD U I6")),
                 qPrintable(confirmation));
        QVERIFY(confirmation.contains(QStringLiteral("独立安装")));
        QVERIFY(confirmation.contains(QStringLiteral("OptiFine 安装包")));
        QVERIFY(confirmation.contains(QStringLiteral("OptiFine 核对依据")));
        QTRY_VERIFY_WITH_TIMEOUT(
            installStatus->text().contains(QStringLiteral("已取消安装")), 3000);
        QVERIFY(!QFileInfo::exists(installRoot + "/versions"));
        dialog->close();
        QTRY_VERIFY_WITH_TIMEOUT(home.findChild<CatalogDialog *>() == nullptr, 3000);
    }

    void optifineForgeConflictBlocksAndReselectUpdatesPreview()
    {
        QTemporaryDir managed;
        QVERIFY(managed.isValid());
        const auto installRoot = managed.filePath("managed");
        const auto cacheRoot = managed.filePath("catalog");
        QFile downloadsFile(optifineFixturePath("downloads.html"));
        QVERIFY(downloadsFile.open(QIODevice::ReadOnly));
        const QByteArray downloadsHtml = downloadsFile.readAll();
        const auto sha = [](const QByteArray &bytes) {
            return QString::fromLatin1(
                QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
        };
        const auto clientSha = sha("client");
        const auto librarySha = sha("lib");
        const auto assetSha = sha("asset");
        const auto indexBody = QJsonDocument(QJsonObject{{"objects", QJsonObject{
            {"sound/test.ogg",
             QJsonObject{{"hash", assetSha}, {"size", 5}}}}}}).toJson();
        const auto indexSha = sha(indexBody);
        const auto clientUrl =
            QStringLiteral("https://piston-data.mojang.com/v1/objects/c/client.jar");
        const auto libraryUrl = QStringLiteral("https://libraries.minecraft.net/a/b/1/b-1.jar");
        const auto indexUrl = QStringLiteral("https://piston-meta.mojang.com/v1/packages/i/5.json");
        const auto versionUrl =
            QStringLiteral("https://piston-meta.mojang.com/v1/packages/v/1.20.1.json");
        const auto manifestUrl =
            QStringLiteral("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json");
        const auto versionBody = QJsonDocument(QJsonObject{
            {"id", "1.20.1"},
            {"type", "release"},
            {"mainClass", "net.minecraft.client.main.Main"},
            {"javaVersion", QJsonObject{{"majorVersion", 17}}},
            {"arguments", QJsonObject{{"game", QJsonArray{}}, {"jvm", QJsonArray{}}}},
            {"downloads", QJsonObject{{"client", QJsonObject{
                {"url", clientUrl}, {"sha1", clientSha}, {"size", 6}}}}},
            {"libraries", QJsonArray{QJsonObject{
                {"name", "a:b:1"},
                {"downloads", QJsonObject{{"artifact", QJsonObject{
                    {"path", "a/b/1/b-1.jar"}, {"url", libraryUrl},
                    {"sha1", librarySha}, {"size", 3}}}}}}}},
            {"assetIndex", QJsonObject{{"id", "5"}, {"url", indexUrl},
                                       {"sha1", indexSha}, {"size", indexBody.size()}}}}).toJson();
        const auto manifestBody = QJsonDocument(QJsonObject{
            {"latest", QJsonObject{{"release", "1.20.1"}, {"snapshot", "1.20.1"}}},
            {"versions", QJsonArray{QJsonObject{
                {"id", "1.20.1"}, {"type", "release"}, {"url", versionUrl},
                {"sha1", sha(versionBody)}}}}}).toJson();
        QHash<QString, QByteArray> bodies{
            {manifestUrl, manifestBody},
            {versionUrl, versionBody},
            {indexUrl, indexBody},
            {QStringLiteral("https://optifine.net/downloads"), downloadsHtml},
            {QStringLiteral("https://maven.minecraftforge.net/net/minecraftforge/forge/"
                            "maven-metadata.xml"),
             forgeFixture("maven-metadata-optifine.xml")},
            {QStringLiteral("https://files.minecraftforge.net/net/minecraftforge/forge/"
                            "promotions_slim.json"),
             forgeFixture("promotions_slim.json")},
        };
        for (const auto &maven : {QStringLiteral("1.20.1-47.2.18"),
                                  QStringLiteral("1.20.1-47.4.32")}) {
            bodies.insert(QStringLiteral("https://maven.minecraftforge.net/net/minecraftforge/"
                                         "forge/%1/forge-%1-installer.jar.sha1")
                              .arg(maven),
                          sha(QByteArrayLiteral("installer ") + maven.toLatin1()).toLatin1() + '\n');
        }
        const CatalogFetch fetch = [bodies](const QUrl &url, QByteArray *body, QString *error) {
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{cacheRoot}, {}});
        home.setInstallSetup({fetch,
                              [](const QUrl &, const DownloadResume &, DownloadResponse *,
                                 QString *error) {
                                  *error = QStringLiteral("未选择本地安装包时不应下载");
                                  return false;
                              },
                              DownloadSource::Official, installRoot,
                              managed.filePath("java"), sampleJava(managed)});
        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = dialog->findChild<QTreeWidget *>("versionTree");
        QVERIFY(tree);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        auto *item = versionItem(*tree, QStringLiteral("1.20.1"));
        QVERIFY(item);
        tree->setCurrentItem(item);

        auto *loaderChoice = dialog->findChild<QComboBox *>("loaderChoice");
        auto *optifineChoice = dialog->findChild<QComboBox *>("optifineChoice");
        auto *optifineStatus = dialog->findChild<QLabel *>("optifineStatus");
        auto *installButton = dialog->findChild<QPushButton *>("installVersion");
        auto *details = dialog->findChild<QPlainTextEdit *>("previewDetails");
        QVERIFY(loaderChoice);
        QVERIFY(optifineChoice);
        QVERIFY(optifineStatus);
        QVERIFY(installButton);
        QVERIFY(details);
        QTRY_VERIFY_WITH_TIMEOUT(loaderChoice->count() > 1, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(optifineChoice->count() > 1, 5000);
        auto loaderIndex = [loaderChoice](const QString &text) {
            for (int index = 0; index < loaderChoice->count(); ++index)
                if (loaderChoice->itemText(index).contains(text)) return index;
            return -1;
        };
        auto optifineIndex = [optifineChoice](const QString &text) {
            for (int index = 0; index < optifineChoice->count(); ++index)
                if (optifineChoice->itemText(index).contains(text)) return index;
            return -1;
        };
        const int forge47218 = loaderIndex(QStringLiteral("Forge 47.2.18"));
        QVERIFY2(forge47218 > 0, qPrintable(loaderChoice->currentText()));
        loaderChoice->setCurrentIndex(forge47218);
        QTRY_VERIFY_WITH_TIMEOUT(
            details->toPlainText().contains(QStringLiteral("Forge 47.2.18")), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(installButton->isVisible(), 5000);

        // 依据不足：Forge 47.2.18 + OptiFine I5（官方只为 I5 标注 Forge 47.0.35）。
        // 写入前拦截，展示原因与有依据的替代；不把它冒充成已知冲突或兼容。
        const int i5 = optifineIndex(QStringLiteral("HD U I5"));
        QVERIFY(i5 > 0);
        optifineChoice->setCurrentIndex(i5);
        QTRY_VERIFY_WITH_TIMEOUT(
            optifineStatus->text().contains(QStringLiteral("依据不足"))
                && optifineStatus->text().contains(QStringLiteral("抗锯齿"))
                && optifineStatus->text().contains(QStringLiteral("Forge 47.2.18 + OptiFine HD U I6"))
                && optifineStatus->text().contains(QStringLiteral("Forge 47.0.35 + OptiFine HD U I5")),
            5000);
        QVERIFY(optifineChoice->currentText().contains(QStringLiteral("依据不足")));
        QVERIFY(details->toPlainText().contains(QStringLiteral("依据不足")));
        QVERIFY(installButton->isVisible());
        QVERIFY(!installButton->isEnabled());
        QVERIFY(!QFileInfo::exists(installRoot + "/versions"));

        // 改选 OptiFine I6：预览更新为官方标注的精确配套，安装按钮可用。
        const int i6 = optifineIndex(QStringLiteral("HD U I6"));
        QVERIFY(i6 > 0);
        optifineChoice->setCurrentIndex(i6);
        QTRY_VERIFY_WITH_TIMEOUT(
            optifineStatus->text().contains(QStringLiteral("官方标注的精确配套组合"))
                && details->toPlainText().contains(QStringLiteral("Forge 47.2.18 + OptiFine HD_U_I6"))
                && details->toPlainText().contains(QStringLiteral("方式：Forge 47.2.18")),
            5000);
        QVERIFY(optifineChoice->currentText().contains(QStringLiteral("兼容")));
        QVERIFY(installButton->isEnabled());
        QVERIFY(optifineStatus->text().contains(QStringLiteral("官方下载页")));
        QVERIFY(optifineStatus->text().contains(QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar")));

        // 改选官方推荐 Forge 47.4.32：没有发布方兼容依据，说明不确定项并拦截。
        const int forge47432 = loaderIndex(QStringLiteral("Forge 47.4.32"));
        QVERIFY(forge47432 > 0);
        loaderChoice->setCurrentIndex(forge47432);
        QTRY_VERIFY_WITH_TIMEOUT(
            optifineStatus->text().contains(QStringLiteral("依据不足"))
                && optifineStatus->text().contains(QStringLiteral("47.2.18"))
                && details->toPlainText().contains(QStringLiteral("依据不足")),
            5000);
        QVERIFY(optifineChoice->currentText().contains(QStringLiteral("依据不足")));
        QVERIFY(!installButton->isEnabled());

        // 改回原版（不添加加载器）：I6 变为独立安装，预览同步更新。
        loaderChoice->setCurrentIndex(0);
        QTRY_VERIFY_WITH_TIMEOUT(
            optifineStatus->text().contains(QStringLiteral("独立安装"))
                && details->toPlainText().contains(QStringLiteral("方式：独立安装"))
                && installButton->isEnabled(),
            5000);
        QVERIFY(optifineChoice->currentText().contains(QStringLiteral("兼容")));
        QVERIFY(!QFileInfo::exists(installRoot + "/versions"));
        dialog->close();
        QTRY_VERIFY_WITH_TIMEOUT(home.findChild<CatalogDialog *>() == nullptr, 3000);
    }

    // 首页加载器选择器列出 Forge：预览与确认说明 Java、安装器和经典 zlib 要求；
    // 确认一次后启动器自动运行安装器、检查并建立 Forge 实例，原版文件仍保留。
    void installEntryInstallsForgeThroughHome()
    {
        QTemporaryDir managed;
        const auto installRoot = managed.filePath("managed");
        const auto cacheRoot = managed.filePath("catalog");
        InstallEntrySource source;
        source.addForge();
        const QByteArray forgeLibrary = QByteArrayLiteral("t29 forge fmlloader jar");
        const QString forgeProfileId = QStringLiteral("1.20.1-forge-47.4.32");
        const QString forgeLibraryPath = QStringLiteral(
            "net/minecraftforge/fmlloader/1.20.1-47.4.32/fmlloader-1.20.1-47.4.32.jar");
        const auto put = [](const QString &path, const QByteArray &bytes) {
            QDir().mkpath(QFileInfo(path).absolutePath());
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
                qFatal("测试文件写入失败");
        };
        QString installerJava;
        QString installerStaging;
        int installerCalls = 0;
        const auto installer = [&](const QString &javaExecutable, const QString &,
                                   const QString &staging, const QStringList &extraArguments,
                                   const std::function<void(const QString &)> &phase)
            -> ForgeInstallerRun {
            installerCalls += 1;
            installerJava = javaExecutable;
            installerStaging = staging;
            if (phase) phase(QStringLiteral("正在运行官方安装器…"));
            const QJsonObject artifact{
                {"path", forgeLibraryPath},
                {"sha1", QString::fromLatin1(
                             QCryptographicHash::hash(forgeLibrary, QCryptographicHash::Sha1)
                                 .toHex())},
                {"size", forgeLibrary.size()},
                {"url", QStringLiteral("https://maven.minecraftforge.net/") + forgeLibraryPath}};
            const QJsonObject profile{
                {"id", forgeProfileId},
                {"inheritsFrom", QStringLiteral("1.20.1")},
                {"type", QStringLiteral("release")},
                {"mainClass", QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher")},
                {"arguments",
                 QJsonObject{{"game", QJsonArray{QStringLiteral("--launchTarget"),
                                                 QStringLiteral("forgeclient")}},
                             {"jvm", QJsonArray{QStringLiteral(
                                         "-DlibraryDirectory=${library_directory}")}}}},
                {"libraries", QJsonArray{QJsonObject{
                                  {"name", QStringLiteral("net.minecraftforge:fmlloader:1.20.1-47.4.32")},
                                  {"downloads", QJsonObject{{"artifact", artifact}}}}}}};
            put(QDir(staging).filePath(QStringLiteral("libraries/") + forgeLibraryPath),
                forgeLibrary);
            put(QDir(staging).filePath(QStringLiteral("versions/") + forgeProfileId + '/'
                                       + forgeProfileId + QStringLiteral(".json")),
                QJsonDocument(profile).toJson(QJsonDocument::Indented));
            ForgeInstallerRun run;
            run.arguments = QStringList{QStringLiteral("--installClient"), staging}
                            + extraArguments;
            run.workingDirectory = staging;
            run.output = "forge installer finished";
            run.exitCode = 0;
            return run;
        };
        // 取数/下载回调在后台线程执行，按值携带夹具内容，不引用将在测试结束时销毁的 source。
        const auto sourceBodies = source.bodies;
        const auto download = [sourceBodies](const QUrl &url, const DownloadResume &resume,
                                             DownloadResponse *response, QString *error) {
            if (!sourceBodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            const auto content = sourceBodies.value(url.toString());
            response->body = resume.offset > 0 ? content.mid(resume.offset) : content;
            response->partial = resume.offset > 0;
            response->totalSize = content.size();
            return true;
        };
        const CatalogFetch fetch = [sourceBodies](const QUrl &url, QByteArray *body,
                                                  QString *error) {
            if (!sourceBodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = sourceBodies.value(url.toString());
            return true;
        };

        Home home;
        home.show();
        QVERIFY(QTest::qWaitForWindowExposed(&home));
        home.setCatalogSetup({fetch, CatalogCache{cacheRoot}, {}});
        home.setInstallSetup({fetch, download, DownloadSource::Official, installRoot,
                              managed.filePath("java"), sampleJava(managed), installer});
        QTest::mouseClick(home.findChild<QPushButton *>("install-game"), Qt::LeftButton);
        auto *dialog = home.findChild<CatalogDialog *>("catalogDialog");
        QVERIFY(dialog);
        auto *tree = versionTree(dialog);
        QVERIFY(tree);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() > 0, 5000);
        tree->setCurrentItem(versionItem(*tree, QStringLiteral("1.20.1")));
        auto *loaderChoice = dialog->findChild<QComboBox *>("loaderChoice");
        QVERIFY(loaderChoice);
        auto *details = dialog->findChild<QPlainTextEdit *>("previewDetails");
        QVERIFY(details);
        auto *loaderStatus = dialog->findChild<QLabel *>("loaderStatus");
        QVERIFY(loaderStatus);
        auto *installButton = dialog->findChild<QPushButton *>("installVersion");
        QVERIFY(installButton);
        QTRY_VERIFY_WITH_TIMEOUT(loaderChoice->count() > 1, 5000);
        int forgeIndex = -1;
        for (int index = 0; index < loaderChoice->count(); ++index) {
            if (loaderChoice->itemText(index).contains(QStringLiteral("Forge 47.4.32"))) {
                forgeIndex = index;
                break;
            }
        }
        QVERIFY2(forgeIndex > 0, qPrintable(loaderChoice->currentText()));
        loaderChoice->setCurrentIndex(forgeIndex);
        QTRY_VERIFY_WITH_TIMEOUT(details->toPlainText().contains(QStringLiteral("Forge 47.4.32")),
                                 5000);
        QVERIFY2(details->toPlainText().contains(QStringLiteral("Forge 安装器")),
                 qPrintable(details->toPlainText()));
        QVERIFY(details->toPlainText().contains(QStringLiteral("经典 zlib")));
        QVERIFY2(loaderStatus->text().contains(QStringLiteral("Forge")),
                 qPrintable(loaderStatus->text()));
        QVERIFY(loaderStatus->text().contains(QStringLiteral("Java 17")));
        QVERIFY(installButton->isVisible() && installButton->isEnabled());

        QString confirmation;
        answerModal(&home, [&confirmation](QWidget *modal) {
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                confirmation = box->text();
                if (auto *yes = box->button(QMessageBox::Yes)) yes->click();
            }
        });
        QTest::mouseClick(installButton, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!confirmation.isEmpty(), 5000);
        QVERIFY2(confirmation.contains(QStringLiteral("Forge 47.4.32")),
                 qPrintable(confirmation));
        QVERIFY(confirmation.contains(QStringLiteral("Forge 官方安装器")));
        QVERIFY(confirmation.contains(QStringLiteral("Forge 安装器")));
        auto *installStatus = dialog->findChild<QLabel *>("installStatus");
        QVERIFY(installStatus);
        QTRY_VERIFY_WITH_TIMEOUT(installStatus->text().contains(QStringLiteral("已安装")), 15000);
        QVERIFY2(installStatus->text().contains(QStringLiteral("Forge 47.4.32")),
                 qPrintable(installStatus->text()));

        // 安装器在隔离暂存目录中被调用，使用检查通过的本机 Java；产物发布到游戏根。
        QCOMPARE(installerCalls, 1);
        QCOMPARE(installerJava, sampleJava(managed));
        QVERIFY(installerStaging.startsWith(installRoot + "/.launcher/forge"));
        QVERIFY(QFileInfo::exists(installRoot + "/versions/" + forgeProfileId + '/'
                                  + forgeProfileId + QStringLiteral(".json")));
        QVERIFY(QFileInfo::exists(installRoot + "/libraries/" + forgeLibraryPath));
        QVERIFY(QFileInfo::exists(installRoot + "/versions/1.20.1/1.20.1.json"));

        // 首页自动检查新版本并准备 Forge 实例：加载器、版本与实例名称可辨认。
        QTRY_COMPARE_WITH_TIMEOUT(label(home, "badge")->text(), QStringLiteral("文件检查通过"),
                                  10000);
        QVERIFY2(label(home, "description")->text().contains(QStringLiteral("Forge 47.4.32")),
                 qPrintable(label(home, "description")->text()));
        auto *instances = combo(home, "instance");
        QVERIFY(instances);
        int forgeInstance = -1;
        for (int index = 0; index < instances->count(); ++index) {
            if (instances->itemText(index).contains(QStringLiteral("Forge 47.4.32"))) {
                forgeInstance = index;
                break;
            }
        }
        QVERIFY2(forgeInstance >= 0, qPrintable(instances->currentText()));
        QVERIFY2(instances->currentText().contains(QStringLiteral("Forge 47.4.32")),
                 qPrintable(instances->currentText()));
        QVERIFY(home.findChild<QPushButton *>("launch")->isEnabled());
    }

    void microsoftRefreshFailureKeepsMicrosoftAccountSelected()
    {
        const QString xdgBefore = qEnvironmentVariable("XDG_DATA_HOME");
        const QString homeBefore = qEnvironmentVariable("HOME");
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        qputenv("HOME", temp.path().toUtf8());
        qputenv("XDG_DATA_HOME", temp.filePath("share").toUtf8());
        const auto restoreEnv = qScopeGuard([&] {
            if (!homeBefore.isEmpty()) qputenv("HOME", homeBefore.toUtf8());
            else qunsetenv("HOME");
            if (!xdgBefore.isEmpty()) qputenv("XDG_DATA_HOME", xdgBefore.toUtf8());
            else qunsetenv("XDG_DATA_HOME");
        });

        // 保存一个离线账号与一个已持久化凭据的微软账号，并明确选中后者。
        {
            AccountStore offline;
            QString error;
            QVERIFY(offline.add(QStringLiteral("OfflineBob"), &error).isValid());
            StoredMicrosoftAccount stored;
            stored.key = QStringLiteral("msa-uuid-1");
            stored.name = QStringLiteral("Alex");
            stored.uuid = stored.key;
            stored.xuid = QStringLiteral("xuid-1");
            stored.refreshToken = QStringLiteral("fake-refresh-token-refresh-test");
            CredentialStore store;
            QVERIFY2(store.upsertAccount(stored, &error), qPrintable(error));
            const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
            QVERIFY(QDir().mkpath(appData));
            QFile selection(appData + QStringLiteral("/msa-selection.json"));
            QVERIFY(selection.open(QIODevice::WriteOnly));
            selection.write(QJsonDocument(QJsonObject{{QStringLiteral("selected"), stored.key}})
                                .toJson(QJsonDocument::Compact));
            selection.close();
        }

        MicrosoftAuthSetup setup;
        setup.config.clientId = QStringLiteral("fake-client-id-refresh-test");
        setup.enableCredentialPersistence = true;
        setup.http = [](const AuthRequest &, AuthResponse *response) {
            response->status = 401;
            response->body = "{\"error\":\"invalid_grant\"}";
            return true;
        };
        setup.browser = [](const QUrl &) { return true; };
        setup.callback = [](QString *) -> std::shared_ptr<AuthCallback> { return {}; };

        Home home;
        home.setMicrosoftAuthSetup(setup);
        home.reloadExternalSettings();  // 触发启动时的静默刷新，注入的刷新必定失败
        QTRY_VERIFY_WITH_TIMEOUT(label(home, "badge")->text().contains(
                                     QStringLiteral("微软登录未完成")), 5000);
        auto *account = combo(home, "account");
        QCOMPARE(account->currentData().toString(), QStringLiteral("msa:msa-uuid-1"));
        QVERIFY2(account->currentText().contains(QStringLiteral("需重新登录")),
                 qPrintable(account->currentText()));
        QCOMPARE(field(home, QStringLiteral("离线玩家名"))->text(),
                 QStringLiteral("Alex"));
        QVERIFY(label(home, "description")->text().contains(
                    QStringLiteral("重新登录")));
    }
};


int main(int argc, char **argv)
{
    // Keep the launcher-managed instance directory inside the sandbox's temp space.
    static QTemporaryDir userHome;
    qputenv("HOME", userHome.path().toUtf8());
    qputenv("XDG_DATA_HOME", (userHome.path() + "/share").toUtf8());
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    HomeTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_home.moc"
