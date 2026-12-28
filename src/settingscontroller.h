#pragma once

#include "checksettings.h"
#include "download.h"
#include "downloadsupport.h"
#include "onboarding.h"
#include "windowpolicy.h"

#include <QObject>
#include <QString>
#include <functional>

class AppController;

// 「低占用模式」（软件渲染）的持久化：应用数据目录 render.json 的 lowFootprint 键，默认 true。
// main.cpp 在创建 QML 引擎/窗口前调用 loadLowFootprintRender()，为 true 时把 Qt Quick 后端切到
// 软件渲染（重启生效）。
QString lowFootprintRenderPath();
bool loadLowFootprintRender();
bool saveLowFootprintRender(bool enabled, QString *error = nullptr);

// 设置控制器（工单 06）：把首页「详细设置」的外观、下载源、代理、下载档位/限速、窗口行为、
// 关闭时确认、Java 路径与低占用模式统一为可绑定的 QObject；每项改动立即写入各自的持久化文件
// （setup.json / source.json / proxy.json / download.json / window.json / quit.json / render.json）。
//
// 约定：
//  - 代理密码只存在于内存与 proxy.json，不暴露为 QML 属性、不写日志/状态文案；
//    saveProxy() 密码留空表示保持原值，只有显式 clearPassword 才清空。
//  - 设置变更后除各自信号外还发 changed()；sourcePolicyChanged()/downloadTuningChanged()
//    供 main.cpp 同步给 DownloadController/ModsController；windowPreferenceChanged() 供
//    InstancesController 重载窗口行为；confirmOnClose 直接写入注入的 AppController（自己持久化）。
//  - 不阻塞 UI、不访问网络；自动模式的「当前首选」由 main.cpp 启动测速后通过
//    setPreferredSource() 注入（默认取 LAUNCHER_SOURCE 环境变量），未注入时不做现场测速。
class SettingsController : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString appearance READ appearance WRITE setAppearance NOTIFY appearanceChanged)
    Q_PROPERTY(QString colorSchemeName READ colorSchemeName NOTIFY colorSchemeChanged)
    Q_PROPERTY(bool darkScheme READ darkScheme NOTIFY colorSchemeChanged)
    Q_PROPERTY(int downloadSourceMode READ downloadSourceMode WRITE setDownloadSourceMode NOTIFY sourceModeChanged)
    Q_PROPERTY(QString sourceModeName READ sourceModeName NOTIFY sourceModeChanged)
    Q_PROPERTY(QString sourcePreferredName READ sourcePreferredName NOTIFY sourceModeChanged)
    Q_PROPERTY(QString sourceDescription READ sourceDescription NOTIFY sourceModeChanged)
    Q_PROPERTY(int proxyMode READ proxyMode WRITE setProxyMode NOTIFY proxyChanged)
    Q_PROPERTY(QString proxyModeName READ proxyModeName NOTIFY proxyChanged)
    Q_PROPERTY(QString proxyHost READ proxyHost NOTIFY proxyChanged)
    Q_PROPERTY(int proxyPort READ proxyPort NOTIFY proxyChanged)
    Q_PROPERTY(QString proxyUser READ proxyUser NOTIFY proxyChanged)
    Q_PROPERTY(bool hasSavedProxyCredentials READ hasSavedProxyCredentials NOTIFY proxyChanged)
    Q_PROPERTY(QString proxyDescription READ proxyDescription NOTIFY proxyChanged)
    Q_PROPERTY(QString downloadProfile READ downloadProfile WRITE setDownloadProfile NOTIFY downloadProfileChanged)
    Q_PROPERTY(QString downloadProfileName READ downloadProfileName NOTIFY downloadProfileChanged)
    Q_PROPERTY(int rateLimitKBps READ rateLimitKBps WRITE setRateLimitKBps NOTIFY rateLimitChanged)
    Q_PROPERTY(int windowPreference READ windowPreference WRITE setWindowPreference NOTIFY windowPreferenceChanged)
    Q_PROPERTY(QString windowPreferenceName READ windowPreferenceName NOTIFY windowPreferenceChanged)
    Q_PROPERTY(bool confirmOnClose READ confirmOnClose WRITE setConfirmOnClose NOTIFY confirmOnCloseChanged)
    Q_PROPERTY(QString javaPath READ javaPath NOTIFY javaPathChanged)
    Q_PROPERTY(bool autoDetectJava READ autoDetectJava WRITE setAutoDetectJava NOTIFY javaPathChanged)
    Q_PROPERTY(bool autoDownloadJava READ autoDownloadJava WRITE setAutoDownloadJava NOTIFY javaPathChanged)
    // 启动前检查的全局总开关（checks.json，默认两项开启）；与自动检测/下载 Java 独立。
    Q_PROPERTY(bool verifyGame READ verifyGame WRITE setVerifyGame NOTIFY checkSettingsChanged)
    Q_PROPERTY(bool verifyJava READ verifyJava WRITE setVerifyJava NOTIFY checkSettingsChanged)
    Q_PROPERTY(bool lowFootprintRender READ lowFootprintRender WRITE setLowFootprintRender NOTIFY lowFootprintChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusChanged)
    Q_PROPERTY(QString errorText READ errorText NOTIFY statusChanged)
    Q_PROPERTY(QString lastSection READ lastSection NOTIFY statusChanged)

