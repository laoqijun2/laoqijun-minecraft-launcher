#include "settingscontroller.h"

#include "appcontroller.h"
#include "theme.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

namespace {

constexpr int kRenderSchema = 1;

QString appDataBase()
{
    auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) base = QDir::home().filePath(".local-launcher");
    return base;
}

QString proxyModeDisplayName(LauncherProxyMode mode)
{
    switch (mode) {
    case LauncherProxyMode::System: return "跟随系统";
    case LauncherProxyMode::Direct: return "直连";
    case LauncherProxyMode::Http: return "HTTP 代理";
    case LauncherProxyMode::Socks5: return "SOCKS5 代理";
    }
    return "跟随系统";
}

QString appearanceDisplayName(const QString &appearance)
{
    if (appearance == "dark") return "深色";
    if (appearance == "light") return "浅色";
    return "跟随系统";
}

QString windowPreferenceDisplayName(int preference)
{
    switch (preference) {
    case 1: return "隐藏后恢复";
    case 2: return "完全退出";
    default: return "保持原样";
    }
}

} // namespace

QString lowFootprintRenderPath()
{
    return appDataBase() + "/render.json";
}

bool loadLowFootprintRender()
{
    QFile file(lowFootprintRenderPath());
    if (!file.open(QIODevice::ReadOnly)) return true;
    const auto root = QJsonDocument::fromJson(file.readAll()).object();
    if (root.value("schema").toInt() != kRenderSchema) return true;
    return root.value("lowFootprint").toBool(true);
}

bool saveLowFootprintRender(bool enabled, QString *error)
{
    const QString path = lowFootprintRenderPath();
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        if (error) *error = QString("无法创建设置目录 %1").arg(info.absolutePath());
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = QString("无法写入低占用模式设置 %1").arg(path);
        return false;
    }
    const QJsonObject root{{"schema", kRenderSchema}, {"lowFootprint", enabled}};
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (error) *error = QString("无法保存低占用模式设置 %1").arg(path);
        return false;
    }
    return true;
}

SettingsController::SettingsController(QObject *parent)
    : QObject(parent)
    , m_applier([](const QString &appearance) { kde_theme::applyAppearanceOverride(appearance); })
    , m_preferred(downloadSourceFromEnvironment())
{
    refresh();
}

void SettingsController::setAppController(AppController *app)
{
    if (m_app == app) return;
    if (m_app) disconnect(m_app, nullptr, this, nullptr);
    m_app = app;
    if (!m_app) return;
    connect(m_app, &AppController::confirmOnCloseChanged, this,
            &SettingsController::onAppConfirmChanged);
    const bool value = m_app->confirmOnClose();
    if (m_confirmOnClose != value) {
        m_confirmOnClose = value;
        emit confirmOnCloseChanged();
        emit changed();
    }
}

void SettingsController::setPreferredSource(DownloadSource preferred)
{
    if (m_preferred == preferred) return;
    m_preferred = preferred;
    emit sourceModeChanged();
    emit sourcePolicyChanged(sourcePolicy());
    emit changed();
}

void SettingsController::setAppearanceApplier(std::function<void(const QString &)> applier)
{
    m_applier = std::move(applier);
}

void SettingsController::onAppConfirmChanged()
{
    if (!m_app) return;
    const bool value = m_app->confirmOnClose();
    if (m_confirmOnClose == value) return;
    m_confirmOnClose = value;
    emit confirmOnCloseChanged();
    emit changed();
}

// ---- 状态推导 ----

DownloadSourcePolicy SettingsController::sourcePolicy() const
{
    switch (m_sourceMode) {
    case DownloadSourceMode::OfficialOnly:
        return DownloadSourcePolicy::locked(DownloadSource::Official);
    case DownloadSourceMode::BmclApiOnly:
        return DownloadSourcePolicy::locked(DownloadSource::BmclApi);
    case DownloadSourceMode::Auto:
    default:
        return DownloadSourcePolicy::automatic(m_preferred);
    }
}

