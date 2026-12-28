#include "settingscontroller.h"

#include "appcontroller.h"
#include "download.h"
#include "downloadsupport.h"
#include "onboarding.h"
#include "theme.h"
#include "windowpolicy.h"

#include <QGuiApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

namespace {

// 每个用例独立的 HOME 与 XDG_DATA_HOME：不读取也不写入开发者的真实设置与凭据。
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

QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return file.write(bytes) == bytes.size();
}

QString appDataPath(const QString &name)
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/" + name;
}

QJsonObject readJson(const QString &path)
{
    const auto document = QJsonDocument::fromJson(readFile(path));
    return document.isObject() ? document.object() : QJsonObject{};
}

} // namespace

class SettingsControllerTests : public QObject {
    Q_OBJECT

private slots:
    void init()
    {
        qunsetenv("LAUNCHER_SOURCE");
        // 主题覆盖是进程级状态：每个用例从跟随系统开始。
        kde_theme::applyAppearanceOverride("system");
    }

    void cleanup()
    {
        kde_theme::applyAppearanceOverride("system");
    }

    // 外观：立即写入 setup.json 并调用外观应用；system 不覆盖。
    void appearancePersistsAndApplies()
    {
        TempHome home;
        SettingsController settings;
        QSignalSpy appearanceSpy(&settings, &SettingsController::appearanceChanged);
        QSignalSpy changedSpy(&settings, &SettingsController::changed);
        QCOMPARE(settings.appearance(), QString("system"));
        QCOMPARE(settings.errorText(), QString());

        settings.setAppearance("dark");
        QCOMPARE(settings.appearance(), QString("dark"));
        QCOMPARE(loadOnboardingSettings().appearance, QString("dark"));
        QCOMPARE(kde_theme::colorSchemeName(), QString("Breeze Dark"));
        QCOMPARE(settings.colorSchemeName(), QString("Breeze Dark"));
        QCOMPARE(settings.darkScheme(), true);
        QCOMPARE(settings.lastSection(), QString("appearance"));
        QVERIFY(settings.statusText().contains("已保存"));
        QVERIFY(settings.statusText().contains("深色"));
        QCOMPARE(settings.errorText(), QString());
        QCOMPARE(appearanceSpy.count(), 1);
        QVERIFY(changedSpy.count() >= 1);

        settings.setAppearance("light");
        QCOMPARE(loadOnboardingSettings().appearance, QString("light"));
        QCOMPARE(kde_theme::colorSchemeName(), QString("Breeze Light"));
        QCOMPARE(settings.colorSchemeName(), QString("Breeze Light"));
        QCOMPARE(settings.darkScheme(), false);
        QCOMPARE(appearanceSpy.count(), 2);

        settings.setAppearance("system");
        QCOMPARE(loadOnboardingSettings().appearance, QString("system"));
        QCOMPARE(appearanceSpy.count(), 3);

        // 非法值不写入、不改状态、给出错误提示。
        settings.setAppearance("neon");
        QCOMPARE(settings.appearance(), QString("system"));
        QCOMPARE(loadOnboardingSettings().appearance, QString("system"));
        QVERIFY(settings.errorText().contains("外观"));
        QCOMPARE(settings.statusText(), QString());
        QCOMPARE(appearanceSpy.count(), 3);
    }

    // 外观写入 setup.json 保留引导写入的其它字段，不覆盖整个文件。
    void appearanceSavesWithoutClobberingOtherSetupFields()
    {
        TempHome home;
        OnboardingSettings setup = loadOnboardingSettings();
        setup.completed = true;
        setup.javaPath = "/opt/jdk-17/bin/java";
        setup.minMemoryMb = 1024;
        setup.maxMemoryMb = 4096;
        setup.autoDetectJava = false;
        setup.downloadSourceMode = 2;
        setup.proxyMode = 1;
        setup.loggedIn = true;
        QString error;
        QVERIFY2(saveOnboardingSettings(setup, &error), qPrintable(error));

        SettingsController settings;
        QCOMPARE(settings.appearance(), QString("system"));
        QCOMPARE(settings.javaPath(), QString("/opt/jdk-17/bin/java"));
        QCOMPARE(settings.autoDetectJava(), false);
        QCOMPARE(settings.downloadSourceMode(), 2);
        QCOMPARE(settings.proxyMode(), 1);

        settings.setAppearance("dark");
        const auto saved = loadOnboardingSettings();
        QCOMPARE(saved.appearance, QString("dark"));
        QCOMPARE(saved.completed, true);
        QCOMPARE(saved.javaPath, QString("/opt/jdk-17/bin/java"));
        QCOMPARE(saved.minMemoryMb, 1024);
        QCOMPARE(saved.maxMemoryMb, 4096);
        QCOMPARE(saved.autoDetectJava, false);
        QCOMPARE(saved.downloadSourceMode, 2);
        QCOMPARE(saved.proxyMode, 1);
        QCOMPARE(saved.loggedIn, true);
    }