public:
    explicit SettingsController(QObject *parent = nullptr);

    // 关闭时确认由 AppController 持有并持久化到 quit.json；需在 AppController 之后创建本控制器。
    void setAppController(AppController *app);
    AppController *appController() const { return m_app; }
    // 自动模式下当前首选来源（main.cpp 启动测速结果）；默认 downloadSourceFromEnvironment()。
    void setPreferredSource(DownloadSource preferred);
    DownloadSource preferredSource() const { return m_preferred; }
    // 测试接缝：外观应用，默认调用 kde_theme::applyAppearanceOverride。
    void setAppearanceApplier(std::function<void(const QString &)> applier);

    QString appearance() const { return m_appearance; }
    QString colorSchemeName() const { return m_colorSchemeName; }
    bool darkScheme() const { return m_darkScheme; }
    int downloadSourceMode() const { return int(m_sourceMode); }
    QString sourceModeName() const;
    QString sourcePreferredName() const;
    QString sourceDescription() const;
    int proxyMode() const { return int(m_proxy.mode); }
    QString proxyModeName() const;
    QString proxyHost() const { return m_proxy.host; }
    int proxyPort() const { return m_proxy.port; }
    QString proxyUser() const { return m_proxy.user; }
    bool hasSavedProxyCredentials() const { return !m_proxy.密码.isEmpty(); }
    QString proxyDescription() const { return m_proxy.redactedDescription(); }
    QString downloadProfile() const { return downloadProfileKey(m_profile); }
    QString downloadProfileName() const { return ::downloadProfileName(m_profile); }
    int rateLimitKBps() const { return m_rateLimitKBps; }
    int windowPreference() const { return m_windowPreference; }
    QString windowPreferenceName() const;
    bool confirmOnClose() const { return m_confirmOnClose; }
    QString javaPath() const { return m_javaPath; }
    bool autoDetectJava() const { return m_autoDetectJava; }
    bool autoDownloadJava() const { return m_autoDownloadJava; }
    bool verifyGame() const { return m_verifyGame; }
    bool verifyJava() const { return m_verifyJava; }
    bool lowFootprintRender() const { return m_lowFootprint; }
    QString statusText() const { return m_statusText; }
    QString errorText() const { return m_errorText; }
    QString lastSection() const { return m_lastSection; }

    // 由当前设置与首选来源推导的下载来源策略；main.cpp 据此更新 DownloadController/ModsController。
    DownloadSourcePolicy sourcePolicy() const;
    DownloadTuning downloadTuning() const;

    // 外观：system | dark | light，写 setup.json 并立即应用。
    Q_INVOKABLE void setAppearance(const QString &value);
    // 下载源：0 自动 / 1 仅官方源 / 2 仅 BMCLAPI，写 source.json。
    Q_INVOKABLE void setDownloadSourceMode(int mode);
    // 代理：只切模式立即保存（保留已保存的地址与密码）；地址/端口/认证用 saveProxy 保存。
    Q_INVOKABLE void setProxyMode(int mode);
    // 保存代理设置；密码留空表示保持原值，clearPassword 为 true 时清空。返回是否保存成功。
    Q_INVOKABLE bool saveProxy(int mode, const QString &host, int port, const QString &user,
                               const QString &password, bool clearPassword = false);
    // 下载档位（balanced / low-footprint / fast 或中文名）与限速（KB/s，0=不限速），写 download.json。
    Q_INVOKABLE void setDownloadProfile(const QString &key);
    Q_INVOKABLE void setRateLimitKBps(int kbps);
    // 窗口行为：0 保持原样 / 1 隐藏后恢复 / 2 完全退出，写 window.json。
    Q_INVOKABLE void setWindowPreference(int preference);
    // 关闭时确认：写入 AppController（quit.json）；无 AppController 时仅保存到内存。
    Q_INVOKABLE void setConfirmOnClose(bool enabled);
    Q_INVOKABLE bool saveJavaPath(const QString &path);
    Q_INVOKABLE void setAutoDetectJava(bool enabled);
    Q_INVOKABLE void setAutoDownloadJava(bool enabled);
    // 启动前检查全局开关：写入 checks.json，下次启动/检查与正在等待启动的实例立即按新值执行。
    Q_INVOKABLE void setVerifyGame(bool enabled);
    Q_INVOKABLE void setVerifyJava(bool enabled);
    // 低占用模式（软件渲染，重启生效），写 render.json。
    Q_INVOKABLE void setLowFootprintRender(bool enabled);
    // 重新运行首次运行引导：只发信号，由 main.cpp/Main.qml 重载并显示向导。
    Q_INVOKABLE void reopenOnboarding();
    // 重新读取全部持久化设置（引导写入 setup.json 后由 main.cpp 调用），并重新应用外观。
    Q_INVOKABLE void refresh();

