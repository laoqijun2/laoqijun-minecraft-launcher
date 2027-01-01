#include "accountscontroller.h"
#include "appcontroller.h"
#include "i18n.h"
#include "instances.h"
#include "launch.h"
#include "modscontroller.h"
#include "settingscontroller.h"
#include "theme.h"

#include <QGuiApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QPalette>
#include <QProcess>
#include <QSet>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QUrlQuery>
#include <QVariantMap>
#include <QtTest>

#include <atomic>

namespace {

struct TempHome {
    QTemporaryDir dir;
    QByteArray oldHome;
    QByteArray oldXdg;
    bool hadHome = false;
    bool hadXdg = false;

    TempHome()
    {
        hadHome = qEnvironmentVariableIsSet("HOME");
        hadXdg = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        oldHome = qgetenv("HOME");
        oldXdg = qgetenv("XDG_DATA_HOME");
        qputenv("HOME", dir.path().toUtf8());
        qputenv("XDG_DATA_HOME", (dir.path() + "/share").toUtf8());
    }
    ~TempHome()
    {
        if (hadHome) qputenv("HOME", oldHome); else qunsetenv("HOME");
        if (hadXdg) qputenv("XDG_DATA_HOME", oldXdg); else qunsetenv("XDG_DATA_HOME");
    }
};

bool writeFile(const QString &path, const QByteArray &bytes, bool executable = false)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    if (file.write(bytes) != bytes.size()) return false;
    file.close();
    if (executable)
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                        | QFileDevice::ExeOwner);
    return true;
}

void respondJson(AuthResponse *response, int status, const QJsonObject &object)
{
    response->status = status;
    response->body = QJsonDocument(object).toJson(QJsonDocument::Compact);
}

class FakeCallback : public AuthCallback {
public:
    QUrl uri = QUrl("http://127.0.0.1:38251/callback");
    QUrl redirect;
    QUrl redirectUri() const override { return uri; }
    AuthCallbackResult wait() override
    {
        AuthCallbackResult result;
        result.redirect = redirect;
        return result;
    }
    void cancel() override {}
};

// 页面测试用的最小微软登录替身：只覆盖浏览器/设备码/网络失败三条路径。
class FakeMicrosoft {
public:
    MicrosoftAppConfig config;
    QString callbackUri = "http://127.0.0.1:38251/callback";
    QString verificationUri = "https://www.microsoft.com/link";
    QByteArray microsoftToken = "fake-microsoft-token";
    QByteArray minecraftToken = "fake-minecraft-token";
    QString profileName = "Alex";
    QString profileId = "0123456789abcdef0123456789abcdef";
    bool networkFailure = false;
    bool listenerUnavailable = false;
    int deviceTokenDelayMs = 0;
    std::shared_ptr<FakeCallback> callback;

    FakeMicrosoft() { config.clientId = "fake-client-id"; }

    MicrosoftAuthSetup setup()
    {
        MicrosoftAuthSetup result;
        result.config = config;
        result.http = [this](const AuthRequest &request, AuthResponse *response) {
            if (networkFailure) {
                response->error = "模拟网络不可达";
                return false;
            }
            return answer(request, response);
        };
        result.browser = [this](const QUrl &url) {
            if (callback && url.path().endsWith("/authorize")) {
                const QUrlQuery query(url);
                callback->redirect =
                    QUrl(callbackUri + "?code=fake-authorization-code&state="
                         + query.queryItemValue("state", QUrl::FullyDecoded));
            }
            return true;
        };
        result.callback = [this](QString *) -> std::shared_ptr<AuthCallback> {
            if (listenerUnavailable) return {};
            callback = std::make_shared<FakeCallback>();
            callback->uri = QUrl(callbackUri);
            return callback;
        };
        return result;
    }

private:
    bool answer(const AuthRequest &request, AuthResponse *response)
    {
        const auto host = request.url.host();
        const auto path = request.url.path();
        if (path.endsWith("/devicecode")) {
            respondJson(response, 200,
                        QJsonObject{{"device_code", "fake-device-code"},
                                    {"user_code", "FAKE-CODE"},
                                    {"verification_uri", verificationUri},
                                    {"expires_in", 30}, {"interval", 0}});
            return true;
        }
        if (path.endsWith("/oauth2/v2.0/token")) {
            if (deviceTokenDelayMs > 0 && request.body.contains("device_code"))
                QThread::msleep(deviceTokenDelayMs);
            respondJson(response, 200,
                        QJsonObject{{"access_token", QString::fromLatin1(microsoftToken)},
                                    {"refresh_token", "fake-refresh-token"}});
            return true;
        }
        if (host == "user.auth.xboxlive.com" || host == "xsts.auth.xboxlive.com") {
            respondJson(response, 200,
                        QJsonObject{{"Token", "fake-xsts-token"},
                                    {"DisplayClaims",
                                     QJsonObject{{"xui", QJsonArray{QJsonObject{
                                         {"uhs", "fake-uhs"}, {"xid", "fake-xuid"}}}}}}});
            return true;
        }
        if (path.endsWith("/authentication/login_with_xbox")) {
            respondJson(response, 200,
                        QJsonObject{{"access_token", QString::fromLatin1(minecraftToken)}});
            return true;
        }
        if (path.endsWith("/entitlements/mcstore")) {
            respondJson(response, 200,
                        QJsonObject{{"items", QJsonArray{QJsonObject{{"name", "game_minecraft"}}}}});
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

// 页面在真实窗口（Loader + visible Window）里加载：与外壳一致，Repeater/布局/焦点等行为可测。
QObject *openPage(QQmlApplicationEngine &engine, const QString &source, const QString &pageName)
{
    const QByteArray qml = "import QtQuick\nimport org.kde.kirigami as Kirigami\nKirigami.ApplicationWindow { visible: true; width: 960; height: 720; Loader { anchors.fill: parent; source: '"
        + source.toUtf8() + "' } }";
    // 让引擎持有根窗口，测试结束后先销毁窗口，再销毁 Kirigami 单例。
    engine.loadData(qml, QUrl("qrc:/qmlpages_wrapper.qml"));
    if (engine.rootObjects().isEmpty()) return nullptr;
    QObject *window = engine.rootObjects().constFirst();
    QCoreApplication::processEvents();
    QObject *page = window->findChild<QObject *>(pageName);
    if (!page) qWarning("page %s not found in window", qPrintable(pageName));
    return page;
}

class FakeNav : public QObject {
    Q_OBJECT
public:
    QString lastPage;
    Q_INVOKABLE void navigate(const QString &page)
    {
        lastPage = page;
        emit navigated(page);
    }
signals:
    void navigated(const QString &page);
};

// 预览描述测试用的最小 PackController 替身：只提供 PackImportPane 绑定需要的字段。
class FakePackPreviewController : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantMap preview READ preview CONSTANT)
    Q_PROPERTY(QVariantList entries READ entries CONSTANT)
    Q_PROPERTY(bool busy READ busy CONSTANT)
    Q_PROPERTY(double progress READ progress CONSTANT)
    Q_PROPERTY(QString error READ error CONSTANT)
    Q_PROPERTY(QString status READ status CONSTANT)
public:
    explicit FakePackPreviewController(const QVariantMap &preview, QObject *parent = nullptr)
        : QObject(parent), m_preview(preview) {}

    QVariantMap preview() const { return m_preview; }
    QVariantList entries() const { return {}; }
    bool busy() const { return false; }
    double progress() const { return -1; }
    QString error() const { return {}; }
    QString status() const { return {}; }

    Q_INVOKABLE void reset() {}
    Q_INVOKABLE bool inspectSource(const QString &) { return false; }
    Q_INVOKABLE bool importPack(const QString &, const QString &, const QString &) { return false; }
    Q_INVOKABLE void cancel() {}
    Q_INVOKABLE void replaceFile(int, const QString &) {}
    Q_INVOKABLE void setSelected(int, bool) {}

signals:
    void previewChanged();
    void busyChanged();
    void imported(const QString &id);

private:
    QVariantMap m_preview;
};

// 用 QQC2 的 click() 槽触发按钮：既发出 clicked 信号，也完成单选/复选的 checked 切换。
bool click(QObject *object)
{
    return object && QMetaObject::invokeMethod(object, "click");
}

void clickCheck(QObject *object, bool checked)
{
    if (!object) return;
    if (object->property("checked").toBool() != checked)
        QMetaObject::invokeMethod(object, "click");
}

// Repeater 委托的 QObject 父链不在页面对象树里（Qt 6.12）：同时遍历可视子项 childItems()。
void collectDeep(QObject *object, QList<QObject *> &out, QSet<QObject *> &seen)
{
    if (!object || seen.contains(object)) return;
    seen.insert(object);
    out << object;
    // 先走可视子项：Repeater 的委托可能同时留下不在窗口里的孤儿副本（QObject 子树），
    // 测试应命中真正显示在窗口中的那一份。
    if (auto *item = qobject_cast<QQuickItem *>(object)) {
        for (QQuickItem *child : item->childItems()) collectDeep(child, out, seen);
    }
    for (QObject *child : object->children()) collectDeep(child, out, seen);
}

QList<QObject *> deepObjects(QObject *root)
{
    QList<QObject *> out;
    QSet<QObject *> seen;
    collectDeep(root, out, seen);
    return out;
}

// 优先返回真正挂在窗口里的对象：Repeater 可能留下不在窗口里的孤儿副本。
bool isAttached(QObject *object)
{
    auto *item = qobject_cast<QQuickItem *>(object);
    return !item || item->window() != nullptr;
}

QObject *findDeep(QObject *root, const QString &name)
{
    QObject *fallback = nullptr;
    for (auto *object : deepObjects(root)) {
        if (object->objectName() != name) continue;
        if (isAttached(object)) return object;
        if (!fallback) fallback = object;
    }
    return fallback;
}

QList<QObject *> findAllDeep(QObject *root, const QString &name)
{
    QList<QObject *> attached;
    QList<QObject *> all;
    for (auto *object : deepObjects(root)) {
        if (object->objectName() != name) continue;
        all << object;
        if (isAttached(object)) attached << object;
    }
    return attached.isEmpty() ? all : attached;
}

QString textOf(QObject *root, const char *name)
{
    QObject *label = findDeep(root, name);
    return label ? label->property("text").toString() : QString("<missing ") + name + ">";
}

bool visibleOf(QObject *root, const char *name)
{
    QObject *item = findDeep(root, name);
    return item && item->property("visible").toBool();
}

bool hasChildWithPrefix(QObject *root, const QString &prefix)
{
    for (auto *child : deepObjects(root)) {
        if (child->objectName().startsWith(prefix) && isAttached(child)) return true;
    }
    return false;
}

QStringList allTexts(QObject *root)
{
    QStringList texts;
    for (auto *child : deepObjects(root)) {
        const QVariant text = child->property("text");
        if (text.isValid() && text.typeId() == QMetaType::QString)
            texts << text.toString();
    }
    return texts;
}

// ---- ModsPage 测试用的最小 JAR 与实例夹具 ----
void put16(QByteArray &out, quint16 value)
{
    for (int index = 0; index < 2; ++index) out.append(char((value >> (8 * index)) & 0xff));
}
void put32(QByteArray &out, quint32 value)
{
    for (int index = 0; index < 4; ++index) out.append(char((value >> (8 * index)) & 0xff));
}
QByteArray buildJar(const QByteArray &metadata)
{
    const QByteArray name = "fabric.mod.json";
    QByteArray bodies;
    QByteArray directory;
    put32(bodies, 0x04034b50);
    put16(bodies, 20); put16(bodies, 0); put16(bodies, 0); put16(bodies, 0);
    put16(bodies, 0); put32(bodies, 0);
    put32(bodies, quint32(metadata.size())); put32(bodies, quint32(metadata.size()));
    put16(bodies, quint16(name.size())); put16(bodies, 0);
    bodies += name;
    bodies += metadata;
    put32(directory, 0x02014b50);
    put16(directory, 20); put16(directory, 20); put16(directory, 0); put16(directory, 0);
    put16(directory, 0); put16(directory, 0); put32(directory, 0);
    put32(directory, quint32(metadata.size())); put32(directory, quint32(metadata.size()));
    put16(directory, quint16(name.size())); put16(directory, 0); put16(directory, 0);
    put16(directory, 0); put16(directory, 0); put32(directory, 0); put32(directory, 0);
    directory += name;
    QByteArray archive = bodies + directory;
    put32(archive, 0x06054b50);
    put16(archive, 0); put16(archive, 0); put16(archive, 1); put16(archive, 1);
    put32(archive, quint32(directory.size())); put32(archive, quint32(bodies.size()));
    put16(archive, 0);
    return archive;
}
QByteArray fabricApiJar()
{
    return buildJar(QByteArrayLiteral(
        R"({"schemaVersion":1,"id":"fabric-api","provides":["fabric"],"name":"Fabric API","version":"0.92.13+1.20.1","depends":{"fabricloader":">=0.16.10","java":">=17","minecraft":">=1.20 <1.20.2-"}})"));
}
QByteArray appleSkinJar()
{
    return buildJar(QByteArrayLiteral(
        R"({"schemaVersion":1,"id":"appleskin","name":"AppleSkin","version":"2.5.2+mc1.20.1","depends":{"fabricloader":">=0.14.21","fabric-api":"*"}})"));
}
QString sha1Of(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}
QByteArray modrinthResponse(const QByteArray &apiJar)
{
    QJsonObject file;
    file.insert("id", "testfile");
    file.insert("filename", "fabric-api-0.92.13+1.20.1.jar");
    file.insert("url", "https://cdn.modrinth.com/data/P7dR8mSH/versions/testver/fabric-api-0.92.13+1.20.1.jar");
    file.insert("hashes", QJsonObject{{"sha1", sha1Of(apiJar)}});
    file.insert("size", apiJar.size());
    file.insert("primary", true);
    QJsonObject version;
    version.insert("project_id", "P7dR8mSH");
    version.insert("id", "testver");
    version.insert("version_number", "0.92.13+1.20.1");
    version.insert("status", "listed");
    version.insert("date_published", "2026-12-04T14:09:30Z");
    version.insert("loaders", QJsonArray{"fabric"});
    version.insert("game_versions", QJsonArray{"1.20.1"});
    version.insert("files", QJsonArray{file});
    return QJsonDocument(QJsonArray{version}).toJson(QJsonDocument::Compact);
}

struct ModsFixture {
    TempHome home;
    QString game = home.dir.filePath("游戏");
    QString baseVersion = game + "/versions/1.20.1";
    QString fabricVersion = game + "/versions/fabric-loader-0.20.1-1.20.1";
    QString javaRoot = home.dir.filePath("jdk17");
    QString javaExecutable = javaRoot + "/bin/java";
    QString cache = home.dir.filePath("modcache");
    QString applePath = home.dir.filePath("AppleSkin.jar");
    QByteArray apiJar = fabricApiJar();
    QByteArray appleJar = appleSkinJar();
    QString modsDir;
    QByteArray response;