    // 下载源：写 source.json，立即发 sourcePolicyChanged 与说明文案。
    void sourceModePersistsAndPolicyFollows()
    {
        TempHome home;
        SettingsController settings;
        QSignalSpy modeSpy(&settings, &SettingsController::sourceModeChanged);
        QSignalSpy policySpy(&settings, &SettingsController::sourcePolicyChanged);
        QCOMPARE(settings.downloadSourceMode(), 0);
        QVERIFY(settings.sourceModeName().contains("自动"));
        QVERIFY(settings.sourceModeName().contains("官方源"));
        QVERIFY(settings.sourceDescription().contains("自动"));
        QVERIFY(settings.sourceDescription().contains("当前首选"));
        QCOMPARE(settings.sourcePreferredName(), QString("官方源"));

        settings.setDownloadSourceMode(1);
        QCOMPARE(settings.downloadSourceMode(), 1);
        QCOMPARE(SourcePreferenceStore().mode(), DownloadSourceMode::OfficialOnly);
        QCOMPARE(SourcePreferenceStore().hasSavedChoice(), true);
        QCOMPARE(settings.downloadSourceMode(), 1);
        QVERIFY(settings.sourceModeName().contains("仅官方源"));
        QVERIFY(settings.sourceDescription().contains("仅官方源"));
        QVERIFY(settings.sourceDescription().contains("不会自动改用 BMCLAPI"));
        QCOMPARE(settings.sourcePolicy().mode, DownloadSourceMode::OfficialOnly);
        QCOMPARE(settings.sourcePolicy().preferred, DownloadSource::Official);
        QCOMPARE(settings.lastSection(), QString("source"));
        QVERIFY(settings.statusText().contains("已保存"));
        QVERIFY(settings.errorText().isEmpty());
        QVERIFY(modeSpy.count() >= 1);
        QVERIFY(policySpy.count() >= 1);
        QCOMPARE(policySpy.last().at(0).value<DownloadSourcePolicy>().mode,
                 DownloadSourceMode::OfficialOnly);

        settings.setDownloadSourceMode(2);
        QCOMPARE(SourcePreferenceStore().mode(), DownloadSourceMode::BmclApiOnly);
        QVERIFY(settings.sourceModeName().contains("BMCLAPI"));
        QVERIFY(settings.sourceDescription().contains("BMCLAPI 不提供"));
        QCOMPARE(settings.sourcePolicy().preferred, DownloadSource::BmclApi);

        settings.setDownloadSourceMode(0);
        QCOMPARE(SourcePreferenceStore().mode(), DownloadSourceMode::Auto);
        QVERIFY(settings.sourceModeName().contains("自动"));
        QCOMPARE(settings.sourcePolicy().mode, DownloadSourceMode::Auto);

        // 主程序启动测速后的首选来源注入：自动模式名称与说明随之更新。
        settings.setPreferredSource(DownloadSource::BmclApi);
        QCOMPARE(settings.sourcePreferredName(), QString("BMCLAPI"));
        QVERIFY(settings.sourceModeName().contains("BMCLAPI"));
        QVERIFY(settings.sourceDescription().contains("BMCLAPI"));
        QCOMPARE(settings.sourcePolicy().preferred, DownloadSource::BmclApi);

        // 非法值：不覆盖已保存的选择，给出错误。
        settings.setDownloadSourceMode(9);
        QCOMPARE(settings.downloadSourceMode(), 0);
        QCOMPARE(SourcePreferenceStore().mode(), DownloadSourceMode::Auto);
        QVERIFY(settings.errorText().contains("下载源"));
    }

