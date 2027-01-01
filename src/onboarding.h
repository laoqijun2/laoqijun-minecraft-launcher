#pragma once

#include "i18n.h"

#include <QObject>
#include <QString>
#include <functional>

// 首次运行引导写入应用数据目录的 setup.json（条件页；设置中可重开）。
struct OnboardingSettings {
    int schema = 1;           // setup.json 格式版本：1=旧版（显示所有页），2=条件页
    bool completed = false;
    QString javaPath;
    bool autoDetectJava = true;
    bool autoDownloadJava = true;
    int minMemoryMb = 512;
    int maxMemoryMb = 2048;
    QString appearance = QStringLiteral("system"); // system | dark | light
    // 与 DownloadSourceMode 枚举顺序一致：0 Auto、1 OfficialOnly、2 BmclApiOnly。
    int downloadSourceMode = 0;
    // 0 System、1 Direct、2 Http、3 Socks5。
    int proxyMode = 0;
    bool loggedIn = false;
};

QString onboardingSettingsPath();
OnboardingSettings loadOnboardingSettings();
bool saveOnboardingSettings(const OnboardingSettings &settings, QString *error = nullptr);
// 未完成引导，或没有可用的 Java 运行时时返回 true。
bool shouldShowOnboarding(const OnboardingSettings &settings);

// 引导状态文案。稳定键消息（i18n::Message）在读取时按当前语言渲染；原始文本用
// Message::raw 直通，不查表、不格式化。个别复合文案（本地 Java 检查结果里的运行时说明
// 与检查原因）用 builder 捕获检查时的运行时或消息，在 render() 时按当前语言渲染。
class OnboardingText {
public:
    OnboardingText() = default;
    OnboardingText(const i18n::Message &message) : m_message(message) {}
    static OnboardingText fromBuilder(std::function<QString()> builder)
    {
        OnboardingText text;
        text.m_builder = std::move(builder);
        return text;
    }
    QString render() const { return m_builder ? m_builder() : m_message.render(); }
    bool isEmpty() const { return m_builder ? m_builder().isEmpty() : m_message.isEmpty(); }
    void clear()
    {
        m_message.clear();
        m_builder = nullptr;
    }

private:
    i18n::Message m_message;
    std::function<QString()> m_builder;
};

// 暴露给 QML 的上下文属性 "launcher"。
// requestMicrosoftSignIn() 由集成时接到现有 MicrosoftAuth 流程；这里不嵌入 Client ID。
class OnboardingController : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString javaPath READ javaPath WRITE setJavaPath NOTIFY changed)
    Q_PROPERTY(bool autoDetectJava READ autoDetectJava WRITE setAutoDetectJava NOTIFY changed)
    Q_PROPERTY(bool autoDownloadJava READ autoDownloadJava WRITE setAutoDownloadJava NOTIFY changed)
    Q_PROPERTY(int minMemoryMb READ minMemoryMb WRITE setMinMemoryMb NOTIFY changed)
    Q_PROPERTY(int maxMemoryMb READ maxMemoryMb WRITE setMaxMemoryMb NOTIFY changed)
    Q_PROPERTY(QString appearance READ appearance WRITE setAppearance NOTIFY changed)
    Q_PROPERTY(int downloadSourceMode READ downloadSourceMode WRITE setDownloadSourceMode NOTIFY changed)
    Q_PROPERTY(int proxyMode READ proxyMode WRITE setProxyMode NOTIFY changed)
    Q_PROPERTY(bool loggedIn READ loggedIn WRITE setLoggedIn NOTIFY changed)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusTextChanged)
    Q_PROPERTY(QString deviceCode READ deviceCode NOTIFY changed)
    Q_PROPERTY(QString deviceVerificationUri READ deviceVerificationUri NOTIFY changed)
    Q_PROPERTY(int deviceCodeExpiresIn READ deviceCodeExpiresIn NOTIFY changed)
    Q_PROPERTY(bool signInPending READ signInPending NOTIFY changed)
    Q_PROPERTY(bool deviceCodeMode READ deviceCodeMode NOTIFY changed)
    Q_PROPERTY(bool needJavaPage READ needJavaPage NOTIFY changed)
    Q_PROPERTY(bool needAppearancePage READ needAppearancePage NOTIFY changed)
    Q_PROPERTY(bool needDownloadPage READ needDownloadPage NOTIFY changed)

