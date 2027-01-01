#pragma once

#include "accounts.h"
#include "auth.h"
#include "credentials.h"
#include "i18n.h"
#include "launchidentity.h"

#include <QFutureWatcher>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>
#include <QVariantList>
#include <QVector>
#include <functional>
#include <memory>

class AppController;

// 控制器状态里保存的界面文案。稳定键消息（i18n::Message）在 getter 渲染时按当前语言求值；
// 个别需要拼接/嵌套的文案用 builder 在渲染时从稳定状态数据重算，绝不从已翻译字符串反查键，
// 也不把动态用户数据当键。外部文本用 i18n::Message::raw 原样直通。
class AccountsText {
public:
    AccountsText() = default;
    AccountsText(const i18n::Message &message) : m_message(message) {}
    static AccountsText fromBuilder(std::function<QString()> builder)
    {
        AccountsText text;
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

// 账号与微软登录控制器（工单 06）：把 Home 的离线账号、微软登录（浏览器 loopback + PKCE、
// 设备码）、静默刷新、登出与多账号切换提取为不依赖控件的 QObject，供 AccountsPage 绑定。
//
// 状态唯一来源仍是 accounts.json / 加密凭据库 / msa-selection.json；控制器只做编排、
// 后台任务、取消注册与 QML 暴露。登录与刷新跑在控制器自己的线程池里，完成结果回 GUI
// 线程处理；任务在注入的 AppController 中登记（kind "auth"，label「微软登录」），
// 取消/退出时调用 MicrosoftAuth::cancel() 立即结束等待与轮询，不阻塞退出。
//
// 身份语义沿用 Home：
//  - 选中的微软账号必须持有有效的在线身份才对外提供 LaunchIdentity（online=true）；
//    需要重新登录时 currentIdentity() 返回空身份，绝不回落为同名离线身份。
//  - 登录失败/取消/刷新失败都不会自动改用离线账号；选择只由玩家显式操作改变。
//  - 选中离线账号时清除持久化的微软选择（msa-selection.json），重启后继续使用离线账号；
//    选中微软账号时保存选择键，重启后自动恢复并静默刷新。
class AccountsController : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString currentAccountName READ currentAccountName NOTIFY currentIdentityChanged)
    Q_PROPERTY(QString currentAccountKind READ currentAccountKind NOTIFY currentIdentityChanged)
    Q_PROPERTY(bool signedInMicrosoft READ signedInMicrosoft NOTIFY currentIdentityChanged)
    Q_PROPERTY(QString credentialProtection READ credentialProtection NOTIFY credentialProtectionChanged)
    Q_PROPERTY(QString credentialProtectionText READ credentialProtectionText NOTIFY credentialProtectionChanged)
    Q_PROPERTY(QStringList offlineAccounts READ offlineAccounts NOTIFY accountsChanged)
    Q_PROPERTY(QVariantList offlineAccountList READ offlineAccountList NOTIFY accountsChanged)
    Q_PROPERTY(QVariantList microsoftAccountList READ microsoftAccountList NOTIFY accountsChanged)
    Q_PROPERTY(QString selectedAccountKey READ selectedAccountKey NOTIFY accountsChanged)
    Q_PROPERTY(bool microsoftNeedsRelogin READ microsoftNeedsRelogin NOTIFY accountsChanged)
    Q_PROPERTY(bool signInPending READ signInPending NOTIFY signInStateChanged)
    Q_PROPERTY(bool refreshPending READ refreshPending NOTIFY signInStateChanged)
    Q_PROPERTY(bool deviceCodeMode READ deviceCodeMode NOTIFY deviceCodeChanged)
    Q_PROPERTY(QString deviceCode READ deviceCode NOTIFY deviceCodeChanged)
    Q_PROPERTY(QString deviceVerificationUri READ deviceVerificationUri NOTIFY deviceCodeChanged)
    Q_PROPERTY(int deviceCodeExpiresIn READ deviceCodeExpiresIn NOTIFY deviceCodeChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusChanged)
    Q_PROPERTY(QString failureText READ failureText NOTIFY failureChanged)
    Q_PROPERTY(QString failureSuggestion READ failureSuggestion NOTIFY failureChanged)
    Q_PROPERTY(bool hasFailure READ hasFailure NOTIFY failureChanged)
    Q_PROPERTY(bool microsoftConfigured READ microsoftConfigured NOTIFY authSetupChanged)

public:
    // setup 为空且 enableCredentialPersistence 为 false 时不会读取或写入真实凭据库。
    // app 可空；非空时登录/刷新任务登记到 AppController 的取消注册表。
    explicit AccountsController(const MicrosoftAuthSetup &setup = MicrosoftAuthSetup(),
                                AppController *app = nullptr, QObject *parent = nullptr);
    ~AccountsController() override;