    // 没有 source.json 时沿用引导写入 setup.json 的 downloadSourceMode；有显式选择时以 source.json 为准。
    void sourceFallsBackToOnboardingSetup()
    {
        TempHome home;
        OnboardingSettings setup = loadOnboardingSettings();
        setup.downloadSourceMode = 2;
        QString error;
        QVERIFY(saveOnboardingSettings(setup, &error));
        {
            SettingsController settings;
            QCOMPARE(settings.downloadSourceMode(), 2);
            QVERIFY(settings.sourceModeName().contains("BMCLAPI"));
        }
        SourcePreferenceStore store;
        QVERIFY(store.save(DownloadSourceMode::OfficialOnly, &error));
        {
            SettingsController settings;
            QCOMPARE(settings.downloadSourceMode(), 1);
            QVERIFY(settings.sourceModeName().contains("仅官方源"));
        }
    }

    // 代理：密码不回显/不写状态与描述；留空保持；显式清除；校验与错误恢复。
    void proxySaveKeepsClearsAndRedactsPassword()
    {
        TempHome home;
        SettingsController settings;
        const QString secret = "SecretProxy_42";
        QCOMPARE(settings.proxyMode(), 0);
        QCOMPARE(settings.hasSavedProxyCredentials(), false);
        QCOMPARE(settings.proxyDescription(), QString("跟随系统代理"));

        // 不完整配置：拒绝保存，不写入 proxy.json，保留原设置。
        QCOMPARE(settings.saveProxy(2, "", 0, "", "", false), false);
        QVERIFY(settings.errorText().contains("主机"));
        QVERIFY(settings.statusText().isEmpty());
        QCOMPARE(QFileInfo::exists(launcherProxyConfigPath()), false);
        QCOMPARE(settings.proxyMode(), 0);

        // 保存 HTTP 代理 + 认证：密码进入 proxy.json，不出现在描述/状态/错误里。
        QVERIFY(settings.saveProxy(2, " 127.0.0.1 ", 8080, " alice ", secret, false));
        QCOMPARE(settings.proxyMode(), 2);
        QCOMPARE(settings.proxyHost(), QString("127.0.0.1"));
        QCOMPARE(settings.proxyPort(), 8080);
        QCOMPARE(settings.proxyUser(), QString("alice"));
        QCOMPARE(settings.hasSavedProxyCredentials(), true);
        QCOMPARE(settings.proxyDescription(), QString("HTTP 代理 127.0.0.1:8080（需认证）"));
        QVERIFY(!settings.proxyDescription().contains(secret));
        QVERIFY(settings.statusText().contains("已保存"));
        QVERIFY(!settings.statusText().contains(secret));
        QVERIFY(settings.errorText().isEmpty());
        QVERIFY(!settings.lastSection().isEmpty());
        QCOMPARE(settings.lastSection(), QString("proxy"));
        auto loaded = loadLauncherProxyConfig();
        QCOMPARE(loaded.mode, LauncherProxyMode::Http);
        QCOMPARE(loaded.host, QString("127.0.0.1"));
        QCOMPARE(loaded.port, 8080);
        QCOMPARE(loaded.user, QString("alice"));
        QVERIFY(loaded.configured());
        QCOMPARE(loaded.redactedDescription(), QString("HTTP 代理 127.0.0.1:8080（需认证）"));
        QVERIFY(!loaded.redactedDescription().contains(secret));

        // 密码留空 = 保持已保存的密码；主机/端口/用户名更新。
        QVERIFY(settings.saveProxy(3, "proxy.local", 1080, "bob", "", false));
        loaded = loadLauncherProxyConfig();
        QCOMPARE(loaded.mode, LauncherProxyMode::Socks5);
        QCOMPARE(loaded.host, QString("proxy.local"));
        QCOMPARE(loaded.port, 1080);
        QCOMPARE(loaded.user, QString("bob"));
        QCOMPARE(loaded.密码, secret);
        QCOMPARE(settings.hasSavedProxyCredentials(), true);
        QVERIFY(settings.proxyDescription().contains("SOCKS5"));
        QVERIFY(!settings.proxyDescription().contains(secret));

        // 显式清除：密码清空，其他字段保留；hasSavedProxyCredentials 变为 false。
        QVERIFY(settings.saveProxy(3, "proxy.local", 1080, "", "", true));
        loaded = loadLauncherProxyConfig();
        QVERIFY(loaded.密码.isEmpty());
        QVERIFY(loaded.user.isEmpty());
        QCOMPARE(settings.hasSavedProxyCredentials(), false);
        QVERIFY(!settings.proxyDescription().contains("需认证"));

        // 新密码替换旧密码。
        QVERIFY(settings.saveProxy(3, "proxy.local", 1080, "bob", "SecondSecret_7", false));
        QCOMPARE(loadLauncherProxyConfig().密码, QString("SecondSecret_7"));
        QVERIFY(!settings.statusText().contains("SecondSecret_7"));
        QVERIFY(!settings.proxyDescription().contains("SecondSecret_7"));

        // 端口越界：拒绝且不覆盖已保存配置。
        QCOMPARE(settings.saveProxy(2, "127.0.0.1", 70000, "bob", "ThirdSecret", false), false);
        QVERIFY(settings.errorText().contains("端口"));
        QCOMPARE(loadLauncherProxyConfig().mode, LauncherProxyMode::Socks5);
        QCOMPARE(loadLauncherProxyConfig().host, QString("proxy.local"));
        QCOMPARE(loadLauncherProxyConfig().密码, QString("SecondSecret_7"));

        // 成功保存后清除错误提示。
        QVERIFY(settings.saveProxy(1, "", 0, "", "", false));
        QCOMPARE(settings.errorText(), QString());
        QVERIFY(settings.statusText().contains("已保存"));
        QCOMPARE(loadLauncherProxyConfig().mode, LauncherProxyMode::Direct);
        QCOMPARE(settings.proxyDescription(), QString("不使用代理"));
    }

