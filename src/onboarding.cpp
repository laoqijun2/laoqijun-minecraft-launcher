#include "onboarding.h"
#include "i18n.h"
#include "java.h"

#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThread>

namespace {
constexpr int kOnboardingSchema = 2;
int clampedInt(const QJsonObject &object, const QString &key, int fallback, int min, int max)
{
    const QJsonValue value = object.value(key);
    if (!value.isDouble())
        return fallback;
    return qBound(min, value.toInt(fallback), max);
}

bool clampedBool(const QJsonObject &object, const QString &key, bool fallback)
{
    const QJsonValue value = object.value(key);
    return value.isBool() ? value.toBool(fallback) : fallback;
}

QString clampedString(const QJsonObject &object, const QString &key, const QString &fallback)
{
    const QJsonValue value = object.value(key);
    return value.isString() ? value.toString() : fallback;
}

int clampMemory(int mb, int fallback)
{
    return mb > 0 ? qBound(128, mb, 65536) : fallback;
}

QString normalizedAppearance(const QString &value)
{
    if (value == QStringLiteral("dark") || value == QStringLiteral("light")
        || value == QStringLiteral("system"))
        return value;
    return QStringLiteral("system");
}

bool javaRuntimeReady(const OnboardingSettings &settings)
{
    const QString configured = settings.javaPath.trimmed();
    if (!configured.isEmpty()) {
        QString error;
        return inspectJava(configured, &error).isValid();
    }
    if (settings.autoDetectJava) {
        const QString found = QStandardPaths::findExecutable(QStringLiteral("java"));
        return !found.isEmpty() && inspectJava(found).isValid();
    }
    return false;
}

// 使用检查时的运行时数据，按当前语言渲染说明。
OnboardingText javaRuntimeText(const char *key, const JavaRuntime &runtime)
{
    return OnboardingText::fromBuilder([key, runtime] {
        return i18n::text(key).arg(describeJavaRuntime(runtime));
    });
}

OnboardingText javaUnrecognizedText(const char *key, const i18n::Message &error,
                                    const QString &path)
{
    return OnboardingText::fromBuilder([key, error, path] {
        return i18n::text(key).arg(error.isEmpty() ? path : error.render());
    });
}

// 保存 setup.json 的实现：error 保留原有可展示文案；deferredError 给出可随语言切换重译的
// 错误消息（create_data_dir 是应用文案按稳定键保存，文件系统原因原文直通）。
bool saveOnboardingSettingsImpl(const OnboardingSettings &settings, QString *error,
                                i18n::Message *deferredError)
{
    if (deferredError) deferredError->clear();
    const QString path = onboardingSettingsPath();
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        if (error)
            *error = i18n::text("launch.app.error.create_data_dir").arg(info.absolutePath());
        if (deferredError)
            *deferredError = i18n::message("launch.app.error.create_data_dir", {info.absolutePath()});
        return false;
    }

    QJsonObject object;
    object.insert(QStringLiteral("schema"), kOnboardingSchema);
    object.insert(QStringLiteral("completed"), settings.completed);
    object.insert(QStringLiteral("javaPath"), settings.javaPath);
    object.insert(QStringLiteral("autoDetectJava"), settings.autoDetectJava);
    object.insert(QStringLiteral("autoDownloadJava"), settings.autoDownloadJava);
    object.insert(QStringLiteral("minMemoryMb"), clampMemory(settings.minMemoryMb, 512));
    object.insert(QStringLiteral("maxMemoryMb"), clampMemory(settings.maxMemoryMb, 2048));
    object.insert(QStringLiteral("appearance"), normalizedAppearance(settings.appearance));
    object.insert(QStringLiteral("downloadSourceMode"), qBound(0, settings.downloadSourceMode, 2));
    object.insert(QStringLiteral("proxyMode"), qBound(0, settings.proxyMode, 3));
    object.insert(QStringLiteral("loggedIn"), settings.loggedIn);

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        const QString detail = file.errorString();
        if (error) *error = detail;
        if (deferredError) *deferredError = i18n::Message::raw(detail);
        return false;
    }
    file.write(QJsonDocument(object).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        const QString detail = file.errorString();
        if (error) *error = detail;
        if (deferredError) *deferredError = i18n::Message::raw(detail);
        return false;
    }
    return true;
}
} // namespace

QString onboardingSettingsPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/setup.json");
}

