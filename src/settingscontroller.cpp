#include "settingscontroller.h"

#include "appcontroller.h"
#include "i18n.h"
#include "theme.h"

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>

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
    case LauncherProxyMode::System: return i18n::text("prefs.proxy.mode.system");
    case LauncherProxyMode::Direct: return i18n::text("prefs.proxy.mode.direct");
    case LauncherProxyMode::Http: return i18n::text("prefs.proxy.mode.http");
    case LauncherProxyMode::Socks5: return i18n::text("prefs.proxy.mode.socks5");
    }
    return i18n::text("prefs.proxy.mode.system");
}

QString appearanceDisplayName(const QString &appearance)
{
    if (appearance == "dark") return i18n::text("prefs.appearance.dark");
    if (appearance == "light") return i18n::text("prefs.appearance.light");
    return i18n::text("prefs.appearance.system");
}

QString windowPreferenceDisplayName(int preference)
{
    switch (preference) {
    case 1: return i18n::text("prefs.window.preference.hide");
    case 2: return i18n::text("prefs.window.preference.quit");
    default: return i18n::text("prefs.window.preference.keep");
    }
}

// 语言显示名：内置 zh_CN/en_US 取当前语言译文，外置语言直接显示 code。
QString languageDisplayName(const QString &code)
{
    if (I18n *context = I18n::instance()) return context->languageName(code);
    return code;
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
        if (error) *error = i18n::text("prefs.render.error.mkdir").arg(info.absolutePath());
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = i18n::text("prefs.render.error.write").arg(path);
        return false;
    }
    const QJsonObject root{{"schema", kRenderSchema}, {"lowFootprint", enabled}};
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (error) *error = i18n::text("prefs.render.error.commit").arg(path);
        return false;
    }
    return true;
}

SettingsController::SettingsController(QObject *parent)
    : QObject(parent)
    , m_applier([](const QString &appearance) { kde_theme::applyAppearanceOverride(appearance); })
    , m_preferred(downloadSourceFromEnvironment())
{
    // 语言切换（含 QML 直接调用 i18n.setLanguage）：刷新 language 属性与按稳定键保存的状态/错误文案。
    if (I18n *context = I18n::instance())
        connect(context, &I18n::languageChanged, this, &SettingsController::onLanguageChanged);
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
        return i18n::text("prefs.source.desc.official");
    case DownloadSourceMode::BmclApiOnly:
        return i18n::text("prefs.source.desc.bmcl");
    case DownloadSourceMode::Auto:
    default:
        return i18n::text("prefs.source.desc.auto")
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

void SettingsController::reportSaved(const QString &section, const char *key, const QStringList &args)
{
    const QString stableKey = QString::fromUtf8(key ? key : "");
    reportSaved(section, [stableKey, args] { return i18n::translate(stableKey, QVariant::fromValue(args)); });
}

void SettingsController::reportSaved(const QString &section, TextBuilder builder)
{
    m_lastSection = section;
    m_errorBuilder = nullptr;
    m_statusBuilder = std::move(builder);
    emit statusChanged();
}

void SettingsController::reportError(const QString &section, const char *key, const QStringList &args)
{
    const QString stableKey = QString::fromUtf8(key ? key : "");
    reportError(section, [stableKey, args] { return i18n::translate(stableKey, QVariant::fromValue(args)); });
}

void SettingsController::reportError(const QString &section, TextBuilder builder)
{
    m_lastSection = section;
    m_statusBuilder = nullptr;
    m_errorBuilder = std::move(builder);
    emit statusChanged();
}

void SettingsController::onLanguageChanged()
{
    // 语言已切换：language 属性、按稳定键/闭包保存的状态文案，以及所有含译文的
    // 只读设置属性（来源、代理、下载档位、窗口行为）一起刷新。
    emit languageChanged();
    emit sourceModeChanged();
    emit proxyChanged();
    emit downloadProfileChanged();
    emit windowPreferenceChanged();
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
        reportError("appearance", "prefs.appearance.error.invalid");
        return;
    }
    OnboardingSettings setup = loadOnboardingSettings();
    setup.appearance = next;
    QString error;
    if (!saveOnboardingSettings(setup, &error)) {
        reportError("appearance", "prefs.appearance.error.save", {error});
        return;
    }
    m_appearance = next;
    if (m_applier) m_applier(next);
    updateColorScheme();
    emit appearanceChanged();
    emit changed();
    reportSaved("appearance", [=] { return i18n::text("prefs.appearance.saved").arg(appearanceDisplayName(next)); });
}