    // 切换代理模式立即保存，但保留已保存的地址与密码；从 setup.json 回落也支持。
    void proxyModeSwitchPersistsAndKeepsAddress()
    {
        TempHome home;
        OnboardingSettings setup = loadOnboardingSettings();
        setup.proxyMode = 1;
        QString error;
        QVERIFY(saveOnboardingSettings(setup, &error));
        {
            // 没有 proxy.json：沿用引导写入的 proxyMode。
            SettingsController settings;
            QCOMPARE(settings.proxyMode(), 1);
            QCOMPARE(settings.proxyDescription(), QString("不使用代理"));
            settings.setProxyMode(2);
            QCOMPARE(settings.proxyMode(), 2);
            QCOMPARE(settings.proxyDescription(), QString("代理配置不完整"));
            QVERIFY(QFileInfo::exists(launcherProxyConfigPath()));
            QCOMPARE(loadLauncherProxyConfig().mode, LauncherProxyMode::Http);
            QVERIFY(settings.statusText().contains("已保存"));
            QCOMPARE(settings.errorText(), QString());
        }
        {
            SettingsController settings;
            QVERIFY(settings.saveProxy(2, "127.0.0.1", 8888, "", "", false));
            // 切到直连只改模式，地址与密码仍保留在 proxy.json，便于再次切回。
            settings.setProxyMode(1);
            const auto loaded = loadLauncherProxyConfig();
            QCOMPARE(loaded.mode, LauncherProxyMode::Direct);
            QCOMPARE(loaded.host, QString("127.0.0.1"));
            QCOMPARE(loaded.port, 8888);
            settings.setProxyMode(9);
            QVERIFY(settings.errorText().contains("代理模式"));
            QCOMPARE(settings.proxyMode(), 1);
        }
    }