DownloadTuning SettingsController::downloadTuning() const
{
    DownloadTuning tuning;
    tuning.profile = m_profile;
    tuning.rateLimitKBps = m_rateLimitKBps;
    return tuning;
}

QString SettingsController::sourceModeName() const
{
    return sourcePolicy().name();
}

QString SettingsController::sourcePreferredName() const
{
    return downloadSourceName(m_preferred);
}

QString SettingsController::sourceDescription() const
{
    switch (m_sourceMode) {
    case DownloadSourceMode::OfficialOnly:
        return "仅官方源：只从官方源下载；官方源缺失或失败时不会自动改用 BMCLAPI，缺项会提示恢复。";
    case DownloadSourceMode::BmclApiOnly:
        return "仅 BMCLAPI：只从 BMCLAPI 下载；BMCLAPI 不提供的内容（例如模组前置库）会提示缺项，不会自动改用官方源。";
    case DownloadSourceMode::Auto:
    default:
        return QString("自动模式：按测速优先使用较快的来源（当前首选：%1），单个文件失败时按文件自动改用另一来源。")
            .arg(downloadSourceName(m_preferred));
    }
}

QString SettingsController::proxyModeName() const
{
    return proxyModeDisplayName(m_proxy.mode);
}

QString SettingsController::windowPreferenceName() const
{
    return windowPreferenceDisplayName(m_windowPreference);
}

// ---- 反馈 ----

void SettingsController::reportSaved(const QString &section, const QString &message)
{
    m_lastSection = section;
    m_errorText.clear();
    m_statusText = message;
    emit statusChanged();
}

void SettingsController::reportError(const QString &section, const QString &message)
{
    m_lastSection = section;
    m_statusText.clear();
    m_errorText = message;
    emit statusChanged();
}

void SettingsController::updateColorScheme()
{
    const QString name = kde_theme::colorSchemeName();
    const bool dark = kde_theme::isDarkScheme();
    if (m_colorSchemeName == name && m_darkScheme == dark) return;
    m_colorSchemeName = name;
    m_darkScheme = dark;
    emit colorSchemeChanged();
}

bool SettingsController::persistTuning(const DownloadTuning &tuning, QString *error)
{
    DownloadTuningStore store;
    return store.save(tuning, error);
}

// ---- 外观 ----

void SettingsController::setAppearance(const QString &value)
{
    const QString next = value.trimmed().toLower();
    if (next != "system" && next != "dark" && next != "light") {
        reportError("appearance", "外观选项无效：仅支持跟随系统、深色、浅色。");
        return;
    }
    OnboardingSettings setup = loadOnboardingSettings();
    setup.appearance = next;
    QString error;
    if (!saveOnboardingSettings(setup, &error)) {
        reportError("appearance", QString("外观设置未能保存：%1").arg(error));
        return;
    }
    m_appearance = next;
    if (m_applier) m_applier(next);
    updateColorScheme();
    emit appearanceChanged();
    emit changed();
    reportSaved("appearance", QString("已保存：外观（%1）。").arg(appearanceDisplayName(next)));
}

// ---- 下载源 ----

void SettingsController::setDownloadSourceMode(int mode)
{
    if (mode < 0 || mode > 2) {
        reportError("source", "下载源选项无效：仅支持自动、仅官方源、仅 BMCLAPI。");
        return;
    }
    const auto next = static_cast<DownloadSourceMode>(mode);
    SourcePreferenceStore store;
    QString error;
    if (!store.save(next, &error)) {
        reportError("source", QString("下载源设置未能保存：%1").arg(error));
        return;
    }
    m_sourceMode = next;
    const DownloadSourcePolicy policy = sourcePolicy();
    emit sourceModeChanged();
    emit sourcePolicyChanged(policy);
    emit changed();
    reportSaved("source", QString("已保存：下载源（%1）。").arg(policy.name()));
}

// ---- 代理 ----

