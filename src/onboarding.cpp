#include "onboarding.h"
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
    const QString path = onboardingSettingsPath();
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        if (error)
            *error = QStringLiteral("无法创建设置目录：%1").arg(info.absolutePath());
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
        if (error)
            *error = file.errorString();
        return false;
    }
    file.write(QJsonDocument(object).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (error)
            *error = file.errorString();
        return false;
    }
    return true;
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
    m_statusText = QStringLiteral("正在检查本机 Java 运行时……");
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
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, [this, text] { setStatus(text); },
                                  Qt::QueuedConnection);
        return;
    }
    m_statusText = text;
    emit changed();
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
    QString error;
    if (!saveOnboardingSettings(m_settings, &error))
        setStatus(QStringLiteral("保存登录状态失败：%1").arg(error));
    else
        m_settings.schema = kOnboardingSchema;
    emit changed();
}

void OnboardingController::detectJava()
{
    QString error;
    const QString configured = m_settings.javaPath.trimmed();
    if (!configured.isEmpty()) {
        const JavaRuntime runtime = inspectJava(configured, &error);
        if (runtime.isValid()) {
            setStatus(QStringLiteral("已找到 Java 运行时：%1").arg(describeJavaRuntime(runtime)));
            return;
        }
        setStatus(QStringLiteral("已填写的 Java 无法识别：%1")
                      .arg(error.isEmpty() ? configured : error));
        return;
    }

    const QString found = QStandardPaths::findExecutable(QStringLiteral("java"));
    if (!found.isEmpty()) {
        const JavaRuntime runtime = inspectJava(found, &error);
        if (runtime.isValid()) {
            m_settings.javaPath = found;
            setStatus(QStringLiteral("自动检测到 Java 运行时：%1")
                          .arg(describeJavaRuntime(runtime)));
            return;
        }
        setStatus(QStringLiteral("自动检测到的 Java 无法识别：%1")
                      .arg(error.isEmpty() ? found : error));
        return;
    }

    setStatus(QStringLiteral("未检测到可用的 Java 运行时；可手动填写路径，"
                             "或开启自动下载由启动器准备。"));
}

void OnboardingController::chooseJavaPath(const QString &path)
{
    m_settings.javaPath = path.trimmed();
    if (m_settings.javaPath.isEmpty()) {
        setStatus(QStringLiteral("尚未指定 Java 运行时。"));
        return;
    }
    QString error;
    const JavaRuntime runtime = inspectJava(m_settings.javaPath, &error);
    if (runtime.isValid())
        setStatus(QStringLiteral("已选择 Java 运行时：%1").arg(describeJavaRuntime(runtime)));
    else
        setStatus(QStringLiteral("无法识别该 Java 运行时：%1")
                      .arg(error.isEmpty() ? m_settings.javaPath : error));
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
    setStatus(QStringLiteral("已请求浏览器登录微软账号；请在系统浏览器中完成授权。"));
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
    setStatus(QStringLiteral("正在获取设备码…"));
    emit requestDeviceCodeSignIn();
}

void OnboardingController::cancelSignIn(const QString &reason)
{
    if (!m_signInPending) return;
    m_cancelReason = reason;
    setStatus(reason.isEmpty() ? QStringLiteral("正在取消微软登录…")
                                           : reason);
    emit cancelMicrosoftSignIn();
}

void OnboardingController::copyDeviceCode()
{
    if (m_deviceCode.isEmpty()) return;
    if (auto *clipboard = QGuiApplication::clipboard())
        clipboard->setText(m_deviceCode);
    setStatus(QStringLiteral("设备码已复制到剪贴板。"));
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

    QString error;
    if (!saveOnboardingSettings(toSave, &error)) {
        setStatus(QStringLiteral("保存首次运行引导设置失败：%1").arg(error));
        return;
    }
    m_settings = toSave;
    setStatus(QStringLiteral("首次运行引导已完成。"));
    emit finished();
}