    ModsFixture()
    {
        writeFile(javaRoot + "/release", "JAVA_VERSION=\"17.0.21\"\nOS_ARCH=\"x86_64\"\n");
        writeFile(javaExecutable, "#!/bin/sh\nexit 0\n", true);
        writeFile(baseVersion + "/1.20.1.json",
                  QByteArrayLiteral(R"({"id":"1.20.1","mainClass":"net.minecraft.client.main.Main","libraries":[]})"));
        writeFile(fabricVersion + "/fabric-loader-0.20.1-1.20.1.json",
                  QByteArrayLiteral(R"({"id":"fabric-loader-0.20.1-1.20.1","inheritsFrom":"1.20.1","mainClass":"net.fabricmc.loader.impl.launch.knot.KnotClient","libraries":[{"name":"net.fabricmc:fabric-loader:0.20.1"}]})"));
        writeFile(applePath, appleJar);
        response = modrinthResponse(apiJar);
        InstanceStore store;
        const auto created = store.create({fabricVersion, "模组实例", javaExecutable});
        modsDir = created.modsDirectory();
    }

    ModDependencySetup setup() const
    {
        ModDependencySetup result;
        result.cacheDirectory = cache;
        result.fetch = [this](const QUrl &url, QByteArray *body, QString *) {
            if (url.host() != "api.modrinth.com") return false;
            *body = response;
            return true;
        };
        result.download = [this](const QUrl &url, const DownloadResume &resume,
                                 DownloadResponse *downloadResponse, QString *error) {
            if (url.host() != "cdn.modrinth.com" || resume.offset != 0) {
                *error = "非官方 Modrinth CDN 地址";
                return false;
            }
            downloadResponse->body = apiJar;
            downloadResponse->partial = false;
            downloadResponse->validator = QByteArrayLiteral("etag-pages-test");
            downloadResponse->totalSize = apiJar.size();
            return true;
        };
        return result;
    }
};

// 从内置简中底包读取值为指定文案的稳定键（键=值，首个 '=' 分割；空行与注释忽略）。
QStringList baseLanguageKeysForValue(const QString &value)
{
    QFile file(QStringLiteral(":/i18n/zh_CN.lang"));
    if (!file.open(QIODevice::ReadOnly)) return {};
    QString text = QString::fromUtf8(file.readAll());
    if (text.startsWith(QChar(0xFEFF))) text.remove(0, 1);
    QStringList keys;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r'))) line.chop(1);
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#'))) continue;
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0) continue;
        if (line.mid(eq + 1) == value) keys << line.left(eq);
    }
    return keys;
}

} // namespace