// ---- 下载源 ----

void SettingsController::setDownloadSourceMode(int mode)
{
    if (mode < 0 || mode > 2) {
        reportError("source", "prefs.source.error.invalid");
        return;
    }
    const auto next = static_cast<DownloadSourceMode>(mode);
    SourcePreferenceStore store;
    QString error;
    if (!store.save(next, &error)) {
        reportError("source", "prefs.source.error.save", {error});
        return;
    }
    m_sourceMode = next;
    const DownloadSourcePolicy policy = sourcePolicy();
    emit sourceModeChanged();
    emit sourcePolicyChanged(policy);
    emit changed();
    reportSaved("source", [=] { return i18n::text("prefs.source.saved").arg(policy.name()); });
}

// ---- 代理 ----

void SettingsController::setProxyMode(int mode)
{
    if (mode < 0 || mode > 3) {
        reportError("proxy", "prefs.proxy.error.invalid");
        return;
    }
    LauncherProxyConfig next = m_proxy;
    next.mode = static_cast<LauncherProxyMode>(mode);
    QString error;
    if (!saveLauncherProxyConfig(next, &error)) {
        reportError("proxy", "prefs.proxy.error.save", {error});
        return;
    }
    m_proxy = next;
    emit proxyChanged();
    emit changed();
    reportSaved("proxy", [=] { return i18n::text("prefs.proxy.saved").arg(next.redactedDescription()); });
}

bool SettingsController::saveProxy(int mode, const QString &host, int port, const QString &user,
                                   const QString &password, bool clearPassword)
{
    if (mode < 0 || mode > 3) {
        reportError("proxy", "prefs.proxy.error.invalid");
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
            reportError("proxy", "prefs.proxy.error.custom");
            return false;
        }
    }
    QString error;
    if (!saveLauncherProxyConfig(next, &error)) {
        reportError("proxy", "prefs.proxy.error.save", {error});
        return false;
    }
    m_proxy = next;
    emit proxyChanged();
    emit changed();
    reportSaved("proxy", [=] { return i18n::text("prefs.proxy.saved").arg(next.redactedDescription()); });
    return true;
}

// ---- 下载档位与限速 ----

void SettingsController::setDownloadProfile(const QString &key)
{
    const QString normalized = key.trimmed().toLower();
    DownloadProfile profile = DownloadProfile::Balanced;
    if (normalized == i18n::source("prefs.download.profile.balanced")) {
        profile = DownloadProfile::Balanced;
    } else if (normalized == i18n::source("prefs.download.profile.lowFootprint")) {
        profile = DownloadProfile::LowFootprint;
    } else if (normalized == i18n::source("prefs.download.profile.fast")) {
        profile = DownloadProfile::Fast;
    } else if (!parseDownloadProfile(normalized, &profile)) {
        reportError("download", "prefs.download.error.invalid");
        return;
    }
    const DownloadTuning tuning{profile, m_rateLimitKBps};
    QString error;
    if (!persistTuning(tuning, &error)) {
        reportError("download", "prefs.download.error.saveProfile", {error});
        return;
    }
    m_profile = profile;
    emit downloadProfileChanged();
    emit downloadTuningChanged(downloadTuning());
    emit changed();
    reportSaved("download", [=] { return i18n::text("prefs.download.savedProfile").arg(::downloadProfileName(profile)); });
}

void SettingsController::setRateLimitKBps(int kbps)
{
    const int value = qBound(0, kbps, 1024 * 1024);
    const DownloadTuning tuning{m_profile, value};
    QString error;
    if (!persistTuning(tuning, &error)) {
        reportError("download", "prefs.download.error.saveRateLimit", {error});
        return;
    }
    m_rateLimitKBps = value;
    emit rateLimitChanged();
    emit downloadTuningChanged(downloadTuning());
    emit changed();
    reportSaved("download", [value] {
        return value > 0 ? i18n::text("prefs.download.savedRateLimit").arg(value)
                         : i18n::text("prefs.download.savedRateLimitUnlimited");
    });
}