signals:
    void appearanceChanged();
    void colorSchemeChanged();
    void sourceModeChanged();
    void sourcePolicyChanged(const DownloadSourcePolicy &policy);
    void proxyChanged();
    void downloadProfileChanged();
    void rateLimitChanged();
    void downloadTuningChanged(const DownloadTuning &tuning);
    void windowPreferenceChanged();
    void confirmOnCloseChanged();
    void javaPathChanged();
    void checkSettingsChanged();
    void lowFootprintChanged();
    void onboardingRequested();
    void statusChanged();
    void changed();

private:
    void reportSaved(const QString &section, const QString &message);
    void reportError(const QString &section, const QString &message);
    void updateColorScheme();
    bool persistTuning(const DownloadTuning &tuning, QString *error);
    void onAppConfirmChanged();

    AppController *m_app = nullptr;
    std::function<void(const QString &)> m_applier;
    DownloadSource m_preferred = DownloadSource::Official;

    QString m_appearance = "system";
    QString m_colorSchemeName;
    bool m_darkScheme = false;
    DownloadSourceMode m_sourceMode = DownloadSourceMode::Auto;
    LauncherProxyConfig m_proxy;
    DownloadProfile m_profile = DownloadProfile::Balanced;
    int m_rateLimitKBps = 0;
    int m_windowPreference = 0;
    bool m_confirmOnClose = true;
    QString m_javaPath;
    bool m_autoDetectJava = true;
    bool m_autoDownloadJava = true;
    bool m_verifyGame = true;
    bool m_verifyJava = true;
    bool m_lowFootprint = true;

    QString m_statusText;
    QString m_errorText;
    QString m_lastSection;
};