class QmlPagesTests : public QObject {
    Q_OBJECT

private slots:
    // 设置页：控件绑定真实 SettingsController，改动立即保存并更新提示/已保存标记。
    void settingsPageBindsAndSaves()
    {
        TempHome home;
        AppController app(home.dir.filePath("quit.json"));
        SettingsController settings;
        settings.setAppController(&app);
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("settings", &settings);
        engine.rootContext()->setContextProperty("app", &app);
        QObject *root = openPage(engine, "qrc:/pages/SettingsPage.qml", "page-settings");
        QVERIFY2(root, "SettingsPage.qml failed to load");
        QCOMPARE(root->objectName(), QString("page-settings"));

        // 外观：点击「深色」→ setup.json 写入 + 立即应用 + 说明/已保存更新。
        auto *dark = root->findChild<QObject *>("appearanceDarkRadio");
        QVERIFY(dark);
        QCOMPARE(dark->property("checked").toBool(), false);
        QVERIFY(click(dark));
        QTRY_COMPARE(settings.appearance(), QString("dark"));
        QCOMPARE(loadOnboardingSettings().appearance, QString("dark"));
        QTRY_VERIFY(textOf(root, "appearanceSchemeLabel").contains("Breeze Dark"));
        QTRY_VERIFY(textOf(root, "appearanceSchemeLabel").contains("深色"));
        QTRY_VERIFY(visibleOf(root, "appearanceSavedLabel"));
        QTRY_VERIFY(textOf(root, "settingsFeedbackLabel").contains("外观"));
        QCOMPARE(dark->property("checked").toBool(), true);
        auto *system = root->findChild<QObject *>("appearanceSystemRadio");
        QVERIFY(system);
        QVERIFY(click(system));
        QTRY_COMPARE(settings.appearance(), QString("system"));
        QTRY_COMPARE(dark->property("checked").toBool(), false);

        // 下载源：点击「仅官方源」→ source.json + 名称/说明/已保存。
        auto *official = root->findChild<QObject *>("sourceOfficialRadio");
        QVERIFY(official);
        QVERIFY(click(official));
        QTRY_COMPARE(settings.downloadSourceMode(), 1);
        QCOMPARE(SourcePreferenceStore().mode(), DownloadSourceMode::OfficialOnly);
        QTRY_VERIFY(textOf(root, "sourceModeLabel").contains("仅官方源"));
        QTRY_VERIFY(textOf(root, "sourceDescriptionLabel").contains("不会自动改用 BMCLAPI"));
        QTRY_VERIFY(visibleOf(root, "sourceSavedLabel"));
        auto *autoRadio = root->findChild<QObject *>("sourceAutoRadio");
        QVERIFY(autoRadio);
        QVERIFY(click(autoRadio));
        QTRY_COMPARE(settings.downloadSourceMode(), 0);
        QTRY_VERIFY(textOf(root, "sourceModeLabel").contains("自动"));

        // 代理：选择 HTTP 后直接保存不完整配置会被拒绝并显示错误；填写主机/端口/密码后保存成功。
        auto *httpRadio = root->findChild<QObject *>("proxyHttpRadio");
        QVERIFY(httpRadio);
        QVERIFY(click(httpRadio));
        QTRY_COMPARE(settings.proxyMode(), 2);
        auto *saveProxy = root->findChild<QObject *>("saveProxyButton");
        QVERIFY(saveProxy);
        QVERIFY(click(saveProxy));
        QTRY_VERIFY(!settings.errorText().isEmpty());
        QTRY_VERIFY(textOf(root, "settingsFeedbackLabel").contains("主机"));
        QTRY_VERIFY(!visibleOf(root, "proxySavedLabel"));
        auto *hostField = root->findChild<QObject *>("proxyHostField");
        auto *portField = root->findChild<QObject *>("proxyPortField");
        auto *userField = root->findChild<QObject *>("proxyUserField");
        auto *passwordField = root->findChild<QObject *>("proxyPasswordField");
        QVERIFY(hostField && portField && userField && passwordField);
        hostField->setProperty("text", "127.0.0.1");
        portField->setProperty("text", "8080");
        userField->setProperty("text", "alice");
        passwordField->setProperty("text", "PageSecret_42");
        QCOMPARE(passwordField->property("echoMode").toInt(), 2);  // TextInput.Password
        QVERIFY(click(saveProxy));
        QTRY_COMPARE(settings.proxyHost(), QString("127.0.0.1"));
        QTRY_COMPARE(settings.proxyPort(), 8080);
        QTRY_COMPARE(settings.proxyUser(), QString("alice"));
        QTRY_COMPARE(settings.hasSavedProxyCredentials(), true);
        QTRY_VERIFY(settings.statusText().contains("已保存"));
        QTRY_COMPARE(settings.errorText(), QString());
        QTRY_VERIFY(textOf(root, "proxyDescriptionLabel").contains("127.0.0.1:8080"));
        QVERIFY(!textOf(root, "proxyDescriptionLabel").contains("PageSecret_42"));
        QVERIFY(!textOf(root, "settingsFeedbackLabel").contains("PageSecret_42"));
        QVERIFY(visibleOf(root, "proxySavedLabel"));
        // 保存成功后密码输入框清空且清除密码勾选复位；已保存密码不回显。
        QTRY_COMPARE(passwordField->property("text").toString(), QString());
        QCOMPARE(loadLauncherProxyConfig().密码, QString("PageSecret_42"));
        auto *clearCheck = root->findChild<QObject *>("clearProxyPasswordCheck");
        QVERIFY(clearCheck);
        QTRY_VERIFY(clearCheck->property("visible").toBool());
        // 留空再次保存 = 保持原密码；清除勾选后保存 = 清空密码。
        portField->setProperty("text", "8081");
        QVERIFY(click(saveProxy));
        QTRY_COMPARE(settings.proxyPort(), 8081);
        QCOMPARE(loadLauncherProxyConfig().密码, QString("PageSecret_42"));
        QCOMPARE(settings.hasSavedProxyCredentials(), true);
        clearCheck->setProperty("checked", true);
        QVERIFY(click(saveProxy));
        QTRY_COMPARE(settings.hasSavedProxyCredentials(), false);
        QVERIFY(loadLauncherProxyConfig().密码.isEmpty());

        // 下载档位与限速。
        auto *fast = root->findChild<QObject *>("profileFastRadio");
        QVERIFY(fast);
        QVERIFY(click(fast));
        QTRY_COMPARE(settings.downloadProfile(), QString("fast"));
        QTRY_VERIFY(textOf(root, "downloadProfileLabel").contains("高速"));
        QTRY_VERIFY(visibleOf(root, "downloadSavedLabel"));
        auto *rateField = root->findChild<QObject *>("rateLimitField");
        QVERIFY(rateField);
        rateField->setProperty("text", "256");
        auto *saveRate = root->findChild<QObject *>("saveRateLimitButton");
        QVERIFY(saveRate);
        QVERIFY(click(saveRate));
        QTRY_COMPARE(settings.rateLimitKBps(), 256);
        QCOMPARE(DownloadTuningStore().tuning().profile, DownloadProfile::Fast);
        QCOMPARE(DownloadTuningStore().tuning().rateLimitKBps, 256);

        // 窗口行为与关闭时确认（AppController 持久化）。
        auto *hideRadio = root->findChild<QObject *>("windowHideRadio");
        QVERIFY(hideRadio);
        QVERIFY(click(hideRadio));
        QTRY_COMPARE(settings.windowPreference(), 1);
        QCOMPARE(WindowSettings().preference(), WindowPreference::HideUntilExit);
        QTRY_VERIFY(textOf(root, "windowPreferenceLabel").contains("隐藏后恢复"));
        QTRY_VERIFY(visibleOf(root, "windowSavedLabel"));
        auto *confirmCheck = root->findChild<QObject *>("confirmOnCloseCheck");
        QVERIFY(confirmCheck);
        QCOMPARE(confirmCheck->property("checked").toBool(), true);
        clickCheck(confirmCheck, false);
        QTRY_COMPARE(settings.confirmOnClose(), false);
        QTRY_COMPARE(app.confirmOnClose(), false);
        QTRY_VERIFY(textOf(root, "settingsFeedbackLabel").contains("关闭时确认"));
        QTRY_VERIFY(visibleOf(root, "confirmSavedLabel"));

        // Java 路径与自动开关。
        auto *javaField = root->findChild<QObject *>("javaPathField");
        auto *saveJava = root->findChild<QObject *>("saveJavaButton");
        QVERIFY(javaField && saveJava);
        javaField->setProperty("text", "/opt/jdk-21/bin/java");
        QVERIFY(click(saveJava));
        QTRY_COMPARE(settings.javaPath(), QString("/opt/jdk-21/bin/java"));
        QCOMPARE(loadOnboardingSettings().javaPath, QString("/opt/jdk-21/bin/java"));
        QTRY_VERIFY(textOf(root, "settingsFeedbackLabel").contains("Java"));
        QTRY_VERIFY(visibleOf(root, "javaSavedLabel"));
        auto *autoDownload = root->findChild<QObject *>("autoDownloadJavaCheck");
        QVERIFY(autoDownload);
        clickCheck(autoDownload, false);
        QTRY_COMPARE(settings.autoDownloadJava(), false);
        QCOMPARE(loadOnboardingSettings().autoDownloadJava, false);

        // 低占用模式：立即写 render.json，显示当前状态与重启生效提示。
        auto *lowFootprint = root->findChild<QObject *>("lowFootprintCheck");
        QVERIFY(lowFootprint);
        QCOMPARE(lowFootprint->property("checked").toBool(), true);
        clickCheck(lowFootprint, false);
        QTRY_COMPARE(settings.lowFootprintRender(), false);
        QCOMPARE(loadLowFootprintRender(), false);
        QTRY_VERIFY(textOf(root, "lowFootprintStateLabel").contains("硬件渲染"));
        clickCheck(lowFootprint, true);
        QTRY_COMPARE(settings.lowFootprintRender(), true);
        QCOMPARE(loadLowFootprintRender(), true);
        QTRY_VERIFY(textOf(root, "lowFootprintStateLabel").contains("已开启"));
        QTRY_VERIFY(textOf(root, "lowFootprintStateLabel").contains("重启后生效"));
        QTRY_VERIFY(visibleOf(root, "renderSavedLabel"));

        // 重新运行首次运行引导：按钮只发信号。
        QSignalSpy onboardingSpy(&settings, &SettingsController::onboardingRequested);
        auto *reopen = root->findChild<QObject *>("reopenOnboardingButton");
        QVERIFY(reopen);
        QVERIFY(click(reopen));
        QCOMPARE(onboardingSpy.count(), 1);
    }
    // 设置页界面语言：真实 I18n 上下文让已打开的设置页在切到日文后标题、当前语言、反馈与语言名立即刷新，
    // 不要求重启；删除外置 ja 文件重扫后回退内置简中。全程只操作临时 HOME 与 AppDataLocation。
    void settingsPageLanguageExternalSelectionAndFallback()
    {
        TempHome home;
        const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QVERIFY2(!appData.isEmpty() && appData.startsWith(home.dir.path()),
                 qPrintable(QStringLiteral("AppDataLocation 未隔离到临时目录：%1").arg(appData)));
        const QString langDir = QDir(appData).filePath(QStringLiteral("lang"));
        QVERIFY(QDir().mkpath(langDir));

        AppController app(home.dir.filePath(QStringLiteral("quit.json")));
        SettingsController ctrl;
        ctrl.setAppController(&app);
        I18n *i18nContext = I18n::instance();
        QVERIFY(i18nContext);
        QVERIFY(i18nContext->setLanguage(QStringLiteral("zh_CN")));
        const auto restoreLanguage = qScopeGuard([i18nContext] {
            i18nContext->setLanguage(QStringLiteral("zh_CN"));
        });

        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("settings"), &ctrl);
        engine.rootContext()->setContextProperty(QStringLiteral("app"), &app);
        engine.rootContext()->setContextProperty(QStringLiteral("i18n"), i18nContext);
        // 与 main.cpp 相同：语言切换后让引擎重新求值所有 qsTrId 绑定。
        QObject::connect(i18nContext, &I18n::languageChanged, &engine, [&engine] { engine.retranslate(); });
        QObject *root = openPage(engine, QStringLiteral("qrc:/pages/SettingsPage.qml"), QStringLiteral("page-settings"));
        QVERIFY2(root, "SettingsPage.qml failed to load");

