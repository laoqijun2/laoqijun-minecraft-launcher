#include "homecontroller.h"

#include "accounts.h"
#include "credentials.h"
#include "download.h"
#include "downloadsupport.h"
#include "instances.h"
#include "java.h"
#include "onboarding.h"
#include "theme.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

namespace {
QString selectedMicrosoftKey()
{
    const QString path = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                         + "/msa-selection.json";
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    return document.isObject() ? document.object().value("selected").toString() : QString();
}

QString proxyModeName(int mode)
{
    static const char *const names[] = {"跟随系统", "直连", "HTTP 代理", "SOCKS5 代理"};
    return names[qBound(0, mode, 3)];
}
} // namespace

HomeController::HomeController(QObject *parent)
    : QObject(parent)
{
    refresh();
}

void HomeController::refresh()
{
    const auto setup = loadOnboardingSettings();
    m_onboardingCompleted = setup.completed;
    m_appearance = setup.appearance;
    m_colorScheme = kde_theme::colorSchemeName();
    m_darkScheme = kde_theme::isDarkScheme();

    m_javaPath = setup.javaPath.trimmed();
    if (m_javaPath.isEmpty())
        m_javaPath = QStandardPaths::findExecutable("java");
    QString javaError;
    const JavaRuntime runtime = inspectJava(m_javaPath, &javaError);
    m_javaVersion = runtime.isValid() ? describeJavaRuntime(runtime) : QString();

    SourcePreferenceStore sourceSettings;
    sourceSettings.load();
    const auto mode = sourceSettings.hasSavedChoice()
        ? sourceSettings.mode()
        : static_cast<DownloadSourceMode>(qBound(0, setup.downloadSourceMode, 2));
    m_downloadSourceMode = static_cast<int>(mode);
    m_downloadSourceName = mode == DownloadSourceMode::Auto
        ? DownloadSourcePolicy::automatic(downloadSourceFromEnvironment()).name()
        : downloadSourceModeName(mode);
    m_proxyName = proxyModeName(qBound(0, setup.proxyMode, 3));

    AccountStore accountStore;
    accountStore.load();
    const OfflineAccount offline = accountStore.selected();
    m_accountName = offline.isValid() ? offline.name : QString();
    m_accountKind = "离线账号";
    m_credentialProtection.clear();
    CredentialStore credentials;
    QVector<StoredMicrosoftAccount> saved;
    QString credentialError;
    if (credentials.loadAccounts(&saved, &credentialError) && !saved.isEmpty()) {
        const QString key = selectedMicrosoftKey();
        StoredMicrosoftAccount chosen;
        for (const auto &item : saved) {
            if (!key.isEmpty() && item.key == key) {
                chosen = item;
                break;
            }
        }
        if (chosen.key.isEmpty())
            chosen = saved.first();
        if (!chosen.name.isEmpty()) {
            m_accountName = chosen.name;
            m_accountKind = "微软账号";
            m_credentialProtection = credentials.protectionLevel();
        }
    }
    if (m_accountName.isEmpty())
        m_accountName = "未选择";

    InstanceStore instanceStore;
    instanceStore.load();
    m_instanceNames.clear();
    for (const auto &item : instanceStore.instances()) {
        if (item.isValid())
            m_instanceNames << item.name;
    }

    QStringList summary;
    if (!m_onboardingCompleted)
        summary << "首次运行引导尚未完成，可在引导中补齐 Java、下载源与账号";
    if (m_instanceNames.isEmpty())
        summary << "尚无游戏实例，可在经典界面中安装或导入";
    else
        summary << QString("已有 %1 个游戏实例：%2").arg(m_instanceNames.size())
                       .arg(m_instanceNames.join("、"));
    summary << QString("Java %1").arg(m_javaVersion.isEmpty()
                                          ? "尚未就绪" : m_javaVersion);
    summary << QString("当前身份：%1（%2）").arg(m_accountName, m_accountKind);
    summary << QString("下载源：%1 · 代理：%2").arg(m_downloadSourceName, m_proxyName);
    m_statusText = summary.join("；") + "。";

    emit changed();
}

void HomeController::openClassicHome()
{
    emit openClassicHomeRequested();
}

void HomeController::reopenOnboarding()
{
    emit onboardingRequested();
}