// ---- 窗口行为 ----

void SettingsController::setWindowPreference(int preference)
{
    if (preference < 0 || preference > 2) {
        reportError("window", "prefs.window.error.invalid");
        return;
    }
    WindowSettings settings;
    QString error;
    if (!settings.save(static_cast<WindowPreference>(preference), &error)) {
        reportError("window", "prefs.window.error.save", {error});
        return;
    }
    m_windowPreference = preference;
    emit windowPreferenceChanged();
    emit changed();
    reportSaved("window", [=] { return i18n::text("prefs.window.saved").arg(windowPreferenceName()); });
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
    reportSaved("confirm", [enabled] {
        return enabled ? i18n::text("prefs.window.savedConfirmOn")
                       : i18n::text("prefs.window.savedConfirmOff");
    });
}

// ---- Java 路径 ----

bool SettingsController::saveJavaPath(const QString &path)
{
    const QString clean = path.trimmed();
    OnboardingSettings setup = loadOnboardingSettings();
    setup.javaPath = clean;
    QString error;
    if (!saveOnboardingSettings(setup, &error)) {
        reportError("java", "prefs.java.error.savePath", {error});
        return false;
    }
    m_javaPath = clean;
    emit javaPathChanged();
    emit changed();
    reportSaved("java", [clean] {
        return clean.isEmpty() ? i18n::text("prefs.java.savedPathAuto")
                                           : i18n::text("prefs.java.savedPath");
    });
    return true;
}

void SettingsController::setAutoDetectJava(bool enabled)
{
    OnboardingSettings setup = loadOnboardingSettings();
    setup.autoDetectJava = enabled;
    QString error;
    if (!saveOnboardingSettings(setup, &error)) {
        reportError("java", "prefs.java.error.saveAutoDetect", {error});
        return;
    }
    m_autoDetectJava = enabled;
    emit javaPathChanged();
    emit changed();
    reportSaved("java", [enabled] {
        return enabled ? i18n::text("prefs.java.savedAutoDetectOn")
                       : i18n::text("prefs.java.savedAutoDetectOff");
    });
}

void SettingsController::setAutoDownloadJava(bool enabled)
{
    OnboardingSettings setup = loadOnboardingSettings();
    setup.autoDownloadJava = enabled;
    QString error;
    if (!saveOnboardingSettings(setup, &error)) {
        reportError("java", "prefs.java.error.saveAutoDownload", {error});
        return;
    }
    m_autoDownloadJava = enabled;
    emit javaPathChanged();
    emit changed();
    reportSaved("java", [enabled] {
        return enabled ? i18n::text("prefs.java.savedAutoDownloadOn")
                       : i18n::text("prefs.java.savedAutoDownloadOff");
    });
}

// ---- 启动前检查全局开关 ----

void SettingsController::setVerifyGame(bool enabled)
{
    if (m_verifyGame == enabled) {
        // 即使内存值相同也重新落盘，避免上次写入失败后界面与文件不一致。
        const auto stored = loadGlobalChecks();
        if (stored.verifyGame == enabled) {
            reportSaved("checks", [enabled] {
                return enabled ? i18n::text("prefs.checks.savedVerifyGameOn")
                               : i18n::text("prefs.checks.savedVerifyGameOff");
            });
            return;
        }
    }
    GlobalCheckSettings checks = loadGlobalChecks();
    checks.verifyGame = enabled;
    QString error;
    if (!saveGlobalChecks(checks, &error)) {
        reportError("checks", "prefs.checks.error.saveVerifyGame", {error});
        return;
    }
    m_verifyGame = enabled;
    emit checkSettingsChanged();
    emit changed();
    reportSaved("checks", [enabled] {
        return enabled ? i18n::text("prefs.checks.savedVerifyGameOn")
                       : i18n::text("prefs.checks.savedVerifyGameOff");
    });
}