        // 初始为内置简中：标题、当前语言与语言名都是简中，尚无外置日文可选。
        QTRY_COMPARE(findAllDeep(root, QStringLiteral("languageRadio-zh_CN")).size(), 1);
        QVERIFY(!hasChildWithPrefix(root, QStringLiteral("languageRadio-ja")));
        QCOMPARE(textOf(root, "languageRadio-zh_CN"), QStringLiteral("简体中文（zh_CN）"));
        QCOMPARE(textOf(root, "languageCurrentLabel"), QStringLiteral("当前语言：简体中文（zh_CN）"));
        QCOMPARE(root->property("title").toString(), QStringLiteral("设置"));
        QCOMPARE(ctrl.languageDirectory(), langDir);
        QTRY_VERIFY(textOf(root, "languageDirectoryLabel").contains(langDir));

        // 放入合法外置语言与不合规文件/目录/重复 zh_CN，点击重扫后才进入可选项。
        QVERIFY(writeFile(QDir(langDir).filePath(QStringLiteral("ja.lang")),
                          QStringLiteral("prefs.page.title=設定\n"
                                         "prefs.language.title=言語\n"
                                         "prefs.language.name.zh_CN=日本語\n"
                                         "prefs.language.name.en_US=英語\n"
                                         "prefs.language.name.ja=日本語\n"
                                         "prefs.language.current=選択中：%1\n"
                                         "prefs.language.saved=保存して適用：%1\n"
                                         "prefs.language.rescanned=言語ディレクトリを再スキャンしました（%1 言語）\n"
                                         "home.launch=ゲームを起動\n").toUtf8()));
        QVERIFY(writeFile(QDir(langDir).filePath(QStringLiteral("x.lang")), QByteArray("prefs.language.title=X\n")));
        QVERIFY(writeFile(QDir(langDir).filePath(QStringLiteral("zh_CN.lang")), QByteArray("prefs.language.title=X\n")));
        QVERIFY(QDir(langDir).mkpath(QStringLiteral("fr.lang")));
        QObject *rescan = findDeep(root, QStringLiteral("rescanLanguagesButton"));
        QVERIFY(rescan);
        QVERIFY(click(rescan));
        QTRY_VERIFY(findDeep(root, QStringLiteral("languageRadio-ja")) != nullptr);
        QCOMPARE(findAllDeep(root, QStringLiteral("languageRadio-ja")).size(), 1);
        QCOMPARE(findAllDeep(root, QStringLiteral("languageRadio-zh_CN")).size(), 1);
        QVERIFY2(!hasChildWithPrefix(root, QStringLiteral("languageRadio-x")), "非法 code x 不应出现在可选语言中");
        QVERIFY2(!hasChildWithPrefix(root, QStringLiteral("languageRadio-fr")), "目录 fr.lang 不应出现在可选语言中");
        QCOMPARE(textOf(root, "languageRadio-ja"), QStringLiteral("ja"));
        QTRY_VERIFY(textOf(root, "settingsFeedbackLabel").contains(QStringLiteral("已重新扫描语言目录（3 种语言）")));
        QObject *jaRadio = findDeep(root, QStringLiteral("languageRadio-ja"));
        QVERIFY(jaRadio);
        QCOMPARE(jaRadio->property("checked").toBool(), false);

        // 选择 ja：已打开的设置页立即热切换（标题、当前语言、反馈与语言名），无需重启。
        QVERIFY(click(jaRadio));
        QTRY_COMPARE(ctrl.selectedLanguage(), QStringLiteral("ja"));
        QTRY_COMPARE(i18nContext->language(), QStringLiteral("ja"));
        QTRY_COMPARE(root->property("title").toString(), QStringLiteral("設定"));
        QTRY_COMPARE(textOf(root, "languageCurrentLabel"), QStringLiteral("選択中：ja"));
        QTRY_COMPARE(textOf(root, "settingsFeedbackLabel"), QStringLiteral("保存して適用：ja"));
        QTRY_COMPARE(textOf(root, "languageRadio-zh_CN"), QStringLiteral("日本語"));
        QTRY_COMPARE(textOf(root, "languageRadio-ja"), QStringLiteral("ja"));
        QTRY_VERIFY(visibleOf(root, "languageSavedLabel"));
        QFile saved(QDir(appData).filePath(QStringLiteral("language.txt")));
        QVERIFY2(saved.open(QIODevice::ReadOnly), qPrintable(saved.fileName()));
        QCOMPARE(QString::fromUtf8(saved.readAll()).trimmed(), QStringLiteral("ja"));
        saved.close();