void SettingsController::setProxyMode(int mode)
{
    if (mode < 0 || mode > 3) {
        reportError("proxy", "代理模式无效：仅支持跟随系统、直连、HTTP、SOCKS5。");
        return;
    }
    LauncherProxyConfig next = m_proxy;
    next.mode = static_cast<LauncherProxyMode>(mode);
    QString error;
    if (!saveLauncherProxyConfig(next, &error)) {
        reportError("proxy", QString("代理设置未能保存：%1").arg(error));
        return;
    }
    m_proxy = next;
    emit proxyChanged();
    emit changed();
    reportSaved("proxy", QString("已保存：代理（%1）。").arg(next.redactedDescription()));
}

bool SettingsController::saveProxy(int mode, const QString &host, int port, const QString &user,
                                   const QString &password, bool clearPassword)
{
    if (mode < 0 || mode > 3) {
        reportError("proxy", "代理模式无效：仅支持跟随系统、直连、HTTP、SOCKS5。");
        return false;
    }
    LauncherProxyConfig next = m_proxy;
    next.mode = static_cast<LauncherProxyMode>(mode);
    next.host = host.trimmed();
    next.port = port;
    next.user = user.trimmed();
    if (clearPassword) {
        next.密码.clear();
    } else if (!password.isEmpty()) {
        next.密码 = password;
    }
    if (next.mode == LauncherProxyMode::Http || next.mode == LauncherProxyMode::Socks5) {
        if (next.host.isEmpty() || next.port <= 0 || next.port > 65535) {
            reportError("proxy", "自定义代理需要填写主机和 1–65535 的端口。");
            return false;
        }
    }
    QString error;
    if (!saveLauncherProxyConfig(next, &error)) {
        reportError("proxy", QString("代理设置未能保存：%1").arg(error));
        return false;
    }
    m_proxy = next;
    emit proxyChanged();
    emit changed();
    reportSaved("proxy", QString("已保存：代理（%1）。").arg(next.redactedDescription()));
    return true;
}

// ---- 下载档位与限速 ----

void SettingsController::setDownloadProfile(const QString &key)
{
    const QString normalized = key.trimmed().toLower();
    DownloadProfile profile = DownloadProfile::Balanced;
    if (normalized == "平衡") {
        profile = DownloadProfile::Balanced;
    } else if (normalized == "低占用") {
        profile = DownloadProfile::LowFootprint;
    } else if (normalized == "高速") {
        profile = DownloadProfile::Fast;
    } else if (!parseDownloadProfile(normalized, &profile)) {
        reportError("download", "下载档位无效：仅支持平衡、低占用、高速。");
        return;
    }
    const DownloadTuning tuning{profile, m_rateLimitKBps};
    QString error;
    if (!persistTuning(tuning, &error)) {
        reportError("download", QString("下载档位设置未能保存：%1").arg(error));
        return;
    }
    m_profile = profile;
    emit downloadProfileChanged();
    emit downloadTuningChanged(downloadTuning());
    emit changed();
    reportSaved("download", QString("已保存：下载档位（%1）。").arg(::downloadProfileName(profile)));
}

void SettingsController::setRateLimitKBps(int kbps)
{
    const int value = qBound(0, kbps, 1024 * 1024);
    const DownloadTuning tuning{m_profile, value};
    QString error;
    if (!persistTuning(tuning, &error)) {
        reportError("download", QString("限速设置未能保存：%1").arg(error));
        return;
    }
    m_rateLimitKBps = value;
    emit rateLimitChanged();
    emit downloadTuningChanged(downloadTuning());
    emit changed();
    reportSaved("download", value > 0 ? QString("已保存：限速（%1 KB/s）。").arg(value)
                                       : QString("已保存：限速（不限速）。"));
}

// ---- 窗口行为 ----