OnboardingSettings loadOnboardingSettings()
{
    OnboardingSettings settings;
    QFile file(onboardingSettingsPath());
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return settings;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject())
        return settings;

    const QJsonObject object = document.object();
    settings.schema = clampedInt(object, QStringLiteral("schema"), 1, 1, 100);
    settings.completed = clampedBool(object, QStringLiteral("completed"), false);
    settings.javaPath = clampedString(object, QStringLiteral("javaPath"), QString());
    settings.autoDetectJava = clampedBool(object, QStringLiteral("autoDetectJava"), true);
    settings.autoDownloadJava = clampedBool(object, QStringLiteral("autoDownloadJava"), true);
    settings.minMemoryMb = clampMemory(
        clampedInt(object, QStringLiteral("minMemoryMb"), 512, 0, 65536), 512);
    settings.maxMemoryMb = clampMemory(
        clampedInt(object, QStringLiteral("maxMemoryMb"), 2048, 0, 65536), 2048);
    if (settings.maxMemoryMb < settings.minMemoryMb)
        settings.maxMemoryMb = settings.minMemoryMb;
    settings.appearance = normalizedAppearance(
        clampedString(object, QStringLiteral("appearance"), QStringLiteral("system")));
    settings.downloadSourceMode = clampedInt(
        object, QStringLiteral("downloadSourceMode"), 0, 0, 2);
    settings.proxyMode = clampedInt(object, QStringLiteral("proxyMode"), 0, 0, 3);
    settings.loggedIn = clampedBool(object, QStringLiteral("loggedIn"), false);
    return settings;
}

bool saveOnboardingSettings(const OnboardingSettings &settings, QString *error)
{
    return saveOnboardingSettingsImpl(settings, error, nullptr);
}

bool shouldShowOnboarding(const OnboardingSettings &settings)
{
    if (!settings.completed)
        return true;
    return !javaRuntimeReady(settings);
}

OnboardingController::OnboardingController(QObject *parent)
    : QObject(parent)
    , m_settings(loadOnboardingSettings())
{
    if (I18n *context = I18n::instance())
        connect(context, &I18n::languageChanged, this, &OnboardingController::retranslate);
    m_statusText = OnboardingText(i18n::message("launch.onboarding.java.checking"));
}

void OnboardingController::retranslate()
{
    emit statusTextChanged();
}

void OnboardingController::reload()
{
    m_settings = loadOnboardingSettings();
    m_forceJavaPage = false;
    emit changed();
    detectJava();
}

bool OnboardingController::needJavaPage() const
{
    return m_forceJavaPage || m_settings.schema < kOnboardingSchema
        || !javaRuntimeReady(m_settings);
}

bool OnboardingController::needAppearancePage() const
{
    return m_settings.schema < kOnboardingSchema
        || m_settings.appearance == QStringLiteral("system");
}

bool OnboardingController::needDownloadPage() const
{
    return m_settings.schema < kOnboardingSchema
        || (m_settings.downloadSourceMode == 0 && m_settings.proxyMode == 0);
}

void OnboardingController::showJavaPage()
{
    if (m_forceJavaPage) return;
    m_forceJavaPage = true;
    emit changed();
}

void OnboardingController::setStatus(const QString &text)
{
    // QML/外部字符串 API：调用方交来的文本原样展示（不查表、不格式化），保持同步/排队语义。
    applyStatus(OnboardingText(i18n::Message::raw(text)));
}

void OnboardingController::setStatusMessage(const i18n::Message &message)
{
    applyStatus(OnboardingText(message));
}

void OnboardingController::applyStatus(const OnboardingText &text)
{
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, [this, text] { applyStatus(text); },
                                  Qt::QueuedConnection);
        return;
    }
    m_statusText = text;
    emit statusTextChanged();
}

void OnboardingController::finishSignIn(const i18n::Message &status, bool loggedIn, bool cancelled)
{
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, [this, status, loggedIn, cancelled] {
            finishSignIn(status, loggedIn, cancelled);
        }, Qt::QueuedConnection);
        return;
    }
    // 与原先在 GUI 线程依次更新一致：先读取消原因，再清设备码/等待态/登录态，最后落状态。
    const OnboardingText cancelReason = cancelled ? m_cancelReason : OnboardingText();
    clearDeviceCode();
    setSignInPending(false);
    if (loggedIn) setLoggedIn(true);
    applyStatus(cancelReason.isEmpty() ? OnboardingText(status) : cancelReason);
}