void SettingsController::setVerifyJava(bool enabled)
{
    if (m_verifyJava == enabled) {
        const auto stored = loadGlobalChecks();
        if (stored.verifyJava == enabled) {
            reportSaved("checks", [enabled] {
                return enabled ? i18n::text("prefs.checks.savedVerifyJavaOn")
                               : i18n::text("prefs.checks.savedVerifyJavaOff");
            });
            return;
        }
    }
    GlobalCheckSettings checks = loadGlobalChecks();
    checks.verifyJava = enabled;
    QString error;
    if (!saveGlobalChecks(checks, &error)) {
        reportError("checks", "prefs.checks.error.saveVerifyJava", {error});
        return;
    }
    m_verifyJava = enabled;
    emit checkSettingsChanged();
    emit changed();
    reportSaved("checks", [enabled] {
        return enabled ? i18n::text("prefs.checks.savedVerifyJavaOn")
                       : i18n::text("prefs.checks.savedVerifyJavaOff");
    });
}

// ---- 低占用模式 ----

void SettingsController::setLowFootprintRender(bool enabled)
{
    QString error;
    if (!saveLowFootprintRender(enabled, &error)) {
        reportError("render", "prefs.render.error.save", {error});
        return;
    }
    m_lowFootprint = enabled;
    emit lowFootprintChanged();
    emit changed();
    reportSaved("render", [enabled] {
        return enabled ? i18n::text("prefs.render.savedOn")
                       : i18n::text("prefs.render.savedOff");
    });
}

// ---- 界面语言 ----

QString SettingsController::selectedLanguage() const
{
    return i18n::selectedLanguage();
}

QString SettingsController::currentLanguage() const
{
    return i18n::language();
}

QString SettingsController::languageDirectory() const
{
    return i18n::languageDirectory();
}

QStringList SettingsController::availableLanguages() const
{
    return i18n::availableLanguages();
}

QString SettingsController::languageName(const QString &code) const
{
    if (I18n *context = I18n::instance()) return context->languageName(code);
    return code;
}

bool SettingsController::selectLanguage(const QString &code)
{
    const QString clean = code.trimmed();
    QString error;
    if (!i18n::selectLanguage(clean, &error)) {
        // 核心保存了稳定错误键与参数；语言未变，但按闭包保存后仍可随之后切换重取译文。
        const QString key = i18n::lastErrorKey();
        const QStringList args = i18n::lastErrorArgs();
        if (!key.isEmpty()) {
            reportError("language", [key, args] { return i18n::translate(key, QVariant::fromValue(args)); });
        } else {
            reportError("language", [clean] { return i18n::text("prefs.language.error.invalid").arg(clean); });
        }
        return false;
    }
    // 成功切换由核心广播 I18n::languageChanged -> onLanguageChanged 刷新绑定；
    // 这里只需按新语言刷新“已保存”状态文案。
    const QString chosen = i18n::selectedLanguage();
    reportSaved("language", [chosen] { return i18n::text("prefs.language.saved").arg(languageDisplayName(chosen)); });
    return true;
}

void SettingsController::rescanLanguages()
{
    // 重新读取当前语言覆盖表（外置文件可能已修改），核心会广播 languageChanged；
    // 同时刷新 QML 侧 I18n 上下文的 availableLanguages。
    if (I18n *context = I18n::instance()) {
        context->rescanLanguages();
    } else {
        i18n::notifyLanguageChanged();
        emit languageChanged();
    }
    const QStringList codes = i18n::availableLanguages();
    reportSaved("languageDirectory", "prefs.language.rescanned", {QString::number(codes.size())});
}

bool SettingsController::openLanguageDirectory()
{
    const QString dir = i18n::languageDirectory();
    if (!QDir().mkpath(dir)) {
        reportError("languageDirectory", "prefs.language.error.mkdir", {dir});
        return false;
    }
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(dir))) {
        reportError("languageDirectory", "prefs.language.error.open", {dir});
        return false;
    }
    reportSaved("languageDirectory", "prefs.language.opened");
    return true;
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