void SettingsController::setWindowPreference(int preference)
{
    if (preference < 0 || preference > 2) {
        reportError("window", "窗口行为选项无效：仅支持保持原样、隐藏后恢复、完全退出。");
        return;
    }
    WindowSettings settings;
    QString error;
    if (!settings.save(static_cast<WindowPreference>(preference), &error)) {
        reportError("window", QString("窗口行为设置未能保存：%1").arg(error));
        return;
    }
    m_windowPreference = preference;
    emit windowPreferenceChanged();
    emit changed();
    reportSaved("window", QString("已保存：窗口行为（%1）。").arg(windowPreferenceName()));
}

// ---- 关闭时确认 ----

void SettingsController::setConfirmOnClose(bool enabled)
{
    if (m_app) {
        if (m_app->confirmOnClose() != enabled) m_app->setConfirmOnClose(enabled);
        const bool actual = m_app->confirmOnClose();
        if (m_confirmOnClose != actual) {
            m_confirmOnClose = actual;
            emit confirmOnCloseChanged();
        }
    } else if (m_confirmOnClose != enabled) {
        m_confirmOnClose = enabled;
        emit confirmOnCloseChanged();
    }
    emit changed();
    reportSaved("confirm", enabled ? QString("已保存：关闭时确认（开启）。")
                                   : QString("已保存：关闭时确认（关闭）。"));
}

// ---- Java 路径 ----

bool SettingsController::saveJavaPath(const QString &path)
{
    const QString clean = path.trimmed();
    OnboardingSettings setup = loadOnboardingSettings();
    setup.javaPath = clean;
    QString error;
    if (!saveOnboardingSettings(setup, &error)) {
        reportError("java", QString("Java 路径未能保存：%1").arg(error));
        return false;
    }
    m_javaPath = clean;
    emit javaPathChanged();
    emit changed();
    reportSaved("java", clean.isEmpty()
                            ? QString("已保存：Java 路径（留空时自动检测）。")
                            : QString("已保存：Java 路径；从下次启动或检查起生效。"));
    return true;
}

void SettingsController::setAutoDetectJava(bool enabled)
{
    OnboardingSettings setup = loadOnboardingSettings();
    setup.autoDetectJava = enabled;
    QString error;
    if (!saveOnboardingSettings(setup, &error)) {
        reportError("java", QString("自动检测 Java 设置未能保存：%1").arg(error));
        return;
    }
    m_autoDetectJava = enabled;
    emit javaPathChanged();
    emit changed();
    reportSaved("java", enabled ? QString("已保存：自动检测 Java（开启）。")
                                : QString("已保存：自动检测 Java（关闭）。"));
}

void SettingsController::setAutoDownloadJava(bool enabled)
{
    OnboardingSettings setup = loadOnboardingSettings();
    setup.autoDownloadJava = enabled;
    QString error;
    if (!saveOnboardingSettings(setup, &error)) {
        reportError("java", QString("自动下载 Java 设置未能保存：%1").arg(error));
        return;
    }
    m_autoDownloadJava = enabled;
    emit javaPathChanged();
    emit changed();
    reportSaved("java", enabled ? QString("已保存：自动下载 Java（开启）。")
                                : QString("已保存：自动下载 Java（关闭）。"));
}

// ---- 启动前检查全局开关 ----

void SettingsController::setVerifyGame(bool enabled)
{
    if (m_verifyGame == enabled) {
        // 即使内存值相同也重新落盘，避免上次写入失败后界面与文件不一致。
        const auto stored = loadGlobalChecks();
        if (stored.verifyGame == enabled) {
            reportSaved("checks", enabled ? QStringLiteral("已保存：验证游戏文件完整性（开启）。")
                                          : QStringLiteral("已保存：验证游戏文件完整性（关闭）。"));
            return;
        }
    }
    GlobalCheckSettings checks = loadGlobalChecks();
    checks.verifyGame = enabled;
    QString error;
    if (!saveGlobalChecks(checks, &error)) {
        reportError("checks", QStringLiteral("验证游戏文件完整性设置未能保存：%1").arg(error));
        return;
    }
    m_verifyGame = enabled;
    emit checkSettingsChanged();
    emit changed();
    reportSaved("checks", enabled ? QStringLiteral("已保存：验证游戏文件完整性（开启）。")
                                  : QStringLiteral("已保存：验证游戏文件完整性（关闭）。"));
}