void OnboardingController::setDeviceCode(const QString &code, const QString &verificationUri,
                                         int expiresInSeconds)
{
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, [this, code, verificationUri, expiresInSeconds] {
            setDeviceCode(code, verificationUri, expiresInSeconds);
        }, Qt::QueuedConnection);
        return;
    }
    m_deviceCode = code;
    m_deviceVerificationUri = verificationUri;
    m_deviceCodeExpiresIn = qMax(0, expiresInSeconds);
    m_deviceCodeMode = !code.isEmpty();
    emit changed();
}

void OnboardingController::clearDeviceCode()
{
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, [this] { clearDeviceCode(); }, Qt::QueuedConnection);
        return;
    }
    m_deviceCode.clear();
    m_deviceVerificationUri.clear();
    m_deviceCodeExpiresIn = 0;
    m_deviceCodeMode = false;
    emit changed();
}

void OnboardingController::setSignInPending(bool pending)
{
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, [this, pending] { setSignInPending(pending); },
                                  Qt::QueuedConnection);
        return;
    }
    if (m_signInPending == pending) return;
    m_signInPending = pending;
    emit changed();
}

void OnboardingController::setJavaPath(const QString &path)
{
    if (m_settings.javaPath == path)
        return;
    m_settings.javaPath = path;
    emit changed();
}

void OnboardingController::setAutoDetectJava(bool enabled)
{
    if (m_settings.autoDetectJava == enabled)
        return;
    m_settings.autoDetectJava = enabled;
    emit changed();
}

void OnboardingController::setAutoDownloadJava(bool enabled)
{
    if (m_settings.autoDownloadJava == enabled)
        return;
    m_settings.autoDownloadJava = enabled;
    emit changed();
}

void OnboardingController::setMinMemoryMb(int mb)
{
    const int value = clampMemory(mb, 512);
    if (m_settings.minMemoryMb == value)
        return;
    m_settings.minMemoryMb = value;
    if (m_settings.maxMemoryMb < value)
        m_settings.maxMemoryMb = value;
    emit changed();
}

void OnboardingController::setMaxMemoryMb(int mb)
{
    const int value = qMax(clampMemory(mb, 2048), m_settings.minMemoryMb);
    if (m_settings.maxMemoryMb == value)
        return;
    m_settings.maxMemoryMb = value;
    emit changed();
}

void OnboardingController::setAppearance(const QString &value)
{
    const QString normalized = normalizedAppearance(value);
    if (m_settings.appearance == normalized)
        return;
    m_settings.appearance = normalized;
    emit changed();
}

void OnboardingController::setDownloadSourceMode(int mode)
{
    const int value = qBound(0, mode, 2);
    if (m_settings.downloadSourceMode == value)
        return;
    m_settings.downloadSourceMode = value;
    emit changed();
}

void OnboardingController::setProxyMode(int mode)
{
    const int value = qBound(0, mode, 3);
    if (m_settings.proxyMode == value)
        return;
    m_settings.proxyMode = value;
    emit changed();
}

void OnboardingController::setLoggedIn(bool value)
{
    if (m_settings.loggedIn == value)
        return;
    m_settings.loggedIn = value;
    // 登录成功发生在其 own 异步流程里，可能早于 finish()；
    // 立即持久化，FinishPage 与重启后的 setup.json 都能看到登录状态。
    i18n::Message errorMessage;
    if (!saveOnboardingSettingsImpl(m_settings, nullptr, &errorMessage)) {
        applyStatus(OnboardingText::fromBuilder([errorMessage] {
            return i18n::text("launch.onboarding.error.save_sign_in_state_failed")
                .arg(errorMessage.render());
        }));
    } else {
        m_settings.schema = kOnboardingSchema;
    }
    emit changed();
}

void OnboardingController::detectJava()
{
    i18n::Message error;
    const QString configured = m_settings.javaPath.trimmed();
    if (!configured.isEmpty()) {
        const JavaRuntime runtime = inspectJava(configured, nullptr, &error);
        if (runtime.isValid()) {
            applyStatus(javaRuntimeText("launch.onboarding.java.found_configured", runtime));
            return;
        }
        applyStatus(javaUnrecognizedText("launch.onboarding.java.configured_unrecognized",
                                         error, configured));
        return;
    }

    const QString found = QStandardPaths::findExecutable(QStringLiteral("java"));
    if (!found.isEmpty()) {
        const JavaRuntime runtime = inspectJava(found, nullptr, &error);
        if (runtime.isValid()) {
            m_settings.javaPath = found;
            applyStatus(javaRuntimeText("launch.onboarding.java.detected", runtime));
            emit changed();
            return;
        }
        applyStatus(javaUnrecognizedText("launch.onboarding.java.detected_unrecognized",
                                         error, found));
        return;
    }

    applyStatus(OnboardingText(i18n::message("launch.onboarding.java.not_detected")));
}