    // 下载档位与限速：写 download.json，校验非法值与限速下限。
    void downloadTuningPersistsAndValidates()
    {
        TempHome home;
        SettingsController settings;
        QSignalSpy profileSpy(&settings, &SettingsController::downloadProfileChanged);
        QSignalSpy rateSpy(&settings, &SettingsController::rateLimitChanged);
        QSignalSpy tuningSpy(&settings, &SettingsController::downloadTuningChanged);
        QCOMPARE(settings.downloadProfile(), QString("balanced"));
        QCOMPARE(settings.downloadProfileName(), QString("平衡"));
        QCOMPARE(settings.rateLimitKBps(), 0);

        settings.setDownloadProfile("low-footprint");
        QCOMPARE(settings.downloadProfile(), QString("low-footprint"));
        QCOMPARE(settings.downloadProfileName(), QString("低占用"));
        DownloadTuningStore store;
        QCOMPARE(store.tuning().profile, DownloadProfile::LowFootprint);
        QCOMPARE(store.tuning().rateLimitKBps, 0);
        QVERIFY(settings.statusText().contains("低占用"));
        QVERIFY(settings.errorText().isEmpty());
        QCOMPARE(settings.lastSection(), QString("download"));
        QVERIFY(profileSpy.count() >= 1);
        QVERIFY(tuningSpy.count() >= 1);

        settings.setRateLimitKBps(256);
        QCOMPARE(settings.rateLimitKBps(), 256);
        QCOMPARE(DownloadTuningStore().tuning().profile, DownloadProfile::LowFootprint);
        QCOMPARE(DownloadTuningStore().tuning().rateLimitKBps, 256);
        QCOMPARE(settings.downloadTuning().rateLimitKBps, 256);
        QVERIFY(settings.statusText().contains("256"));
        QVERIFY(rateSpy.count() >= 1);

        // 中文名与键名都接受。
        settings.setDownloadProfile("高速");
        QCOMPARE(settings.downloadProfile(), QString("fast"));
        QCOMPARE(DownloadTuningStore().tuning().profile, DownloadProfile::Fast);
        settings.setDownloadProfile("balanced");
        QCOMPARE(DownloadTuningStore().tuning().profile, DownloadProfile::Balanced);
        QCOMPARE(DownloadTuningStore().tuning().rateLimitKBps, 256);

        // 非法档位不覆盖已有文件。
        settings.setDownloadProfile("turbo");
        QVERIFY(settings.errorText().contains("档位"));
        QCOMPARE(settings.downloadProfile(), QString("balanced"));
        QCOMPARE(DownloadTuningStore().tuning().profile, DownloadProfile::Balanced);

        // 负数限速归零（不限速）。
        settings.setRateLimitKBps(-5);
        QCOMPARE(settings.rateLimitKBps(), 0);
        QCOMPARE(DownloadTuningStore().tuning().rateLimitKBps, 0);
        QVERIFY(settings.statusText().contains("不限速"));

        // 新实例读取持久化结果。
        settings.setDownloadProfile("fast");
        settings.setRateLimitKBps(128);
        {
            SettingsController restarted;
            QCOMPARE(restarted.downloadProfile(), QString("fast"));
            QCOMPARE(restarted.downloadProfileName(), QString("高速"));
            QCOMPARE(restarted.rateLimitKBps(), 128);
        }
    }

    // 窗口行为：写 window.json 并发出信号；非法值不覆盖。
    void windowPreferencePersists()
    {
        TempHome home;
        SettingsController settings;
        QSignalSpy spy(&settings, &SettingsController::windowPreferenceChanged);
        QCOMPARE(settings.windowPreference(), 0);
        QCOMPARE(settings.windowPreferenceName(), QString("保持原样"));

        settings.setWindowPreference(1);
        QCOMPARE(settings.windowPreference(), 1);
        QCOMPARE(WindowSettings().preference(), WindowPreference::HideUntilExit);
        QCOMPARE(settings.windowPreferenceName(), QString("隐藏后恢复"));
        QVERIFY(settings.statusText().contains("已保存"));
        QVERIFY(settings.errorText().isEmpty());
        QCOMPARE(settings.lastSection(), QString("window"));
        QVERIFY(spy.count() >= 1);

        settings.setWindowPreference(2);
        QCOMPARE(WindowSettings().preference(), WindowPreference::QuitOnSuccess);
        QCOMPARE(settings.windowPreferenceName(), QString("完全退出"));

        settings.setWindowPreference(7);
        QVERIFY(settings.errorText().contains("窗口行为"));
        QCOMPARE(settings.windowPreference(), 2);
        QCOMPARE(WindowSettings().preference(), WindowPreference::QuitOnSuccess);

        SettingsController restarted;
        QCOMPARE(restarted.windowPreference(), 2);
        QCOMPARE(restarted.windowPreferenceName(), QString("完全退出"));
    }

    // 关闭时确认：通过 AppController 写入 quit.json，并由 AppController 读取恢复；同步外部修改。
    void confirmOnCloseUsesAppControllerAndPersists()
    {
        TempHome home;
        const QString quitPath = home.dir.filePath("quit.json");
        AppController app(quitPath);
        SettingsController settings;
        settings.setAppController(&app);
        QCOMPARE(settings.confirmOnClose(), true);
        QCOMPARE(app.confirmOnClose(), true);
        QSignalSpy spy(&settings, &SettingsController::confirmOnCloseChanged);

        settings.setConfirmOnClose(false);
        QCOMPARE(settings.confirmOnClose(), false);
        QCOMPARE(app.confirmOnClose(), false);
        QCOMPARE(readJson(quitPath).value("confirmOnClose").toBool(true), false);
        QVERIFY(settings.statusText().contains("已保存"));
        QVERIFY(settings.errorText().isEmpty());
        QCOMPARE(settings.lastSection(), QString("confirm"));
        QVERIFY(spy.count() >= 1);

        // 新 AppController 从 quit.json 恢复，SettingsController 读取并同步。
        AppController restarted(quitPath);
        QCOMPARE(restarted.confirmOnClose(), false);
        SettingsController settings2;
        settings2.setAppController(&restarted);
        QCOMPARE(settings2.confirmOnClose(), false);

        // AppController 从别处被改动时同步到设置页。
        restarted.setConfirmOnClose(true);
        QCOMPARE(settings2.confirmOnClose(), true);
        settings2.setConfirmOnClose(true);
        QCOMPARE(restarted.confirmOnClose(), true);
        QCOMPARE(readJson(quitPath).value("confirmOnClose").toBool(false), true);
    }