void SettingsController::setVerifyJava(bool enabled)
{
    if (m_verifyJava == enabled) {
        const auto stored = loadGlobalChecks();
        if (stored.verifyJava == enabled) {
            reportSaved("checks", enabled ? QStringLiteral("已保存：验证 Java 版本兼容性（开启）。")
                                          : QStringLiteral("已保存：验证 Java 版本兼容性（关闭）。"));
            return;
        }
    }
    GlobalCheckSettings checks = loadGlobalChecks();
    checks.verifyJava = enabled;
    QString error;
    if (!saveGlobalChecks(checks, &error)) {
        reportError("checks", QStringLiteral("验证 Java 版本兼容性设置未能保存：%1").arg(error));
        return;
    }
    m_verifyJava = enabled;
    emit checkSettingsChanged();
    emit changed();
    reportSaved("checks", enabled ? QStringLiteral("已保存：验证 Java 版本兼容性（开启）。")
                                  : QStringLiteral("已保存：验证 Java 版本兼容性（关闭）。"));
}

// ---- 低占用模式 ----

void SettingsController::setLowFootprintRender(bool enabled)
{
    QString error;
    if (!saveLowFootprintRender(enabled, &error)) {
        reportError("render", QString("低占用模式设置未能保存：%1").arg(error));
        return;
    }
    m_lowFootprint = enabled;
    emit lowFootprintChanged();
    emit changed();
    reportSaved("render", enabled ? QString("已保存：低占用模式（软件渲染）；重启后生效。")
                                  : QString("已保存：低占用模式已关闭（硬件渲染）；重启后生效。"));
}

void SettingsController::reopenOnboarding()
{
    emit onboardingRequested();
}

// ---- 统一刷新 ----

void SettingsController::refresh()
{
    const OnboardingSettings setup = loadOnboardingSettings();

    const QString appearance = (setup.appearance == "dark" || setup.appearance == "light")
        ? setup.appearance : QString("system");
    m_appearance = appearance;
    if (m_applier) m_applier(m_appearance);

    SourcePreferenceStore sourceStore;
    const auto sourceMode = sourceStore.hasSavedChoice()
        ? sourceStore.mode()
        : static_cast<DownloadSourceMode>(qBound(0, setup.downloadSourceMode, 2));
    m_sourceMode = sourceMode;

    LauncherProxyConfig proxy;
    if (QFileInfo::exists(launcherProxyConfigPath())) {
        proxy = loadLauncherProxyConfig();
    } else {
        proxy.mode = static_cast<LauncherProxyMode>(qBound(0, setup.proxyMode, 3));
    }
    m_proxy = proxy;

    DownloadTuningStore tuningStore;
    const DownloadTuning tuning = tuningStore.tuning();
    m_profile = tuning.profile;
    m_rateLimitKBps = tuning.rateLimitKBps;

    WindowSettings windowSettings;
    m_windowPreference = int(windowSettings.preference());

    if (m_app) m_confirmOnClose = m_app->confirmOnClose();

    m_javaPath = setup.javaPath.trimmed();
    m_autoDetectJava = setup.autoDetectJava;
    m_autoDownloadJava = setup.autoDownloadJava;

    const auto checks = loadGlobalChecks();
    m_verifyGame = checks.verifyGame;
    m_verifyJava = checks.verifyJava;

    m_lowFootprint = loadLowFootprintRender();

    updateColorScheme();
    emit appearanceChanged();
    emit sourceModeChanged();
    emit sourcePolicyChanged(sourcePolicy());
    emit proxyChanged();
    emit downloadProfileChanged();
    emit rateLimitChanged();
    emit downloadTuningChanged(downloadTuning());
    emit windowPreferenceChanged();
    emit confirmOnCloseChanged();
    emit javaPathChanged();
    emit checkSettingsChanged();
    emit lowFootprintChanged();
    emit changed();
}