void OnboardingController::chooseJavaPath(const QString &path)
{
    m_settings.javaPath = path.trimmed();
    if (m_settings.javaPath.isEmpty()) {
        applyStatus(OnboardingText(i18n::message("launch.onboarding.java.not_specified")));
        emit changed();
        return;
    }
    i18n::Message error;
    const JavaRuntime runtime = inspectJava(m_settings.javaPath, nullptr, &error);
    if (runtime.isValid())
        applyStatus(javaRuntimeText("launch.onboarding.java.selected", runtime));
    else
        applyStatus(javaUnrecognizedText("launch.onboarding.java.selected_unrecognized",
                                         error, m_settings.javaPath));
    emit changed();
}

void OnboardingController::signInMicrosoft()
{
    if (m_signInPending) {
        cancelSignIn();
        return;
    }
    clearDeviceCode();
    m_cancelReason.clear();
    setSignInPending(true);
    setStatusMessage(i18n::message("launch.onboarding.sign_in.browser_requested"));
    // 集成时把该信号接到现有 MicrosoftAuth；此处不嵌入任何 Client ID。
    emit requestMicrosoftSignIn();
}

void OnboardingController::signInWithDeviceCode()
{
    if (m_signInPending) {
        cancelSignIn();
        return;
    }
    clearDeviceCode();
    m_cancelReason.clear();
    setSignInPending(true);
    setStatusMessage(i18n::message("launch.onboarding.sign_in.fetching_device_code"));
    emit requestDeviceCodeSignIn();
}

void OnboardingController::cancelSignIn(const QString &reason)
{
    applySignInCancellation(OnboardingText(i18n::Message::raw(reason)));
}

void OnboardingController::expireDeviceCode()
{
    applySignInCancellation(OnboardingText(i18n::message("home.onboarding.login.deviceCode.expired")));
}

void OnboardingController::applySignInCancellation(const OnboardingText &reason)
{
    if (!m_signInPending) return;
    m_cancelReason = reason;
    applyStatus(reason.isEmpty()
                    ? OnboardingText(i18n::message("launch.onboarding.sign_in.cancelling"))
                    : reason);
    emit cancelMicrosoftSignIn();
}

void OnboardingController::copyDeviceCode()
{
    if (m_deviceCode.isEmpty()) return;
    if (auto *clipboard = QGuiApplication::clipboard())
        clipboard->setText(m_deviceCode);
    setStatusMessage(i18n::message("launch.onboarding.device_code.copied"));
}

void OnboardingController::openDeviceVerificationUri()
{
    if (m_deviceVerificationUri.isEmpty()) return;
    QDesktopServices::openUrl(QUrl(m_deviceVerificationUri));
}

void OnboardingController::finish()
{
    OnboardingSettings toSave = m_settings;
    toSave.javaPath = m_settings.javaPath.trimmed();
    toSave.minMemoryMb = clampMemory(m_settings.minMemoryMb, 512);
    toSave.maxMemoryMb = qMax(clampMemory(m_settings.maxMemoryMb, 2048), toSave.minMemoryMb);
    toSave.appearance = normalizedAppearance(m_settings.appearance);
    toSave.downloadSourceMode = qBound(0, m_settings.downloadSourceMode, 2);
    toSave.proxyMode = qBound(0, m_settings.proxyMode, 3);
    toSave.completed = true;
    toSave.schema = kOnboardingSchema;

    i18n::Message errorMessage;
    if (!saveOnboardingSettingsImpl(toSave, nullptr, &errorMessage)) {
        applyStatus(OnboardingText::fromBuilder([errorMessage] {
            return i18n::text("launch.onboarding.error.save_setup_failed")
                .arg(errorMessage.render());
        }));
        return;
    }
    m_settings = toSave;
    setStatusMessage(i18n::message("launch.onboarding.completed"));
    emit changed();
    emit finished();
}