        // 删除外置 ja.lang 后重扫：ja 从可选项消失，当前选择回退内置简中，页面文案也回退简中。
        QVERIFY(QFile::remove(QDir(langDir).filePath(QStringLiteral("ja.lang"))));
        QVERIFY(click(findDeep(root, QStringLiteral("rescanLanguagesButton"))));
        QTRY_VERIFY(!hasChildWithPrefix(root, QStringLiteral("languageRadio-ja")));
        QTRY_COMPARE(ctrl.selectedLanguage(), QStringLiteral("zh_CN"));
        QTRY_COMPARE(i18nContext->language(), QStringLiteral("zh_CN"));
        QTRY_COMPARE(textOf(root, "languageCurrentLabel"), QStringLiteral("当前语言：简体中文（zh_CN）"));
        QTRY_COMPARE(root->property("title").toString(), QStringLiteral("设置"));
        QTRY_VERIFY(textOf(root, "settingsFeedbackLabel").contains(QStringLiteral("已重新扫描语言目录（2 种语言）")));
        QCOMPARE(findAllDeep(root, QStringLiteral("languageRadio-zh_CN")).size(), 1);
        QObject *zhRadio = findDeep(root, QStringLiteral("languageRadio-zh_CN"));
        QVERIFY(zhRadio);
        QCOMPARE(zhRadio->property("checked").toBool(), true);
    }

    // 作者 description 是原始数据：前导/尾随空格与换行必须原样进入文本属性（仅 Text elide 做视觉裁切），
    // 不得被 trim 或改写；悬停提示也绑定同一份原文。
    void importPreviewDescriptionKeepsAuthorWhitespace()
    {
        const QString authorDescription = QStringLiteral("  pack.import.import.start %1 <b>粗体</b>\n第二行 %2 <i>斜体</i>\n  第三行  ");
        QVariantMap preview;
        preview.insert(QStringLiteral("format"), QStringLiteral("LQJ"));
        preview.insert(QStringLiteral("name"), QStringLiteral("原样描述整合包"));
        preview.insert(QStringLiteral("icon"), QStringLiteral("package-x-generic"));
        preview.insert(QStringLiteral("version"), QStringLiteral("1.0"));
        preview.insert(QStringLiteral("description"), authorDescription);
        preview.insert(QStringLiteral("minecraft"), QStringLiteral("1.20.1"));
        preview.insert(QStringLiteral("loader"), QStringLiteral("none"));
        preview.insert(QStringLiteral("warnings"), QVariantList());

        FakePackPreviewController controller(preview);
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("packs"), &controller);
        QObject *root = openPage(engine, QStringLiteral("qrc:/dialogs/PackImportPane.qml"), QStringLiteral("packImportPane"));
        QVERIFY2(root, "PackImportPane.qml failed to load");
        QTRY_VERIFY(visibleOf(root, "packPreviewCard"));
        QObject *description = findDeep(root, QStringLiteral("packPreviewDescription"));
        QVERIFY(description);
        QTRY_COMPARE(textOf(root, "packPreviewDescription"), authorDescription);
        QCOMPARE(description->property("text").toString(), authorDescription);
        // 悬停提示是纯文本控件（不是 attached property）：text 与 contentItem 都保留作者原文，
        // 键名、%1、<b>、空白与换行不查表、不格式化、不按富文本渲染。
        QObject *tooltip = findDeep(root, QStringLiteral("packPreviewDescriptionTooltip"));
        QVERIFY2(tooltip, "packPreviewDescriptionTooltip 未找到");
        QVERIFY2(tooltip->property("text").isValid(), "description tooltip 缺少 text 属性");
        QCOMPARE(tooltip->property("text").toString(), authorDescription);
        QObject *tipContent = tooltip->property("contentItem").value<QObject *>();
        QVERIFY2(tipContent, "description tooltip 缺少 contentItem");
        QCOMPARE(tipContent->property("text").toString(), authorDescription);
        QCOMPARE(tipContent->property("textFormat").toInt(), static_cast<int>(Qt::PlainText));
        // 预览只做视觉裁切（最多两行 + elide），不做 trim/截断/改写：文本属性仍是完整原文。
        QCOMPARE(description->property("maximumLineCount").toInt(), 2);
        QCOMPARE(description->property("textFormat").toInt(), static_cast<int>(Qt::PlainText)); // 不按富文本格式化
    }

    // 账号页：离线账号新建/重命名/删除确认；微软登录/设备码面板/失败提示/登出；不泄露令牌。
    void accountsPageBindsAndSignsIn()
    {
        TempHome home;
        FakeMicrosoft ms;
        auto setup = ms.setup();
        setup.enableCredentialPersistence = false;
        AppController app(home.dir.filePath("quit.json"));
        AccountsController accounts(setup);
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("accounts", &accounts);
        engine.rootContext()->setContextProperty("app", &app);
        QObject *root = openPage(engine, "qrc:/pages/AccountsPage.qml", "page-accounts");
        QVERIFY2(root, "AccountsPage.qml failed to load");
        QCOMPARE(root->objectName(), QString("page-accounts"));
        QCOMPARE(textOf(root, "accountKindLabel"), QString("未选择账号"));
        QVERIFY(textOf(root, "credentialProtectionLabel").contains("未启用"));
        QVERIFY(visibleOf(root, "offlineEmptyLabel"));

        // 新建离线账号。
        auto *offlineField = root->findChild<QObject *>("offlineNameField");
        auto *create = root->findChild<QObject *>("createOfflineButton");
        QVERIFY(offlineField && create);
        QCOMPARE(create->property("enabled").toBool(), false);
        offlineField->setProperty("text", "Alice");
        QTRY_VERIFY(create->property("enabled").toBool());
        QVERIFY(click(create));
        QTRY_COMPARE(accounts.currentAccountName(), QString("Alice"));
        QTRY_COMPARE(textOf(root, "accountNameLabel"), QString("Alice"));
        QTRY_COMPARE(textOf(root, "accountKindLabel"), QString("离线账号"));
        QTRY_VERIFY(textOf(root, "identityStatusLabel").contains("离线身份"));
        QTRY_VERIFY2(hasChildWithPrefix(root, "offlineAccountRow-"), qPrintable(textOf(root, "accountNameLabel")));
        QTRY_COMPARE(offlineField->property("text").toString(), QString());

        // 重命名所选离线账号。
        auto *renameField = root->findChild<QObject *>("renameOfflineField");
        auto *renameButton = root->findChild<QObject *>("renameOfflineButton");
        QVERIFY(renameField && renameButton);
        QTRY_COMPARE(renameField->property("text").toString(), QString("Alice"));
        renameField->setProperty("text", "Alicia");
        QTRY_VERIFY(renameButton->property("enabled").toBool());
        QVERIFY(click(renameButton));
        QTRY_COMPARE(accounts.currentAccountName(), QString("Alicia"));
        QTRY_COMPARE(textOf(root, "accountNameLabel"), QString("Alicia"));
        QVERIFY(accounts.offlineAccounts().contains("Alicia"));
        QVERIFY(!accounts.offlineAccounts().contains("Alice"));

        // 新建第二个账号，然后删除它（确认对话框）。
        offlineField->setProperty("text", "Bob");
        QTRY_VERIFY(create->property("enabled").toBool());
        QVERIFY(click(create));
        QTRY_COMPARE(accounts.offlineAccounts().size(), 2);
        // 列表行由 Repeater 委托渲染（列表项在离屏测试里只做存在性检查）；行内操作走页面函数。
        QTRY_VERIFY(hasChildWithPrefix(root, "offlineAccountRow-"));
        QTRY_COMPARE(findAllDeep(root, "selectOfflineButton").size(), 2);
        QTRY_COMPARE(findAllDeep(root, "deleteOfflineButton").size(), 2);
        // 先切回 Alicia（新建 Bob 后 Bob 是当前账号），再删除非当前的 Bob。
        QVERIFY(QMetaObject::invokeMethod(root, "selectOffline", Q_ARG(QVariant, offlineUuid("Alicia"))));
        QTRY_COMPARE(accounts.currentAccountName(), QString("Alicia"));
        QVERIFY(QMetaObject::invokeMethod(root, "requestDeleteOffline", Q_ARG(QVariant, offlineUuid("Bob")), Q_ARG(QVariant, QString("Bob"))));
        QObject *deleteDialog = root->findChild<QObject *>("deleteOfflineDialog");
        QVERIFY(deleteDialog);
        QTRY_VERIFY(deleteDialog->property("visible").toBool());
        QCOMPARE(root->property("pendingDeleteKey").toString(), offlineUuid("Bob"));
        QVERIFY(textOf(root, "deleteOfflineMessageLabel").contains("Bob"));
        auto *confirmDelete = root->findChild<QObject *>("confirmDeleteOfflineButton");
        QVERIFY(confirmDelete);
        QVERIFY(click(confirmDelete));
        QTRY_COMPARE(accounts.offlineAccounts().size(), 1);
        QCOMPARE(accounts.offlineAccounts(), QStringList{"Alicia"});
        QTRY_COMPARE(accounts.currentAccountName(), QString("Alicia"));
        QTRY_COMPARE(textOf(root, "accountNameLabel"), QString("Alicia"));
        QTRY_VERIFY(!deleteDialog->property("visible").toBool());

        // 浏览器登录：成功后切到微软身份；不显示令牌。
        auto *signIn = root->findChild<QObject *>("signInBrowserButton");
        auto *deviceSignIn = root->findChild<QObject *>("signInDeviceButton");
        QVERIFY(signIn && deviceSignIn);
        QVERIFY(click(signIn));
        QTRY_VERIFY(accounts.signedInMicrosoft());
        QTRY_COMPARE(textOf(root, "accountKindLabel"), QString("微软账号"));
        QTRY_COMPARE(textOf(root, "accountNameLabel"), QString("Alex"));
        QTRY_VERIFY(textOf(root, "identityStatusLabel").contains("在线身份有效"));
        QTRY_VERIFY(!visibleOf(root, "failureBanner"));
        QTRY_VERIFY(hasChildWithPrefix(root, "microsoftAccountRow-"));
        QTRY_VERIFY(textOf(root, "accountStatusLabel").contains("将以微软账号 Alex 启动"));
        QCOMPARE(signIn->property("text").toString(), QString("浏览器登录"));
        QVERIFY(!visibleOf(root, "deviceCodePanel"));

        // 登出微软账号：确认后回到离线账号。
        QTRY_COMPARE(findAllDeep(root, "signOutMicrosoftButton").size(), 1);
        QVERIFY(QMetaObject::invokeMethod(root, "requestSignOutMicrosoft", Q_ARG(QVariant, QString("msa:0123456789abcdef0123456789abcdef")), Q_ARG(QVariant, QString("Alex"))));
        QObject *signOutDialog = root->findChild<QObject *>("signOutMicrosoftDialog");
        QVERIFY(signOutDialog);
        QTRY_VERIFY(signOutDialog->property("visible").toBool());
        QCOMPARE(root->property("pendingSignOutKey").toString(), QString("msa:0123456789abcdef0123456789abcdef"));
        auto *confirmSignOut = root->findChild<QObject *>("confirmSignOutButton");
        QVERIFY(confirmSignOut);
        QVERIFY(click(confirmSignOut));
        QTRY_COMPARE(accounts.currentAccountKind(), QString("offline"));
        QTRY_COMPARE(textOf(root, "accountKindLabel"), QString("离线账号"));
        QTRY_COMPARE(textOf(root, "accountNameLabel"), QString("Alicia"));
        QTRY_VERIFY(!hasChildWithPrefix(root, "microsoftAccountRow-"));

        // 设备码登录：面板显示代码/验证地址/倒计时/复制/打开/取消；完成后收起。
        ms.listenerUnavailable = true;
        ms.deviceTokenDelayMs = 700;
        accounts.setMicrosoftAuthSetup(ms.setup());
        QVERIFY(click(deviceSignIn));
        QTRY_VERIFY(accounts.signInPending());
        QTRY_VERIFY(visibleOf(root, "deviceCodePanel"));
        QTRY_COMPARE(textOf(root, "deviceCodeLabel"), QString("FAKE-CODE"));
        QTRY_VERIFY(textOf(root, "deviceCodeUriLabel").contains("https://www.microsoft.com/link"));
        QTRY_VERIFY(textOf(root, "deviceCodeCountdownLabel").contains("剩余"));
        auto *copyButton = root->findChild<QObject *>("copyDeviceCodeButton");
        auto *openButton = root->findChild<QObject *>("openDeviceUriButton");
        auto *cancelButton = root->findChild<QObject *>("cancelSignInButton");
        QVERIFY(copyButton && openButton && cancelButton);
        QTRY_VERIFY(copyButton->property("enabled").toBool());
        QTRY_VERIFY(openButton->property("enabled").toBool());
        QTRY_VERIFY(cancelButton->property("visible").toBool());
        QTRY_VERIFY(textOf(root, "signInProgressLabel").contains("设备码"));
        QTRY_VERIFY(accounts.signedInMicrosoft());
        QTRY_COMPARE(textOf(root, "accountNameLabel"), QString("Alex"));
        QTRY_VERIFY(!visibleOf(root, "deviceCodePanel"));
        QTRY_COMPARE(textOf(root, "deviceCodeLabel"), QString());
        QTRY_VERIFY(!cancelButton->property("visible").toBool());
        QTRY_VERIFY(!visibleOf(root, "signInProgressRow"));

        // 登录失败：保留当前账号，展示脱敏原因与恢复建议；不泄露令牌。
        ms.networkFailure = true;
        QVERIFY(click(signIn));
        QTRY_VERIFY(accounts.hasFailure());
        QTRY_VERIFY(visibleOf(root, "failureBanner"));
        QVERIFY(!textOf(root, "failureTextLabel").isEmpty());
        QTRY_VERIFY(textOf(root, "failureSuggestionLabel").contains("恢复建议"));
        QTRY_VERIFY(textOf(root, "accountStatusLabel").contains("微软登录未完成"));
        QTRY_COMPARE(textOf(root, "accountKindLabel"), QString("微软账号"));
        QTRY_COMPARE(textOf(root, "accountNameLabel"), QString("Alex"));
        for (const auto &value : allTexts(root)) {
            QVERIFY2(!value.contains("fake-minecraft-token"), qPrintable(value));
            QVERIFY2(!value.contains("fake-microsoft-token"), qPrintable(value));
            QVERIFY2(!value.contains("fake-refresh-token"), qPrintable(value));
        }
    }

    // 模组页：空态引导；选择实例/文件 → 查询 → 预览项 → 补齐 → 结果。
    void modsPageBindsPreviewAndInstall()
    {
        ModsFixture fixture;
        FakeNav nav;
        ModsController mods(fixture.setup());
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("mods", &mods);
        engine.rootContext()->setContextProperty("app", &nav);
        QObject *root = openPage(engine, "qrc:/pages/ModsPage.qml", "page-mods");
        QVERIFY2(root, "ModsPage.qml failed to load");
        QCOMPARE(root->objectName(), QString("page-mods"));

        // 有实例：空态隐藏，实例下拉与目标信息填充。
        QTRY_VERIFY(!visibleOf(root, "modsEmptyCard"));
        auto *combo = root->findChild<QObject *>("instanceCombo");
        QVERIFY(combo);
        QTRY_COMPARE(combo->property("count").toInt(), 1);
        QTRY_COMPARE(combo->property("currentIndex").toInt(), 0);
        QTRY_VERIFY(textOf(root, "instanceTargetLabel").contains("1.20.1"));
        QTRY_VERIFY(textOf(root, "instanceTargetLabel").contains("Fabric"));
        QTRY_VERIFY(textOf(root, "instanceTargetLabel").contains("Java 17"));
        QTRY_VERIFY(textOf(root, "modsDirectoryLabel").contains(fixture.modsDir));
        QTRY_VERIFY(textOf(root, "versionDirectoryLabel").contains("fabric-loader-0.20.1-1.20.1"));

        // 未选文件：查询/补齐按钮禁用，提示引导。
        auto *queryButton = root->findChild<QObject *>("queryButton");
        auto *startButton = root->findChild<QObject *>("startModsButton");
        QVERIFY(queryButton && startButton);
        QCOMPARE(queryButton->property("enabled").toBool(), false);
        QCOMPARE(startButton->property("enabled").toBool(), false);
        QTRY_VERIFY(visibleOf(root, "modFilesEmptyLabel"));
        QTRY_COMPARE(textOf(root, "modFileCountLabel"), QString("已选 0 个文件"));
        QTRY_VERIFY(textOf(root, "modsHintLabel").contains("请先选择要添加的模组文件"));

        // 选定模组文件（FileDialog 在离屏测试中由控制器入口代替）。
        mods.setModFiles({fixture.applePath});
        QTRY_COMPARE(textOf(root, "modFileCountLabel"), QString("已选 1 个文件"));
        QTRY_VERIFY2(hasChildWithPrefix(root, "modFileRow-"), qPrintable(textOf(root, "modFileCountLabel")));
        QTRY_COMPARE(textOf(root, "modFileNameLabel"), QString("AppleSkin.jar"));
        QTRY_VERIFY(queryButton->property("enabled").toBool());
        QCOMPARE(startButton->property("enabled").toBool(), false);
        QTRY_VERIFY(textOf(root, "modsHintLabel").contains("查询前置库"));

        // 查询 → 预览卡片：Fabric API 待下载、名称/版本/大小/说明/环境项。
        QVERIFY(click(queryButton));
        QTRY_VERIFY(visibleOf(root, "modsProgressCard"));
        QTRY_VERIFY(textOf(root, "modsProgressLabel").contains("查询"));
        QTRY_COMPARE(mods.state(), QString("preview"));
        QTRY_VERIFY(visibleOf(root, "previewCard"));
        QTRY_VERIFY(!visibleOf(root, "modsProgressCard"));
        QTRY_VERIFY(textOf(root, "previewSummaryLabel").contains("需下载 1 个前置库"));
        QTRY_COMPARE(textOf(root, "previewStateBadge"), QString("待补齐"));
        QTRY_VERIFY(hasChildWithPrefix(root, "previewItemRow-"));
        QVERIFY(findDeep(root, "previewItemRow-fabric-api") != nullptr);
        bool sawFabricApi = false;
        bool sawMissing = false;
        bool sawSatisfied = false;
        for (auto *label : findAllDeep(root, "previewItemName")) {
            if (label->property("text").toString() == "Fabric API") sawFabricApi = true;
        }
        for (auto *state : findAllDeep(root, "previewItemState")) {
            const QString text = state->property("text").toString();
            if (text == "待下载") sawMissing = true;
            if (text == "已满足") sawSatisfied = true;
        }
        QVERIFY2(sawFabricApi, "预览未显示 Fabric API");
        QVERIFY2(sawMissing, "预览未显示待下载状态");
        QVERIFY2(sawSatisfied, "预览未显示已满足状态");
        bool sawVersion = false;
        for (auto *version : findAllDeep(root, "previewItemVersion")) {
            if (version->property("text").toString().contains("0.92.13+1.20.1")) sawVersion = true;
        }
        QVERIFY2(sawVersion, "预览未显示 Fabric API 版本");
        bool sawSize = false;
        for (auto *size : findAllDeep(root, "previewItemSize")) {
            if (!size->property("text").toString().isEmpty()) sawSize = true;
        }
        QVERIFY2(sawSize, "预览未显示大小");
        QTRY_VERIFY(textOf(root, "modsHintLabel") == QString() || !visibleOf(root, "modsHintLabel"));
        QTRY_VERIFY(startButton->property("enabled").toBool());
        QCOMPARE(mods.previewItems().size() >= 3, true);

        // 补齐：进度 → 结果卡片与写入文件列表。
        QVERIFY(click(startButton));
        QTRY_VERIFY(visibleOf(root, "modsProgressCard"));
        QTRY_VERIFY(textOf(root, "modsProgressLabel").contains("写入实例 mods 目录"));
        QTRY_COMPARE(mods.state(), QString("done"));
        QTRY_VERIFY(!visibleOf(root, "modsProgressCard"));
        QTRY_VERIFY(visibleOf(root, "resultCard"));
        QTRY_VERIFY(textOf(root, "resultTextLabel").contains("已向实例 模组实例 写入 2 个文件"));
        QTRY_VERIFY(textOf(root, "resultFilesLabel").contains("fabric-api-0.92.13+1.20.1.jar"));
        QTRY_VERIFY(textOf(root, "resultFilesLabel").contains("AppleSkin.jar"));
        QTRY_VERIFY(textOf(root, "resultCountsLabel").contains("新增 2 个文件"));
        QTRY_VERIFY(textOf(root, "resultCountsLabel").contains("下载前置库 1 个"));
        QCOMPARE(startButton->property("enabled").toBool(), false);
        QTRY_COMPARE(QDir(fixture.modsDir).entryList(QDir::Files | QDir::Hidden, QDir::Name),
                     (QStringList{"AppleSkin.jar", "fabric-api-0.92.13+1.20.1.jar"}));
        QTRY_VERIFY(visibleOf(root, "requeryButton"));
    }

    // 模组页空态：没有实例时引导去首页/下载页。
    void modsPageEmptyStateNavigates()
    {
        TempHome home;
        FakeNav nav;
        ModsController mods;
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("mods", &mods);
        engine.rootContext()->setContextProperty("app", &nav);
        QObject *root = openPage(engine, "qrc:/pages/ModsPage.qml", "page-mods");
        QVERIFY2(root, "ModsPage.qml failed to load");
        QCOMPARE(root->objectName(), QString("page-mods"));
        QTRY_VERIFY(visibleOf(root, "modsEmptyCard"));
        QTRY_VERIFY2(textOf(root, "modsEmptyLabel").contains("游戏实例"), qPrintable(textOf(root, "modsEmptyLabel")));
        QVERIFY(textOf(root, "modsEmptyLabel").contains("Fabric Loader"));
        QTRY_VERIFY(!visibleOf(root, "modsInstanceCard"));
        QTRY_VERIFY(!visibleOf(root, "modsActionsRow"));
        QTRY_VERIFY(!visibleOf(root, "previewCard"));
        auto *goDownload = root->findChild<QObject *>("goDownloadButton");
        auto *goHome = root->findChild<QObject *>("goHomeButton");
        QVERIFY(goDownload && goHome);
        QVERIFY(click(goDownload));
        QTRY_COMPARE(nav.lastPage, QString("download"));
        QVERIFY(click(goHome));
        QTRY_COMPARE(nav.lastPage, QString("home"));
    }

    // 页面设计约束：无写死颜色、无 QSS/console.log、根 objectName 与关键 objectName 存在、无持续动画。
    void pagesFollowDesignConstraints()
    {
        const QStringList pages = {"AccountsPage.qml", "SettingsPage.qml", "ModsPage.qml",
                                   "HomePage.qml", "InstancesPage.qml", "DownloadPage.qml"};
        for (const QString &name : pages) {
            QString path = "qml/pages/" + name;
            if (!QFileInfo::exists(path)) path = "../../qml/pages/" + name;
            QFile file(path);
            QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(path));
            const QString source = QString::fromUtf8(file.readAll());
            QVERIFY2(!source.isEmpty(), qPrintable(path));
            // 只用 Kirigami.Theme 语义色，不写死 #rrggbb 颜色。
            const QRegularExpression hexColor("#[0-9a-fA-F]{6}\\b");
            QVERIFY2(!hexColor.match(source).hasMatch(), qPrintable(path + " 含写死颜色"));
            QVERIFY2(!source.contains("Qt.rgba"), qPrintable(path + " 含 Qt.rgba"));
            QVERIFY2(!source.contains("styleSheet"), qPrintable(path + " 含 QSS"));
            QVERIFY2(!source.contains("console.log"), qPrintable(path + " 含 console.log"));
            QVERIFY2(!source.contains("NumberAnimation") && !source.contains("Behavior on"),
                     qPrintable(path + " 含持续动画"));
            QVERIFY2(source.contains("import org.kde.kirigami as Kirigami"), qPrintable(path));
            QVERIFY2(source.contains("typeof accounts") || source.contains("typeof settings")
                         || source.contains("typeof mods") || source.contains("typeof instances")
                         || source.contains("typeof downloads") || source.contains("typeof creator")
                         || source.contains("typeof packs") || source.contains("typeof app"),
                     qPrintable(path + " 缺少上下文属性 typeof 守卫"));
            QVERIFY2(source.contains("Kirigami.Theme."), qPrintable(path));
        }
        QFile accountsFile("qml/pages/AccountsPage.qml");
        if (!accountsFile.exists()) accountsFile.setFileName("../../qml/pages/AccountsPage.qml");
        QVERIFY(accountsFile.open(QIODevice::ReadOnly));
        const QString accountsSource = QString::fromUtf8(accountsFile.readAll());
        for (const char *name : {"page-accounts", "currentIdentityCard", "signInBrowserButton",
                                 "signInDeviceButton", "deviceCodePanel", "copyDeviceCodeButton",
                                 "openDeviceUriButton", "deleteOfflineDialog",
                                 "failureTextLabel", "failureSuggestionLabel"}) {
            QVERIFY2(accountsSource.contains(QString("\"") + name + "\""), name);
        }
        QFile settingsFile("qml/pages/SettingsPage.qml");
        if (!settingsFile.exists()) settingsFile.setFileName("../../qml/pages/SettingsPage.qml");
        QVERIFY(settingsFile.open(QIODevice::ReadOnly));
        const QString settingsSource = QString::fromUtf8(settingsFile.readAll());
        for (const char *name : {"page-settings", "appearanceCard", "sourceCard", "proxyCard",
                                 "downloadCard", "windowCard", "javaCard", "renderCard",
                                 "reopenOnboardingButton", "saveProxyButton", "lowFootprintCheck"}) {
            QVERIFY2(settingsSource.contains(QString("\"") + name + "\""), name);
        }
        QFile modsFile("qml/pages/ModsPage.qml");
        if (!modsFile.exists()) modsFile.setFileName("../../qml/pages/ModsPage.qml");
        QVERIFY(modsFile.open(QIODevice::ReadOnly));
        const QString modsSource = QString::fromUtf8(modsFile.readAll());
        for (const char *name : {"page-mods", "modsEmptyCard", "instanceCombo", "queryButton",
                                 "startModsButton", "previewCard", "resultCard", "modFileDialog"}) {
            QVERIFY2(modsSource.contains(QString("\"") + name + "\""), name);
        }

        // 首页/实例页/下载页：关键 objectName 与「检查区已移除、整合包导入已接入」约束。
        const auto readPage = [](const QString &name) {
            QString path = "qml/pages/" + name;
            if (!QFileInfo::exists(path)) path = "../../qml/pages/" + name;
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) return QString();
            return QString::fromUtf8(file.readAll());
        };
        const QString homeSource = readPage("HomePage.qml");
        QVERIFY(!homeSource.isEmpty());
        for (const char *name : {"page-home", "launchButton", "homeInstanceCombo", "homeEmptyState", "homeIdentity",
                                 "openPackImportButton", "homeEmptyPackButton", "openImportButton",
                                 "copyDiagnosticsButton", "diagnosticsText", "launchFailureReason", "launchSuggestion",
                                 "openAccountsButton", "openInstanceFolderButton"}) {
            QVERIFY2(homeSource.contains(QString("\"") + name + "\""), name);
        }
        for (const char *gone : {"checkButton", "homeBadge", "gamePathField", "javaPathField", "issuesToggleButton", "homeVersionInfo", "homeJavaInfo"}) {
            QVERIFY2(!homeSource.contains(QString("\"") + gone + "\""), gone);
        }
        QVERIFY(homeSource.contains("GameDirectoryBar"));
        QVERIFY(homeSource.contains("openNewInstanceWindow"));

        const QString instancesSource = readPage("InstancesPage.qml");
        QVERIFY(!instancesSource.isEmpty());
        for (const char *name : {"page-instances", "addInstanceButton", "importButton", "instancesList",
                                 "launchInstanceButton", "deleteInstanceButton", "openFolderButton",
                                 "deleteInstanceDialog", "emptyAddInstanceButton", "emptyDownloadButton"}) {
            QVERIFY2(instancesSource.contains(QString("\"") + name + "\""), name);
        }
        // 单击选中、双击/管理按钮打开实例管理；右下角启动调用 launchInstance(id)；不再有页内检查/新建表单。
        QVERIFY(instancesSource.contains("launchInstance(id)") || instancesSource.contains("launchInstance(page.selectedId)"));
        QVERIFY(instancesSource.contains("openInstanceWindow"));
        QVERIFY(instancesSource.contains("handleRowClick"));
        for (const char *gone : {"checkButton", "createInstanceButton", "newInstanceNameField", "selectInstanceButton", "instancesCurrentJava"}) {
            QVERIFY2(!instancesSource.contains(QString("\"") + gone + "\""), gone);
        }

        const QString downloadSource = readPage("DownloadPage.qml");
        QVERIFY(!downloadSource.isEmpty());
        QVERIFY(downloadSource.contains("key: \"modpacks\""));
        // 卡片文案不写死汉字：通过 qsTrId 引用简中底包稳定键；实际渲染中文由下方独立加载测试核对。
        QVERIFY(downloadSource.contains("qsTrId("));
        QVERIFY2(!downloadSource.contains("\"导入整合包\""), "DownloadPage.qml 仍把「导入整合包」写死在源码里");
        QVERIFY(downloadSource.contains("openNewInstanceWindow"));

        // 独立窗口（主窗口按需创建）：同样遵循主题语义色、无写死颜色/持续动画，并提供生命周期入口。
        const auto readDialog = [](const QString &name) {
            QString path = "qml/dialogs/" + name;
            if (!QFileInfo::exists(path)) path = "../../qml/dialogs/" + name;
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) return QString();
            return QString::fromUtf8(file.readAll());
        };
        const QString wizardSource = readDialog("NewInstanceWindow.qml");
        QVERIFY(!wizardSource.isEmpty());
        QVERIFY(wizardSource.contains("QQC2.ApplicationWindow"));
        QVERIFY(wizardSource.contains("property string initialTab"));
        QVERIFY(wizardSource.contains("function open("));
        QVERIFY(wizardSource.contains("function setTab("));
        QVERIFY(wizardSource.contains("\"newInstanceWindow\""));
        QVERIFY(wizardSource.contains("typeof creator") && wizardSource.contains("typeof packs"));
        QVERIFY(wizardSource.contains("Kirigami.Theme."));
        const QString manageSource = readDialog("InstanceWindow.qml");
        QVERIFY(!manageSource.isEmpty());
        QVERIFY(manageSource.contains("QQC2.ApplicationWindow"));
        QVERIFY(manageSource.contains("required property string instanceId"));
        QVERIFY(manageSource.contains("\"instanceWindow\""));
        QVERIFY(manageSource.contains("typeof instances") && manageSource.contains("typeof instanceFiles"));
        QVERIFY(manageSource.contains("instanceDetails") && manageSource.contains("launchInstance"));
        QVERIFY(manageSource.contains("Kirigami.Theme."));
        for (const QString &source : {wizardSource, manageSource}) {
            const QRegularExpression hexColor("#[0-9a-fA-F]{6}\\b");
            QVERIFY2(!hexColor.match(source).hasMatch(), "窗口 QML 含写死颜色");
            QVERIFY2(!source.contains("Qt.rgba"), "窗口 QML 含 Qt.rgba");
            QVERIFY2(!source.contains("console.log"), "窗口 QML 含 console.log");
            QVERIFY2(!source.contains("NumberAnimation") && !source.contains("Behavior on"), "窗口 QML 含持续动画");
        }
    }

    // 下载页「其他下载」卡片文案来自简中底包稳定键：生产 QML 用 qsTrId 引用而不写死汉字，
    // 真实独立加载后在默认 zh_CN 下渲染出原中文。整壳渲染另由 tst_qmlshell 覆盖，这里是页面级锁。
    void downloadPageOtherCardsUseTranslatedKeysAndRenderChinese()
    {
        const QStringList importPackKeys = baseLanguageKeysForValue(QStringLiteral("导入整合包"));
        const QStringList modpacksKeys = baseLanguageKeysForValue(QStringLiteral("整合包"));
        QVERIFY2(!importPackKeys.isEmpty(), "简中底包缺少「导入整合包」的稳定键");
        QVERIFY2(!modpacksKeys.isEmpty(), "简中底包缺少「整合包」的稳定键");

        QString path = "qml/pages/DownloadPage.qml";
        if (!QFileInfo::exists(path)) path = "../../qml/pages/DownloadPage.qml";
        QFile file(path);
        QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(path));
        const QString source = QString::fromUtf8(file.readAll());
        QVERIFY2(!source.contains("\"导入整合包\""), "DownloadPage.qml 仍把「导入整合包」写死在源码里");
        const auto usesAnyKey = [&source](const QStringList &keys) {
            for (const QString &key : keys) {
                if (source.contains(QStringLiteral("qsTrId(\"%1\")").arg(key))) return true;
            }
            return false;
        };
        QVERIFY2(usesAnyKey(importPackKeys),
                 qPrintable(QStringLiteral("DownloadPage.qml 未用 qsTrId 引用「导入整合包」稳定键：%1").arg(importPackKeys.join(","))));
        QVERIFY2(usesAnyKey(modpacksKeys),
                 qPrintable(QStringLiteral("DownloadPage.qml 未用 qsTrId 引用「整合包」稳定键：%1").arg(modpacksKeys.join(","))));

        QQmlApplicationEngine engine;
        QObject *root = openPage(engine, "qrc:/pages/DownloadPage.qml", "page-download");
        QVERIFY2(root, "DownloadPage.qml failed to load");
        QTRY_COMPARE(textOf(root, "otherDownloadName_modpacks"), QStringLiteral("整合包"));
        QTRY_COMPARE(textOf(root, "otherDownloadHint_modpacks"), QStringLiteral("导入整合包"));
    }

    void appearanceChangesExistingControls()
    {
        for (const QString &name : {QString("BreezeDark"), QString("BreezeLight")}) {
            if (QStandardPaths::locate(QStandardPaths::GenericDataLocation,
                                       "color-schemes/" + name + ".colors").isEmpty())
                QSKIP("Breeze color schemes not installed");
        }
        // 独立进程模拟真实启动，避免不同 QQmlEngine 之间复用 Kirigami 单例。
        if (!qEnvironmentVariableIsSet("LAUNCHER_THEME_TEST_CHILD")) {
            QTemporaryDir config;
            QVERIFY(config.isValid());
            const auto dark = QStandardPaths::locate(QStandardPaths::GenericDataLocation,
                                                     "color-schemes/BreezeDark.colors");
            QVERIFY(QFile::copy(dark, config.filePath("kdeglobals")));
            auto env = QProcessEnvironment::systemEnvironment();
            env.insert("XDG_CONFIG_HOME", config.path());
            env.insert("LAUNCHER_THEME_TEST_CHILD", "1");
            QProcess child;
            child.setProcessEnvironment(env);
            child.setProcessChannelMode(QProcess::MergedChannels);
            child.start(QCoreApplication::applicationFilePath(), {QTest::currentTestFunction()});
            QVERIFY(child.waitForFinished());
            QVERIFY2(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0,
                     child.readAll().constData());
            return;
        }
        kde_theme::applyDesktopIntegration(qGuiApp);
        const auto reset = qScopeGuard([] { kde_theme::applyAppearanceOverride("system"); });
        const auto original = QGuiApplication::palette();
        kde_theme::applyAppearanceOverride("light"); // 启动时先应用，再创建 QML
        QQmlApplicationEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"QML(
import QtQuick
import QtQuick.Controls
import org.kde.kirigami as K
ApplicationWindow {
    width: 320; height: 240
    Rectangle { id: side; color: K.Theme.backgroundColor
        Text { id: title; text: "Title"; color: K.Theme.textColor }
    }
    TextField { id: field; text: "Text" }
    Button { id: button; text: "Button" }
    property color sidebar: side.color
    property color heading: title.color
    property color inputText: field.color
    property color base: field.palette.base
    property color buttonText: button.palette.buttonText
    property color buttonBg: button.palette.button
}
)QML", QUrl());
        QScopedPointer<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));
        const auto contrast = [&](const char *text, const char *background, bool dark) {
            const QColor fg = window->property(text).value<QColor>();
            const QColor bg = window->property(background).value<QColor>();
            return fg.isValid() && bg.isValid()
                && (fg.lightness() - bg.lightness()) * (dark ? 1 : -1) > 100;
        };
        const auto verifyColors = [&](bool dark) {
            QTRY_VERIFY(contrast("heading", "sidebar", dark));
            QTRY_VERIFY(contrast("heading", "color", dark));
            QTRY_VERIFY(contrast("inputText", "base", dark));
            QTRY_VERIFY(contrast("buttonText", "buttonBg", dark));
        };
        verifyColors(false);
        kde_theme::applyAppearanceOverride("dark");
        verifyColors(true);
        kde_theme::applyAppearanceOverride("light");
        verifyColors(false);
        kde_theme::applyAppearanceOverride("system");
        QTRY_COMPARE(QGuiApplication::palette(), original);
        QTRY_COMPARE(window->property("color").value<QColor>(), original.window().color());
        verifyColors(true);
    }
};

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    // 固定系统语言为简体中文，避免宿主 LC_MESSAGES 使“系统语言默认”落到 en_US。
    qputenv("LC_ALL", "zh_CN.UTF-8");
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName("laoqijun");
    QCoreApplication::setApplicationName("tst_qmlpages");
    QmlPagesTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_qmlpages.moc"