    // 注入/替换微软登录接缝。打开持久化且配置了 Client ID 时重新读取凭据并静默恢复。
    void setMicrosoftAuthSetup(const MicrosoftAuthSetup &setup);
    MicrosoftAuthSetup microsoftAuthSetup() const { return m_setup; }
    void setAppController(AppController *app);
    AppController *appController() const { return m_app; }
    // 测试接缝：复制设备码与打开验证页不触碰真实系统剪贴板/浏览器。
    void setClipboardWriter(std::function<void(const QString &)> writer);
    void setUrlOpener(std::function<bool(const QUrl &)> opener);
    // 退出收尾：取消在途登录/刷新并在 waitMs 内等待自有线程池；返回是否全部结束。
    bool cancelBackgroundWorkAndWait(int waitMs = 1500);

    LaunchIdentity currentIdentity() const;

    QString currentAccountName() const;
    // offline / microsoft / none
    QString currentAccountKind() const;
    bool signedInMicrosoft() const;
    QString credentialProtection() const;
    QString credentialProtectionText() const;
    QStringList offlineAccounts() const;
    QVariantList offlineAccountList() const;
    QVariantList microsoftAccountList() const;
    QString selectedAccountKey() const;
    bool microsoftNeedsRelogin() const;
    bool signInPending() const { return m_signInPending; }
    bool refreshPending() const { return m_refreshPending; }
    bool deviceCodeMode() const { return m_deviceCodeMode; }
    QString deviceCode() const { return m_deviceCode; }
    QString deviceVerificationUri() const { return m_deviceVerificationUri; }
    int deviceCodeExpiresIn() const { return m_deviceRemaining; }
    QString statusText() const { return m_statusText.render(); }
    QString failureText() const { return m_failureText.render(); }
    QString failureSuggestion() const { return m_failureSuggestion.render(); }
    bool hasFailure() const { return !m_failureText.isEmpty(); }
    bool microsoftConfigured() const { return m_setup.config.configured(); }

    // 离线账号：新建（同名复用）并选中；改名（保留原选择状态）；删除（当前账号删除后允许空选择）。
    Q_INVOKABLE bool createOrSelectOfflineAccount(const QString &name);
    Q_INVOKABLE bool renameOfflineAccount(const QString &key, const QString &newName);
    Q_INVOKABLE bool removeOfflineAccount(const QString &keyOrName);
    // 选择账号：离线用 uuid（或玩家名兜底），微软用 "msa:<key>"；切换微软账号必要时静默刷新。
    Q_INVOKABLE bool selectAccount(const QString &key);