    // 没有注入 AppController 时开关仍可切换（仅内存），默认开启。
    void confirmOnCloseWithoutAppController()
    {
        TempHome home;
        SettingsController settings;
        QSignalSpy spy(&settings, &SettingsController::confirmOnCloseChanged);
        QCOMPARE(settings.confirmOnClose(), true);
        settings.setConfirmOnClose(false);
        QCOMPARE(settings.confirmOnClose(), false);
        QCOMPARE(spy.count(), 1);
        QVERIFY(settings.statusText().contains("关闭时确认"));
    }

    // Java 路径与自动检测/自动下载开关写 setup.json，保留其它字段。
    void javaPathAndAutoFlagsPersist()
    {
        TempHome home;
        OnboardingSettings setup = loadOnboardingSettings();
        setup.completed = true;
        setup.appearance = "dark";
        QString error;
        QVERIFY(saveOnboardingSettings(setup, &error));

        SettingsController settings;
        QCOMPARE(settings.javaPath(), QString());
        QCOMPARE(settings.autoDetectJava(), true);
        QCOMPARE(settings.autoDownloadJava(), true);
        QSignalSpy spy(&settings, &SettingsController::javaPathChanged);

        QVERIFY(settings.saveJavaPath("  /opt/jdk-17/bin/java  "));
        QCOMPARE(settings.javaPath(), QString("/opt/jdk-17/bin/java"));
        QCOMPARE(loadOnboardingSettings().javaPath, QString("/opt/jdk-17/bin/java"));
        QCOMPARE(loadOnboardingSettings().completed, true);
        QCOMPARE(loadOnboardingSettings().appearance, QString("dark"));
        QVERIFY(settings.statusText().contains("已保存"));
        QVERIFY(settings.statusText().contains("生效"));
        QVERIFY(settings.errorText().isEmpty());
        QCOMPARE(settings.lastSection(), QString("java"));
        QVERIFY(spy.count() >= 1);

        settings.setAutoDetectJava(false);
        QCOMPARE(settings.autoDetectJava(), false);
        QCOMPARE(loadOnboardingSettings().autoDetectJava, false);
        QVERIFY(settings.statusText().contains("自动检测 Java"));
        settings.setAutoDownloadJava(false);
        QCOMPARE(settings.autoDownloadJava(), false);
        QCOMPARE(loadOnboardingSettings().autoDownloadJava, false);
        // 两个开关不互相覆盖，也不清掉 Java 路径。
        QCOMPARE(loadOnboardingSettings().javaPath, QString("/opt/jdk-17/bin/java"));
        QCOMPARE(loadOnboardingSettings().autoDetectJava, false);

        QVERIFY(settings.saveJavaPath(""));
        QCOMPARE(loadOnboardingSettings().javaPath, QString());
        QVERIFY(settings.statusText().contains("自动检测"));

        SettingsController restarted;
        QCOMPARE(restarted.autoDetectJava(), false);
        QCOMPARE(restarted.autoDownloadJava(), false);
        QCOMPARE(restarted.javaPath(), QString());
    }