public:
    explicit OnboardingController(QObject *parent = nullptr);

    QString javaPath() const { return m_settings.javaPath; }
    bool autoDetectJava() const { return m_settings.autoDetectJava; }
    bool autoDownloadJava() const { return m_settings.autoDownloadJava; }
    int minMemoryMb() const { return m_settings.minMemoryMb; }
    int maxMemoryMb() const { return m_settings.maxMemoryMb; }
    QString appearance() const { return m_settings.appearance; }
    int downloadSourceMode() const { return m_settings.downloadSourceMode; }
    int proxyMode() const { return m_settings.proxyMode; }
    bool loggedIn() const { return m_settings.loggedIn; }
    QString statusText() const { return m_statusText.render(); }
    QString deviceCode() const { return m_deviceCode; }
    QString deviceVerificationUri() const { return m_deviceVerificationUri; }
    int deviceCodeExpiresIn() const { return m_deviceCodeExpiresIn; }
    bool signInPending() const { return m_signInPending; }
    bool deviceCodeMode() const { return m_deviceCodeMode; }
    bool needJavaPage() const;
    bool needAppearancePage() const;
    bool needDownloadPage() const;

    void setJavaPath(const QString &path);
    void setAutoDetectJava(bool enabled);
    void setAutoDownloadJava(bool enabled);
    void setMinMemoryMb(int mb);
    void setMaxMemoryMb(int mb);
    void setAppearance(const QString &value);
    void setDownloadSourceMode(int mode);
    void setProxyMode(int mode);
    void setLoggedIn(bool value);

    Q_INVOKABLE void detectJava();
    Q_INVOKABLE void chooseJavaPath(const QString &path);
    Q_INVOKABLE void signInMicrosoft();
    Q_INVOKABLE void signInWithDeviceCode();
    Q_INVOKABLE void cancelSignIn(const QString &reason = {});
    Q_INVOKABLE void expireDeviceCode();
    QString cancelReason() const { return m_cancelReason.render(); }
    Q_INVOKABLE void copyDeviceCode();
    Q_INVOKABLE void openDeviceVerificationUri();
    // 后台线程可安全调用：非 GUI 线程自动排队到 GUI 线程，避免只读/跨线程写入失效。
    // QML/外部字符串 API：text 原样展示（不查表），保持原有同步/排队语义。
    Q_INVOKABLE void setStatus(const QString &text);
    // 启动器自有文案入口（main.cpp 的登录流程用）：保存稳定键消息，切换语言后重译；
    // 原始数据（账号名、URL、验证码、外部原因）应作为参数或 Message::raw 直通。
    void setStatusMessage(const i18n::Message &message);
    // 登录 worker 收尾：清除设备码/等待态，按需保存登录状态；cancelled 且存在取消原因时
    // 优先展示取消原因（保持原 finish 语义），否则展示 status。后台线程调用自动排队。
    void finishSignIn(const i18n::Message &status, bool loggedIn, bool cancelled);
    Q_INVOKABLE void setDeviceCode(const QString &code, const QString &verificationUri,
                                   int expiresInSeconds);
    Q_INVOKABLE void clearDeviceCode();
    Q_INVOKABLE void setSignInPending(bool pending);
    Q_INVOKABLE void finish();
    // 从「完成」页返回强制重新配置 Java。
    Q_INVOKABLE void showJavaPage();
    // 重新打开引导前重新读取 setup.json，避免沿用上次启动时的旧状态。
    Q_INVOKABLE void reload();

signals:
    void changed();
    void statusTextChanged();
    void finished();
    void microsoftAccountSaved();
    void requestMicrosoftSignIn();
    void requestDeviceCodeSignIn();
    void cancelMicrosoftSignIn();

private:
    void applyStatus(const OnboardingText &text);
    void applySignInCancellation(const OnboardingText &reason);
    // 语言热切换：仅重新广播只读文案（statusText 等）的 NOTIFY，不改选择、不打断任务。
    void retranslate();

    OnboardingSettings m_settings;
    OnboardingText m_statusText;
    OnboardingText m_cancelReason;
    QString m_deviceCode;
    QString m_deviceVerificationUri;
    int m_deviceCodeExpiresIn = 0;
    bool m_signInPending = false;
    bool m_deviceCodeMode = false;
    bool m_forceJavaPage = false;
};