    // 微软登录：浏览器登录（Auto：授权码 + PKCE，无法监听时回落设备码）与显式设备码登录。
    Q_INVOKABLE void signInMicrosoft();
    Q_INVOKABLE void signInWithDeviceCode();
    // 取消登录；reason 非空用于设备码过期等说明。取消结果不切换身份。
    Q_INVOKABLE void cancelSignIn(const QString &reason = QString());
    Q_INVOKABLE void copyDeviceCode();
    Q_INVOKABLE void openDeviceVerificationUri();
    // 登出并删除本机保存的凭据；key 为空表示当前选中的微软账号。
    Q_INVOKABLE void signOutMicrosoftAccount(const QString &key = QString());
    // 刷新登录状态；key 为空表示当前选中的微软账号。失败保留账号并标记需重新登录。
    Q_INVOKABLE void refreshMicrosoftAccount(const QString &key = QString());
    // 重新读取 accounts.json / 凭据库 / msa-selection.json，并静默恢复所选微软账号。
    // 首次运行引导保存账号后由 main.cpp 调用，账号页显示时也可调用。
    Q_INVOKABLE void refresh();

signals:
    void currentIdentityChanged();
    void accountsChanged();
    void signInStateChanged();
    void deviceCodeChanged();
    void statusChanged();
    void failureChanged();
    void credentialProtectionChanged();
    void authSetupChanged();

private:
    void configureAuth();
    void ensureAuth();
    void beginSignIn(MicrosoftAuthMode mode);
    void cancelSignInSilently();
    void setFailure(const AccountsText &reason, const AccountsText &suggestion,
                    const AccountsText &status, const AccountsText &suffix = AccountsText());
    void clearFailure();
    void setStatus(const AccountsText &text);
    // 语言热切换：状态/错误/保护说明都是按稳定键保存的 i18n::Message（或同等 builder），
    // 读取时渲染；这里只重新广播只读文案的 NOTIFY 信号，不改业务状态、不触发任何操作。
    void retranslate();
    void showMicrosoftFailure(const MicrosoftAuthResult &result, const AccountsText &suffix = AccountsText());
    void applySignInSuccess(const MicrosoftIdentity &identity);
    void signInFinished();
    void refreshFinished();
    void startRefresh(const QString &refreshToken, const QString &key, bool automatic);
    void applyRefreshSuccess(const MicrosoftIdentity &identity, const QString &targetKey);
    void showDeviceCode(const QString &code, const QString &uri, int expiresIn);
    void hideDeviceCodePanel();
    void deviceCodeTick();
    void persistSelection();
    void emitIdentityAndAccounts();
    bool selectedIsMicrosoft() const;
    bool identityMatchesSelected() const;
    QString selectedMicrosoftUuid() const;
    const StoredMicrosoftAccount *findStored(const QString &keyOrUuid) const;
    bool keyMatches(const QString &keyOrUuid, const StoredMicrosoftAccount &account) const;
    bool sameAccountKey(const QString &left, const QString &right) const;
    void reloadFromDisk(bool allowSilentRefresh);
    void clearRefreshTask();
    void clearSignInTask();

    AccountStore m_accounts;
    CredentialStore m_credentials;
    MicrosoftAuthSetup m_setup;
    AppController *m_app = nullptr;
    std::shared_ptr<MicrosoftAuth> m_auth;
    QThreadPool m_pool;

    QVector<StoredMicrosoftAccount> m_microsoftAccounts;
    MicrosoftIdentity m_identity;
    QString m_selectedMicrosoftKey;  // 选中的微软账号键；空表示当前不是微软账号
    QString m_needsReloginKey;       // 刷新失败/缺少凭据的微软账号键
    QString m_refreshTargetKey;
    bool m_refreshAutomatic = false;
    bool m_refreshCancelRequested = false;
    bool m_refreshPending = false;

    bool m_signInPending = false;
    bool m_cancelRequested = false;
    bool m_cancelSilent = false;
    AccountsText m_cancelReason;
    AccountsText m_cancelSuggestion;
    QString m_taskId;
    QString m_refreshTaskId;

    bool m_deviceCodeMode = false;
    QString m_deviceCode;
    QString m_deviceVerificationUri;
    int m_deviceRemaining = 0;
    QTimer m_deviceCodeTimer;
    // 刷新任务启动时会重置 MicrosoftAuth 的取消标志：取消刷新期间持续重设，避免早期取消被吞掉。
    QTimer m_refreshCancelTimer;

    AccountsText m_statusText;
    AccountsText m_failureText;
    AccountsText m_failureSuggestion;
    AccountsText m_failureSuffix;

    QFutureWatcher<MicrosoftAuthResult> m_signInWatcher;
    QFutureWatcher<MicrosoftAuthResult> m_refreshWatcher;

    std::function<void(const QString &)> m_clipboardWriter;
    std::function<bool(const QUrl &)> m_urlOpener;
    bool m_shuttingDown = false;
};