    // 省内存为默认值，已保存的硬件选择在重启后保留。
    void lowFootprintRenderPersists()
    {
        TempHome home;
        QVERIFY(lowFootprintRenderPath().endsWith("/render.json"));
        QCOMPARE(lowFootprintRenderPath(),
                 QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/render.json");
        QCOMPARE(loadLowFootprintRender(), true);
        SettingsController settings;
        QCOMPARE(settings.lowFootprintRender(), true);
        QSignalSpy spy(&settings, &SettingsController::lowFootprintChanged);

        settings.setLowFootprintRender(false);
        QCOMPARE(settings.lowFootprintRender(), false);
        QCOMPARE(loadLowFootprintRender(), false);
        QCOMPARE(SettingsController().lowFootprintRender(), false);
        settings.setLowFootprintRender(true);
        QCOMPARE(settings.lowFootprintRender(), true);
        QCOMPARE(loadLowFootprintRender(), true);
        QCOMPARE(readJson(lowFootprintRenderPath()).value("lowFootprint").toBool(false), true);
        QVERIFY(settings.statusText().contains("重启"));
        QVERIFY(settings.errorText().isEmpty());
        QCOMPARE(settings.lastSection(), QString("render"));
        QVERIFY(spy.count() >= 1);

        // 不写入 setup.json / 其它设置文件。
        QCOMPARE(QFileInfo::exists(onboardingSettingsPath()), false);
        QCOMPARE(loadOnboardingSettings().appearance, QString("system"));

        SettingsController restarted;
        QCOMPARE(restarted.lowFootprintRender(), true);
        restarted.setLowFootprintRender(false);
        QCOMPARE(loadLowFootprintRender(), false);
        QVERIFY(restarted.statusText().contains("重启"));

        // 损坏的 render.json 回落到默认 true，不阻止启动。
        QVERIFY(writeFile(lowFootprintRenderPath(), "{broken"));
        QCOMPARE(loadLowFootprintRender(), true);
        SettingsController corrupted;
        QCOMPARE(corrupted.lowFootprintRender(), true);
    }

    // 启动前检查的全局开关：默认开、即时持久化、与自动检测/下载 Java 独立，损坏文件回落默认开。
    void verifySwitchesPersistAndStayIndependent()
    {
        TempHome home;
        SettingsController settings;
        QCOMPARE(settings.verifyGame(), true);
        QCOMPARE(settings.verifyJava(), true);
        QSignalSpy spy(&settings, &SettingsController::checkSettingsChanged);
        settings.setVerifyGame(false);
        QCOMPARE(settings.verifyGame(), false);
        QCOMPARE(settings.verifyJava(), true);
        QVERIFY(settings.statusText().contains(QStringLiteral("完整性")));
        QCOMPARE(settings.lastSection(), QStringLiteral("checks"));
        QCOMPARE(readJson(appDataPath(QStringLiteral("checks.json"))).value(QStringLiteral("verifyGame")).toBool(true), false);
        QCOMPARE(readJson(appDataPath(QStringLiteral("checks.json"))).value(QStringLiteral("verifyJava")).toBool(false), true);
        settings.setVerifyJava(false);
        QCOMPARE(settings.verifyJava(), false);
        QCOMPARE(settings.verifyGame(), false);
        QVERIFY(spy.count() >= 2);
        // Java 自动检测/下载是独立设置：改检查开关不碰它们，改它们不碰检查开关。
        QCOMPARE(settings.autoDetectJava(), true);
        QCOMPARE(settings.autoDownloadJava(), true);
        settings.setAutoDetectJava(false);
        settings.setAutoDownloadJava(false);
        QCOMPARE(settings.verifyGame(), false);
        QCOMPARE(settings.verifyJava(), false);
        QCOMPARE(loadGlobalChecks().verifyGame, false);
        QCOMPARE(loadGlobalChecks().verifyJava, false);
        settings.setVerifyGame(true);
        QCOMPARE(readJson(appDataPath(QStringLiteral("checks.json"))).value(QStringLiteral("verifyGame")).toBool(false), true);
        QCOMPARE(readJson(appDataPath(QStringLiteral("checks.json"))).value(QStringLiteral("verifyJava")).toBool(true), false);
        QCOMPARE(settings.autoDetectJava(), false);
        QCOMPARE(settings.autoDownloadJava(), false);
        SettingsController restarted;
        QCOMPARE(restarted.verifyGame(), true);
        QCOMPARE(restarted.verifyJava(), false);
        QCOMPARE(restarted.autoDetectJava(), false);
        QCOMPARE(restarted.autoDownloadJava(), false);
        // 旧/损坏/未知 schema 的 checks.json 回落到默认两项开启。
        QVERIFY(writeFile(appDataPath(QStringLiteral("checks.json")), "{broken"));
        SettingsController corrupted;
        QCOMPARE(corrupted.verifyGame(), true);
        QCOMPARE(corrupted.verifyJava(), true);
        QVERIFY(writeFile(appDataPath(QStringLiteral("checks.json")),
                          "{\"schema\":99,\"verifyGame\":false,\"verifyJava\":false}"));
        SettingsController wrongSchema;
        QCOMPARE(wrongSchema.verifyGame(), true);
        QCOMPARE(wrongSchema.verifyJava(), true);
        // 外部写入后 refresh 重读。
        QVERIFY(writeFile(appDataPath(QStringLiteral("checks.json")),
                          "{\"schema\":1,\"verifyGame\":false,\"verifyJava\":true}"));
        SettingsController refreshed;
        QCOMPARE(refreshed.verifyGame(), false);
        QCOMPARE(refreshed.verifyJava(), true);
    }

    // 重新运行首次运行引导：只发 onboardingRequested 信号，不直接操作界面。
    void reopenOnboardingEmitsSignal()
    {
        TempHome home;
        SettingsController settings;
        QSignalSpy spy(&settings, &SettingsController::onboardingRequested);
        QSignalSpy changedSpy(&settings, &SettingsController::changed);
        settings.reopenOnboarding();
        QCOMPARE(spy.count(), 1);
        QCOMPARE(changedSpy.count(), 0);
        QVERIFY(settings.statusText().isEmpty());
        QVERIFY(settings.errorText().isEmpty());
    }

    // 外部（引导/手工）写入后 refresh() 全部重读并应用外观。
    void refreshReadsExternalSettings()
    {
        TempHome home;
        SettingsController settings;
        QStringList applied;
        settings.setAppearanceApplier([&applied](const QString &value) {
            applied << value;
            kde_theme::applyAppearanceOverride(value);
        });
        QSignalSpy changedSpy(&settings, &SettingsController::changed);
        QSignalSpy policySpy(&settings, &SettingsController::sourcePolicyChanged);
        QSignalSpy windowSpy(&settings, &SettingsController::windowPreferenceChanged);
        QSignalSpy tuningSpy(&settings, &SettingsController::downloadTuningChanged);

        OnboardingSettings setup = loadOnboardingSettings();
        setup.appearance = "light";
        setup.javaPath = "/usr/lib/jvm/java-21/bin/java";
        setup.autoDetectJava = false;
        setup.downloadSourceMode = 1;
        setup.proxyMode = 2;
        QString error;
        QVERIFY(saveOnboardingSettings(setup, &error));
        SourcePreferenceStore sourceStore;
        QVERIFY(sourceStore.save(DownloadSourceMode::BmclApiOnly, &error));
        DownloadTuningStore tuningStore;
        QVERIFY(tuningStore.save({DownloadProfile::Fast, 512}, &error));
        WindowSettings windowStore;
        QVERIFY(windowStore.save(WindowPreference::HideUntilExit, &error));
        LauncherProxyConfig proxy;
        proxy.mode = LauncherProxyMode::Http;
        proxy.host = "127.0.0.1";
        proxy.port = 3128;
        QVERIFY(saveLauncherProxyConfig(proxy, &error));
        QVERIFY(saveLowFootprintRender(true, &error));

        settings.refresh();
        QCOMPARE(settings.appearance(), QString("light"));
        QCOMPARE(settings.colorSchemeName(), QString("Breeze Light"));
        QVERIFY(applied.contains("light"));
        QCOMPARE(settings.javaPath(), QString("/usr/lib/jvm/java-21/bin/java"));
        QCOMPARE(settings.autoDetectJava(), false);
        QCOMPARE(settings.downloadSourceMode(), 2);
        QVERIFY(settings.sourceModeName().contains("BMCLAPI"));
        QCOMPARE(settings.proxyMode(), 2);
        QCOMPARE(settings.proxyHost(), QString("127.0.0.1"));
        QCOMPARE(settings.proxyPort(), 3128);
        QCOMPARE(settings.downloadProfile(), QString("fast"));
        QCOMPARE(settings.rateLimitKBps(), 512);
        QCOMPARE(settings.windowPreference(), 1);
        QCOMPARE(settings.windowPreferenceName(), QString("隐藏后恢复"));
        QCOMPARE(settings.lowFootprintRender(), true);
        QVERIFY(changedSpy.count() >= 1);
        QVERIFY(policySpy.count() >= 1);
        QVERIFY(windowSpy.count() >= 1);
        QVERIFY(tuningSpy.count() >= 1);
    }
};

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName("laoqijun");
    QCoreApplication::setApplicationName("tst_settingscontroller");
    SettingsControllerTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_settingscontroller.moc"
