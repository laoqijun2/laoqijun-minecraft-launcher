#include "accountscontroller.h"

#include "appcontroller.h"
#include "i18n.h"
#include "launch.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QMetaObject>
#include <QUrl>
#include <QtConcurrentRun>

namespace {

i18n::Message defaultCancelReason()
{
    return i18n::message("accounts.common.cancel.reason");
}

i18n::Message defaultCancelSuggestion()
{
    return i18n::message("accounts.common.cancel.suggestion");
}

} // namespace

AccountsController::AccountsController(const MicrosoftAuthSetup &setup, AppController *app,
                                       QObject *parent)
    : QObject(parent)
    , m_accounts()
    , m_credentials()
    , m_setup(setup)
    , m_app(app)
    , m_auth(std::make_shared<MicrosoftAuth>())
{
    // 语言热切换：状态/失败文案按稳定键保存、读取时渲染，这里只重新广播只读 NOTIFY 信号。
    if (I18n *context = I18n::instance())
        connect(context, &I18n::languageChanged, this, &AccountsController::retranslate);
    m_pool.setMaxThreadCount(2);
    connect(&m_signInWatcher, &QFutureWatcher<MicrosoftAuthResult>::finished, this,
            &AccountsController::signInFinished);
    connect(&m_refreshWatcher, &QFutureWatcher<MicrosoftAuthResult>::finished, this,
            &AccountsController::refreshFinished);
    m_deviceCodeTimer.setInterval(1000);
    connect(&m_deviceCodeTimer, &QTimer::timeout, this, &AccountsController::deviceCodeTick);
    m_refreshCancelTimer.setInterval(20);
    connect(&m_refreshCancelTimer, &QTimer::timeout, this, [this] {
        if (!m_refreshPending || !m_auth) {
            m_refreshCancelTimer.stop();
            return;
        }
        m_auth->cancel();
    });

    // 设备码与阶段提示可能来自后台线程：排队回 GUI 线程再更新；控制器析构后自动忽略。
    m_auth->setDeviceCodeHandler(
        [guard = QPointer<AccountsController>(this)](const QString &userCode,
                                                     const QUrl &verificationUri,
                                                     int expiresInSeconds) {
            if (!guard) return;
            const QString uri = verificationUri.toString();
            QMetaObject::invokeMethod(
                guard.data(),
                [guard, userCode, uri, expiresInSeconds] {
                    if (!guard || guard->m_shuttingDown || !guard->m_signInPending) return;
                    guard->showDeviceCode(userCode, uri, expiresInSeconds);
                },
                Qt::QueuedConnection);
        });
    m_auth->setStatusHandler([guard = QPointer<AccountsController>(this)](const QString &status) {
        if (!guard) return;
        QMetaObject::invokeMethod(
            guard.data(),
            [guard, status] {
                // 设备码已经显示时保留代码与提示，阶段提示只在还没拿到代码时出现。
                if (!guard || guard->m_shuttingDown || !guard->m_signInPending) return;
                if (!guard->m_deviceCode.isEmpty()) return;
                guard->setStatus(AccountsText(i18n::Message::raw(status)));
            },
            Qt::QueuedConnection);
    });

    configureAuth();
    refresh();
}

AccountsController::~AccountsController()
{
    m_shuttingDown = true;
    if (m_auth) m_auth->cancel();
    m_deviceCodeTimer.stop();
    m_refreshCancelTimer.stop();
    clearSignInTask();
    clearRefreshTask();
    m_signInWatcher.disconnect(this);
    m_refreshWatcher.disconnect(this);
    m_pool.clear();
    m_pool.waitForDone(1500);
}

void AccountsController::setMicrosoftAuthSetup(const MicrosoftAuthSetup &setup)
{
    m_setup = setup;
    configureAuth();
    emit authSetupChanged();
    emit credentialProtectionChanged();
    if (m_setup.enableCredentialPersistence && m_setup.config.configured())
        refresh();
}

void AccountsController::setAppController(AppController *app)
{
    m_app = app;
}

void AccountsController::setClipboardWriter(std::function<void(const QString &)> writer)
{
    m_clipboardWriter = std::move(writer);
}

void AccountsController::setUrlOpener(std::function<bool(const QUrl &)> opener)
{
    m_urlOpener = std::move(opener);
}

bool AccountsController::cancelBackgroundWorkAndWait(int waitMs)
{
    m_shuttingDown = true;
    m_deviceCodeTimer.stop();
    m_refreshCancelTimer.stop();
    clearSignInTask();
    clearRefreshTask();
    if (m_auth) m_auth->cancel();
    m_pool.clear();
    // refresh() 启动时会重置微软登录的取消标志：等待期间持续重设，
    // 保证「刚开始刷新就取消/退出」不会拖到网络超时。
    QElapsedTimer timer;
    timer.start();
    const int budget = qMax(0, waitMs);
    while (timer.elapsed() < budget) {
        if (m_auth) m_auth->cancel();
        if (m_pool.waitForDone(10)) return true;
    }
    return m_pool.waitForDone(0);
}

void AccountsController::configureAuth()
{
    ensureAuth();
    m_auth->setConfig(m_setup.config);
    m_auth->setHttp(m_setup.http);
    m_auth->setBrowser(m_setup.browser);
    m_auth->setCallbackFactory(m_setup.callback);
}

void AccountsController::ensureAuth()
{
    if (!m_auth) m_auth = std::make_shared<MicrosoftAuth>();
}

// ---- 状态查询 ----

bool AccountsController::selectedIsMicrosoft() const
{
    return !m_selectedMicrosoftKey.isEmpty();
}

const StoredMicrosoftAccount *AccountsController::findStored(const QString &keyOrUuid) const
{
    if (keyOrUuid.isEmpty()) return nullptr;
    for (const auto &account : m_microsoftAccounts) {
        if (account.key == keyOrUuid || account.uuid == keyOrUuid) return &account;
    }
    return nullptr;
}

bool AccountsController::sameAccountKey(const QString &left, const QString &right) const
{
    if (left.isEmpty() || right.isEmpty()) return false;
    if (left == right) return true;
    const auto *a = findStored(left);
    const auto *b = findStored(right);
    if (a && b && a->uuid == b->uuid) return true;
    return false;
}

bool AccountsController::keyMatches(const QString &keyOrUuid, const StoredMicrosoftAccount &account) const
{
    return !keyOrUuid.isEmpty() && (keyOrUuid == account.key || keyOrUuid == account.uuid);
}

QString AccountsController::selectedMicrosoftUuid() const
{
    if (const auto *saved = findStored(m_selectedMicrosoftKey)) return saved->uuid;
    if (m_identity.isValid() && m_identity.uuid == m_selectedMicrosoftKey) return m_identity.uuid;
    return m_selectedMicrosoftKey;
}

bool AccountsController::identityMatchesSelected() const
{
    if (!m_identity.isValid() || m_selectedMicrosoftKey.isEmpty()) return false;
    if (m_identity.uuid == m_selectedMicrosoftKey) return true;
    const auto *saved = findStored(m_selectedMicrosoftKey);
    return saved && saved->uuid == m_identity.uuid;
}

LaunchIdentity AccountsController::currentIdentity() const
{
    LaunchIdentity identity;
    if (selectedIsMicrosoft()) {
        // 需要重新登录的微软账号不提供身份，也绝不回落为同名离线身份。
        if (identityMatchesSelected()) {
            identity.username = m_identity.name;
            identity.uuid = m_identity.uuid;
            identity.accessToken = m_identity.accessToken;
            identity.userType = "msa";
            identity.xuid = m_identity.xuid;
            identity.clientId = m_setup.config.clientId;
            identity.online = true;
        }
        return identity;
    }
    const auto offline = m_accounts.selected();
    if (offline.isValid()) identity.username = offline.name;
    return identity;
}

QString AccountsController::currentAccountName() const
{
    if (selectedIsMicrosoft()) {
        if (identityMatchesSelected()) return m_identity.name;
        if (const auto *saved = findStored(m_selectedMicrosoftKey)) return saved->name;
        return {};
    }
    return m_accounts.selected().name;
}

QString AccountsController::currentAccountKind() const
{
    if (selectedIsMicrosoft()) return "microsoft";
    if (m_accounts.selected().isValid()) return "offline";
    return "none";
}

bool AccountsController::signedInMicrosoft() const
{
    return selectedIsMicrosoft() && identityMatchesSelected();
}

QString AccountsController::credentialProtection() const
{
    if (!m_setup.enableCredentialPersistence) return "disabled";
    return m_credentials.protectionLevel();
}

QString AccountsController::credentialProtectionText() const
{
    if (!m_setup.enableCredentialPersistence) return i18n::text("accounts.controller.protection.disabled");
    return m_credentials.useSystemStore() ? i18n::text("accounts.controller.protection.system")
                                          : i18n::text("accounts.controller.protection.local");
}

QStringList AccountsController::offlineAccounts() const
{
    QStringList names;
    for (const auto &account : m_accounts.accounts()) names << account.name;
    return names;
}

QVariantList AccountsController::offlineAccountList() const
{
    QVariantList list;
    const QString selected = m_accounts.selected().uuid;
    const bool offlineSelected = !selectedIsMicrosoft();
    for (const auto &account : m_accounts.accounts()) {
        QVariantMap item;
        item.insert("key", account.uuid);
        item.insert("uuid", account.uuid);
        item.insert("name", account.name);
        item.insert("selected", offlineSelected && account.uuid == selected);
        list << item;
    }
    return list;
}

QVariantList AccountsController::microsoftAccountList() const
{
    QVariantList list;
    bool sessionShown = false;
    for (const auto &saved : m_microsoftAccounts) {
        const bool online = m_identity.isValid() && m_identity.uuid == saved.uuid;
        QVariantMap item;
        item.insert("key", "msa:" + saved.key);
        item.insert("rawKey", saved.key);
        item.insert("name", saved.name);
        item.insert("uuid", saved.uuid);
        item.insert("selected", selectedIsMicrosoft() && keyMatches(m_selectedMicrosoftKey, saved));
        item.insert("online", online);
        item.insert("needsRelogin", !online && keyMatches(m_needsReloginKey, saved));
        item.insert("sessionOnly", false);
        list << item;
    }
    // 会话级登录（未启用持久化，或刚登录但凭据未写入）：当前在线身份未出现在已保存列表时补一行。
    if (m_identity.isValid() && !findStored(m_identity.uuid)) {
        QVariantMap item;
        item.insert("key", "msa:" + m_identity.uuid);
        item.insert("rawKey", m_identity.uuid);
        item.insert("name", m_identity.name);
        item.insert("uuid", m_identity.uuid);
        item.insert("selected", selectedIsMicrosoft() && m_selectedMicrosoftKey == m_identity.uuid);
        item.insert("online", true);
        item.insert("needsRelogin", false);
        item.insert("sessionOnly", true);
        list << item;
        sessionShown = true;
    }
    Q_UNUSED(sessionShown);
    return list;
}

QString AccountsController::selectedAccountKey() const
{
    if (selectedIsMicrosoft()) return "msa:" + m_selectedMicrosoftKey;
    const auto offline = m_accounts.selected();
    return offline.isValid() ? offline.uuid : QString();
}

bool AccountsController::microsoftNeedsRelogin() const
{
    if (!selectedIsMicrosoft() || identityMatchesSelected()) return false;
    return sameAccountKey(m_needsReloginKey, m_selectedMicrosoftKey);
}

void AccountsController::persistSelection()
{
    if (!m_setup.enableCredentialPersistence) return;
    saveCredentialSelection(m_selectedMicrosoftKey);
}

void AccountsController::setStatus(const AccountsText &text)
{
    if (m_statusText.render() == text.render()) return;
    m_statusText = text;
    emit statusChanged();
}

void AccountsController::clearFailure()
{
    if (m_failureText.isEmpty() && m_failureSuggestion.isEmpty() && m_failureSuffix.isEmpty()) return;
    m_failureText.clear();
    m_failureSuggestion.clear();
    m_failureSuffix.clear();
    emit failureChanged();
}

void AccountsController::setFailure(const AccountsText &reason, const AccountsText &suggestion,
                                    const AccountsText &status, const AccountsText &suffix)
{
    const AccountsText safeReason = reason.isEmpty()
        ? AccountsText(i18n::message("accounts.controller.error.generic")) : reason;
    const bool changed = m_failureText.render() != safeReason.render()
        || m_failureSuggestion.render() != suggestion.render()
        || m_failureSuffix.render() != suffix.render();
    m_failureText = safeReason;
    m_failureSuggestion = suggestion;
    m_failureSuffix = suffix;
    if (changed) emit failureChanged();
    setStatus(status);
}

void AccountsController::retranslate()
{
    // 语言热切换只重新广播与译文有关的只读状态；不触发任何操作，也不清空编辑。
    emit statusChanged();
    emit failureChanged();
    emit credentialProtectionChanged();
}

void AccountsController::showMicrosoftFailure(const MicrosoftAuthResult &result,
                                              const AccountsText &suffix)
{
    // 稳定键消息在 getter 渲染；恢复建议后若有后缀，用同一稳定状态在渲染时拼接。
    const AccountsText reason = !result.reason.isEmpty()
        ? AccountsText(i18n::Message::raw(redactSecrets(result.reason)))
        : AccountsText(i18n::message("accounts.controller.error.microsoft_incomplete"));
    const AccountsText suggestion = !result.suggestion.isEmpty()
        ? AccountsText(i18n::Message::raw(result.suggestion)) : AccountsText(defaultCancelSuggestion());
    setFailure(reason, suggestion, i18n::message("accounts.controller.status.microsoft_incomplete"),
               suffix);
}

// ---- 持久化恢复 ----

void AccountsController::reloadFromDisk(bool allowSilentRefresh)
{
    m_accounts.load();
    const OfflineAccount offline = m_accounts.selected();

    if (!m_setup.enableCredentialPersistence) {
        // 仅会话：不读写凭据库。当前仍是有效会话身份时保留它；否则回到已选离线账号或空选择。
        if (!m_selectedMicrosoftKey.isEmpty()) {
            if (m_identity.isValid() && m_identity.uuid == m_selectedMicrosoftKey) return;
            m_selectedMicrosoftKey.clear();
        }
        m_needsReloginKey.clear();
        return;
    }

    QString error;
    QVector<StoredMicrosoftAccount> stored;
    if (!m_credentials.loadAccounts(&stored, &error)) {
        setFailure(i18n::message("accounts.controller.error.read_saved_credentials", QVariantList{error}),
                   i18n::message("accounts.controller.suggestion.read_saved_credentials"),
                   i18n::message("accounts.controller.status.read_saved_credentials_failed"));
        return;
    }
    m_microsoftAccounts = stored;
    const QString savedKey = loadCredentialSelection();

    // 选择优先级：有效的持久化微软选择 > 内存中的微软选择 > 已选离线账号 > 第一个已保存微软账号。
    QString selected;
    if (!savedKey.isEmpty() && findStored(savedKey)) {
        selected = findStored(savedKey)->key;
    } else if (!m_selectedMicrosoftKey.isEmpty() && findStored(m_selectedMicrosoftKey)) {
        selected = findStored(m_selectedMicrosoftKey)->key;
    } else if (offline.isValid()) {
        selected.clear();
        if (!savedKey.isEmpty()) saveCredentialSelection(QString());
    } else if (!m_microsoftAccounts.isEmpty()) {
        selected = m_microsoftAccounts.first().key;
    }
    m_selectedMicrosoftKey = selected;
    if (selected.isEmpty()) {
        m_needsReloginKey.clear();
        m_identity = MicrosoftIdentity{};
        return;
    }

    // 选中的微软账号已有本会话刷新过的有效在线身份：直接保留。
    if (m_identity.isValid() && m_identity.uuid == selectedMicrosoftUuid()) {
        if (!sameAccountKey(m_needsReloginKey, m_selectedMicrosoftKey)) m_needsReloginKey.clear();
        return;
    }
    m_identity = MicrosoftIdentity{};
    if (sameAccountKey(m_needsReloginKey, m_selectedMicrosoftKey)) {
        // 之前已确认需要重新登录：保留账号与标记，等待玩家刷新或重新登录。
        return;
    }
    m_needsReloginKey.clear();
    const auto *saved = findStored(m_selectedMicrosoftKey);
    if (!saved) return;
    if (saved->refreshToken.isEmpty()) {
        m_needsReloginKey = saved->key;
        setFailure(i18n::message("accounts.controller.error.microsoft_relogin_required", QVariantList{saved->name}),
                   i18n::message("accounts.controller.suggestion.microsoft_relogin"),
                   i18n::message("accounts.controller.error.microsoft_relogin_required", QVariantList{saved->name}));
        return;
    }
    if (allowSilentRefresh) {
        setStatus(i18n::message("accounts.controller.status.restoring_microsoft", QVariantList{saved->name}));
        startRefresh(saved->refreshToken, saved->key, true);
    }
}

void AccountsController::refresh()
{
    if (m_shuttingDown) return;
    if (m_signInPending || m_refreshPending) {
        // 登录/刷新进行中不重载凭据与选择，避免覆盖进行中的身份；离线账号仍重新读取。
        m_accounts.load();
        emit accountsChanged();
        emit currentIdentityChanged();
        emit credentialProtectionChanged();
        emit authSetupChanged();
        return;
    }
    clearFailure();
    setStatus(AccountsText());
    reloadFromDisk(true);
    emit accountsChanged();
    emit currentIdentityChanged();
    emit signInStateChanged();
    emit credentialProtectionChanged();
    emit authSetupChanged();
    emit deviceCodeChanged();
}

// ---- 离线账号 ----

bool AccountsController::createOrSelectOfflineAccount(const QString &name)
{
    if (m_shuttingDown) return false;
    if (m_signInPending) cancelSignInSilently();
    const QString clean = normalizedPlayerName(name);
    if (clean.isEmpty()) {
        setFailure(i18n::message("accounts.controller.error.invalid_player_name"),
                   i18n::message("accounts.controller.suggestion.fix_player_name"), i18n::message("accounts.controller.status.offline_not_saved"));
        return false;
    }
    bool existed = false;
    for (const auto &account : m_accounts.accounts()) {
        if (account.name == clean) existed = true;
    }
    QString error;
    const OfflineAccount saved = m_accounts.remember(clean, &error);
    if (!saved.isValid()) {
        setFailure(error.isEmpty() ? i18n::message("accounts.controller.error.save_offline_failed") : i18n::Message::raw(error),
                   i18n::message("accounts.controller.suggestion.save_offline_failed"), i18n::message("accounts.controller.status.offline_not_saved"));
        return false;
    }
    m_selectedMicrosoftKey.clear();
    m_needsReloginKey.clear();
    persistSelection();
    clearFailure();
    setStatus(existed ? i18n::message("accounts.controller.status.offline_selected", QVariantList{saved.name})
                      : i18n::message("accounts.controller.status.offline_saved", QVariantList{saved.name}));
    emit accountsChanged();
    emit currentIdentityChanged();
    return true;
}

bool AccountsController::renameOfflineAccount(const QString &key, const QString &newName)
{
    if (m_shuttingDown) return false;
    if (m_signInPending) cancelSignInSilently();
    OfflineAccount old;
    for (const auto &account : m_accounts.accounts()) {
        if (account.uuid == key || account.name == key) {
            old = account;
            break;
        }
    }
    if (!old.isValid()) {
        setFailure(i18n::message("accounts.common.error.offline_account_missing"), i18n::message("accounts.controller.suggestion.refresh_account_list"), i18n::message("accounts.controller.status.offline_not_renamed"));
        return false;
    }
    const QString clean = normalizedPlayerName(newName);
    if (clean.isEmpty()) {
        setFailure(i18n::message("accounts.controller.error.invalid_player_name"),
                   i18n::message("accounts.controller.suggestion.fix_player_name"), i18n::message("accounts.controller.status.offline_not_renamed"));
        return false;
    }
    if (clean == old.name) {
        clearFailure();
        setStatus(i18n::message("accounts.controller.status.offline_unchanged", QVariantList{old.name}));
        return true;
    }
    for (const auto &account : m_accounts.accounts()) {
        if (account.name == clean) {
            setFailure(i18n::message("accounts.controller.error.offline_name_taken", QVariantList{clean}),
                       i18n::message("accounts.controller.suggestion.offline_name_taken"), i18n::message("accounts.controller.status.offline_not_renamed"));
            return false;
        }
    }
    const bool currentOffline = !selectedIsMicrosoft() && m_accounts.selected().uuid == old.uuid;
    const bool wasOfflineChosen = m_accounts.selected().uuid == old.uuid;
    QString error;
    const OfflineAccount added = m_accounts.add(clean, &error);
    if (!added.isValid()) {
        setFailure(error.isEmpty() ? i18n::message("accounts.controller.error.save_offline_failed") : i18n::Message::raw(error),
                   i18n::message("accounts.controller.suggestion.check_data_dir_permissions"), i18n::message("accounts.controller.status.offline_not_renamed"));
        return false;
    }
    if (!m_accounts.remove(old.uuid, &error)) {
        m_accounts.remove(added.uuid);
        if (wasOfflineChosen) m_accounts.select(old.uuid);
        setFailure(error.isEmpty() ? i18n::message("accounts.controller.error.update_offline_failed") : i18n::Message::raw(error),
                   i18n::message("accounts.controller.suggestion.check_data_dir_permissions"), i18n::message("accounts.controller.status.offline_not_renamed"));
        return false;
    }
    if (wasOfflineChosen && !m_accounts.select(added.uuid, &error)) {
        setFailure(error.isEmpty() ? i18n::message("accounts.controller.error.save_offline_selection") : i18n::Message::raw(error),
                   i18n::message("accounts.controller.suggestion.check_data_dir_permissions"), i18n::message("accounts.controller.status.offline_renamed_selection_failed"));
        emit accountsChanged();
        emit currentIdentityChanged();
        return true;
    }
    clearFailure();
    setStatus(currentOffline
                  ? i18n::message("accounts.controller.status.offline_renamed_selected", QVariantList{old.name, added.name})
                  : i18n::message("accounts.controller.status.offline_renamed", QVariantList{old.name, added.name}));
    emit accountsChanged();
    emit currentIdentityChanged();
    return true;
}

bool AccountsController::removeOfflineAccount(const QString &keyOrName)
{
    if (m_shuttingDown) return false;
    if (m_signInPending) cancelSignInSilently();
    OfflineAccount target;
    for (const auto &account : m_accounts.accounts()) {
        if (account.uuid == keyOrName || account.name == keyOrName) {
            target = account;
            break;
        }
    }
    if (!target.isValid()) {
        setFailure(i18n::message("accounts.common.error.offline_account_missing"), i18n::message("accounts.controller.suggestion.refresh_account_list"), i18n::message("accounts.controller.status.offline_not_deleted"));
        return false;
    }
    const bool wasCurrent = !selectedIsMicrosoft() && m_accounts.selected().uuid == target.uuid;
    QString error;
    if (!m_accounts.remove(target.uuid, &error)) {
        setFailure(error.isEmpty() ? i18n::message("accounts.controller.error.delete_offline_failed") : i18n::Message::raw(error),
                   i18n::message("accounts.controller.suggestion.check_data_dir_permissions"), i18n::message("accounts.controller.status.offline_not_deleted"));
        return false;
    }
    clearFailure();
    setStatus(wasCurrent ? i18n::message("accounts.controller.status.offline_deleted_no_selection", QVariantList{target.name})
                        : i18n::message("accounts.controller.status.offline_deleted", QVariantList{target.name}));
    emit accountsChanged();
    emit currentIdentityChanged();
    return true;
}

bool AccountsController::selectAccount(const QString &key)
{
    if (m_shuttingDown || key.isEmpty()) return false;
    if (m_signInPending) cancelSignInSilently();

    if (key.startsWith("msa:")) {
        const QString raw = key.mid(4);
        const StoredMicrosoftAccount *saved = findStored(raw);
        const bool sessionMatch = m_identity.isValid() && m_identity.uuid == raw;
        if (!saved && !sessionMatch) {
            setFailure(i18n::message("accounts.controller.error.microsoft_account_not_found"),
                       i18n::message("accounts.controller.suggestion.microsoft_account_not_found"),
                       i18n::message("accounts.controller.status.microsoft_not_switched"));
            return false;
        }
        const QString newKey = saved ? saved->key : raw;
        const bool identityForTarget = m_identity.isValid()
            && (m_identity.uuid == raw || (saved && m_identity.uuid == saved->uuid));
        m_selectedMicrosoftKey = newKey;
        m_needsReloginKey.clear();
        persistSelection();
        clearFailure();
        if (identityForTarget) {
            emit accountsChanged();
            emit currentIdentityChanged();
            setStatus(i18n::message("accounts.controller.status.microsoft_selected", QVariantList{m_identity.name}));
            return true;
        }
        // 目标账号尚未在本会话刷新：清空旧身份，必要时后台静默刷新。
        m_identity = MicrosoftIdentity{};
        emit accountsChanged();
        emit currentIdentityChanged();
        if (saved && m_setup.enableCredentialPersistence) {
            if (!saved->refreshToken.isEmpty()) {
                setStatus(i18n::message("accounts.controller.status.refreshing_microsoft", QVariantList{saved->name}));
                startRefresh(saved->refreshToken, saved->key, false);
            } else {
                m_needsReloginKey = saved->key;
                setFailure(i18n::message("accounts.controller.error.microsoft_relogin_required", QVariantList{saved->name}),
                           i18n::message("accounts.controller.suggestion.microsoft_relogin"),
                           i18n::message("accounts.controller.error.microsoft_relogin_required", QVariantList{saved->name}));
            }
            return true;
        }
        m_needsReloginKey = newKey;
        setFailure(i18n::message("accounts.controller.error.microsoft_relogin_required", QVariantList{saved ? saved->name : raw}),
                   i18n::message("accounts.controller.suggestion.microsoft_relogin"),
                   i18n::message("accounts.controller.error.microsoft_relogin_required", QVariantList{saved ? saved->name : raw}));
        return true;
    }

    OfflineAccount target;
    for (const auto &account : m_accounts.accounts()) {
        if (account.uuid == key || account.name == key) {
            target = account;
            break;
        }
    }
    if (!target.isValid()) {
        setFailure(i18n::message("accounts.common.error.offline_account_missing"), i18n::message("accounts.controller.suggestion.create_offline_account"), i18n::message("accounts.controller.status.offline_not_switched"));
        return false;
    }
    QString error;
    if (!m_accounts.select(target.uuid, &error)) {
        setFailure(error.isEmpty() ? i18n::message("accounts.controller.error.save_offline_selection") : i18n::Message::raw(error),
                   i18n::message("accounts.controller.suggestion.check_data_dir_permissions"), i18n::message("accounts.controller.status.offline_not_switched"));
        return false;
    }
    m_selectedMicrosoftKey.clear();
    m_needsReloginKey.clear();
    persistSelection();
    clearFailure();
    setStatus(i18n::message("accounts.controller.status.offline_selected", QVariantList{target.name}));
    emit accountsChanged();
    emit currentIdentityChanged();
    return true;
}

// ---- 微软登录 ----

void AccountsController::signInMicrosoft()
{
    beginSignIn(MicrosoftAuthMode::Auto);
}

void AccountsController::signInWithDeviceCode()
{
    beginSignIn(MicrosoftAuthMode::DeviceCode);
}

void AccountsController::beginSignIn(MicrosoftAuthMode mode)
{
    if (m_shuttingDown) return;
    if (m_app && m_app->quitting()) return;
    if (m_signInPending) {
        cancelSignIn();
        return;
    }
    if (m_refreshPending) {
        setStatus(i18n::message("accounts.controller.status.refreshing_wait_to_sign_in"));
        return;
    }
    hideDeviceCodePanel();
    clearFailure();
    m_cancelRequested = false;
    m_cancelSilent = false;
    m_cancelReason.clear();
    m_cancelSuggestion.clear();
    configureAuth();
    m_auth->resetCancellation();
    m_signInPending = true;
    emit signInStateChanged();
    setStatus(mode == MicrosoftAuthMode::DeviceCode ? i18n::message("accounts.controller.status.device_code_requesting")
                                                    : i18n::message("accounts.controller.status.opening_browser"));
    if (m_app) {
        QPointer<AccountsController> guard(this);
        m_taskId = m_app->registerCancelableMessage("auth", i18n::message("accounts.controller.task.label"), [guard] {
            if (!guard) return;
            guard->m_cancelRequested = true;
            guard->m_cancelSilent = false;
            if (guard->m_auth) guard->m_auth->cancel();
        });
    }
    auto auth = m_auth;
    m_signInWatcher.setFuture(
        QtConcurrent::run(&m_pool, [auth, mode] { return auth->signIn(mode); }));
}

void AccountsController::cancelSignIn(const QString &reason)
{
    if (m_shuttingDown) return;
    if (!m_signInPending) {
        // 刷新进行中：取消刷新，不切换身份。
        if (m_refreshPending && m_auth) {
            m_refreshCancelRequested = true;
            m_refreshCancelTimer.start();
            m_auth->cancel();
            setStatus(i18n::message("accounts.controller.status.cancelling_refresh"));
        }
        return;
    }
    m_cancelRequested = true;
    m_cancelSilent = false;
    if (!reason.trimmed().isEmpty()) {
        m_cancelReason = i18n::Message::raw(reason.trimmed());
        m_cancelSuggestion = i18n::message("accounts.controller.suggestion.device_code_retry");
    } else {
        m_cancelReason = defaultCancelReason();
        m_cancelSuggestion = defaultCancelSuggestion();
    }
    hideDeviceCodePanel();
    setStatus(i18n::message("accounts.controller.status.cancelling_sign_in"));
    if (m_auth) m_auth->cancel();
}

void AccountsController::cancelSignInSilently()
{
    if (!m_signInPending) return;
    m_cancelRequested = true;
    m_cancelSilent = true;
    m_cancelReason.clear();
    m_cancelSuggestion.clear();
    hideDeviceCodePanel();
    setStatus(i18n::message("accounts.controller.status.cancelling_sign_in"));
    if (m_auth) m_auth->cancel();
}

void AccountsController::clearSignInTask()
{
    if (m_taskId.isEmpty()) return;
    if (m_app) m_app->removeCancelable(m_taskId);
    m_taskId.clear();
}

void AccountsController::clearRefreshTask()
{
    if (m_refreshTaskId.isEmpty()) return;
    if (m_app) m_app->removeCancelable(m_refreshTaskId);
    m_refreshTaskId.clear();
}

void AccountsController::signInFinished()
{
    clearSignInTask();
    if (m_shuttingDown) return;
    m_signInPending = false;
    hideDeviceCodePanel();
    emit signInStateChanged();
    const MicrosoftAuthResult result = m_signInWatcher.result();
    if (m_cancelRequested) {
        // 玩家/退出流程已要求取消：即使后台此刻刚好成功，也不切换身份。
        const bool silent = m_cancelSilent;
        m_cancelRequested = false;
        m_cancelSilent = false;
        const AccountsText reason = m_cancelReason.isEmpty() ? AccountsText(defaultCancelReason()) : m_cancelReason;
        const AccountsText suggestion = m_cancelSuggestion.isEmpty() ? AccountsText(defaultCancelSuggestion())
                                                                : m_cancelSuggestion;
        m_cancelReason.clear();
        m_cancelSuggestion.clear();
        if (!silent) setFailure(reason, suggestion, i18n::message("accounts.controller.status.microsoft_incomplete"));
        return;
    }
    if (result.ok()) {
        applySignInSuccess(result.identity);
        return;
    }
    showMicrosoftFailure(result);
}

void AccountsController::applySignInSuccess(const MicrosoftIdentity &identity)
{
    const StoredMicrosoftAccount stored = StoredMicrosoftAccount::fromIdentity(identity);
    m_identity = identity;
    m_needsReloginKey.clear();
    m_selectedMicrosoftKey = stored.key;
    clearFailure();

    if (!m_setup.enableCredentialPersistence) {
        // 仅本次会话：不写凭据库与账号文件，不保存选择；列表由当前在线身份显示。
        setStatus(i18n::message("accounts.controller.status.microsoft_start_identity", QVariantList{identity.name}));
        emit accountsChanged();
        emit currentIdentityChanged();
        return;
    }

    const QVector<StoredMicrosoftAccount> previous = m_microsoftAccounts;
    // 同一 Minecraft 身份只保留一条记录：旧的其它键（如 home account id）被新键取代。
    for (int index = m_microsoftAccounts.size() - 1; index >= 0; --index) {
        if (m_microsoftAccounts.at(index).uuid == stored.uuid) m_microsoftAccounts.removeAt(index);
    }
    m_microsoftAccounts.append(stored);
    QString error;
    bool persisted = m_credentials.saveAccounts(m_microsoftAccounts, &error);
    if (persisted) persisted = saveCredentialSelection(m_selectedMicrosoftKey);
    if (!persisted) {
        m_microsoftAccounts = previous;
        saveCredentialSelection(m_selectedMicrosoftKey);
        setStatus(AccountsText::fromBuilder([error] {
            return error.isEmpty()
                ? i18n::text("accounts.controller.status.microsoft_persist_failed")
                      .arg(i18n::text("accounts.controller.error.save_login_credentials"))
                : i18n::text("accounts.controller.status.microsoft_persist_failed").arg(error);
        }));
        emit accountsChanged();
        emit currentIdentityChanged();
        emit credentialProtectionChanged();
        return;
    }
    setStatus(i18n::message("accounts.controller.status.microsoft_start_identity", QVariantList{identity.name}));
    emit accountsChanged();
    emit currentIdentityChanged();
    emit credentialProtectionChanged();
}

// ---- 静默/手动刷新 ----

void AccountsController::startRefresh(const QString &refreshToken, const QString &key,
                                      bool automatic)
{
    if (m_shuttingDown || m_refreshPending || m_signInPending || refreshToken.isEmpty()) return;
    if (m_app && m_app->quitting()) return;
    configureAuth();
    m_refreshTargetKey = key;
    m_refreshAutomatic = automatic;
    m_refreshCancelRequested = false;
    m_refreshPending = true;
    emit signInStateChanged();
    if (m_app) {
        QPointer<AccountsController> guard(this);
        m_refreshTaskId = m_app->registerCancelableMessage("auth", i18n::message("accounts.controller.task.label"), [guard] {
            if (!guard) return;
            guard->m_refreshCancelRequested = true;
            guard->m_refreshCancelTimer.start();
            if (guard->m_auth) guard->m_auth->cancel();
        });
    }
    auto auth = m_auth;
    m_refreshWatcher.setFuture(
        QtConcurrent::run(&m_pool, [auth, refreshToken] { return auth->refresh(refreshToken); }));
}

void AccountsController::refreshMicrosoftAccount(const QString &key)
{
    if (m_shuttingDown) return;
    if (m_signInPending) {
        setStatus(i18n::message("accounts.controller.status.sign_in_in_progress"));
        return;
    }
    if (m_refreshPending) {
        setStatus(i18n::message("accounts.controller.status.refresh_in_progress"));
        return;
    }
    QString raw = key.trimmed();
    if (raw.startsWith("msa:")) raw = raw.mid(4);
    if (!raw.isEmpty()) {
        const StoredMicrosoftAccount *saved = findStored(raw);
        const bool session = m_identity.isValid() && m_identity.uuid == raw;
        if (!saved && !session) {
            setFailure(i18n::message("accounts.controller.error.microsoft_not_found_refresh"),
                       i18n::message("accounts.controller.suggestion.microsoft_account_not_found"),
                       i18n::message("accounts.controller.status.microsoft_not_refreshed"));
            return;
        }
        const QString targetKey = saved ? saved->key : raw;
        if (!selectedIsMicrosoft() || !sameAccountKey(m_selectedMicrosoftKey, targetKey)) {
            m_selectedMicrosoftKey = targetKey;
            m_needsReloginKey.clear();
            if (!(m_identity.isValid()
                  && (m_identity.uuid == targetKey || (saved && m_identity.uuid == saved->uuid)))) {
                m_identity = MicrosoftIdentity{};
            }
            persistSelection();
            emit accountsChanged();
            emit currentIdentityChanged();
        }
    } else if (!selectedIsMicrosoft()) {
        setFailure(i18n::message("accounts.controller.error.no_microsoft_account_to_refresh"),
                   i18n::message("accounts.controller.suggestion.select_microsoft_account"), i18n::message("accounts.controller.status.microsoft_not_refreshed"));
        return;
    }

    const StoredMicrosoftAccount *saved = findStored(m_selectedMicrosoftKey);
    const bool identityForSelected = identityMatchesSelected();
    QString token;
    if (saved && !saved->refreshToken.isEmpty())
        token = saved->refreshToken;
    else if (identityForSelected && !m_identity.refreshToken.isEmpty())
        token = m_identity.refreshToken;
    const QString displayName = saved ? saved->name
                                      : (identityForSelected ? m_identity.name : m_selectedMicrosoftKey);
    if (token.isEmpty()) {
        m_needsReloginKey = m_selectedMicrosoftKey;
        setFailure(i18n::message("accounts.controller.error.microsoft_no_refresh_token", QVariantList{displayName}),
                   i18n::message("accounts.controller.suggestion.microsoft_relogin"),
                   i18n::message("accounts.controller.error.microsoft_relogin_required", QVariantList{displayName}));
        emit accountsChanged();
        emit currentIdentityChanged();
        return;
    }
    setStatus(i18n::message("accounts.controller.status.refreshing_microsoft", QVariantList{displayName}));
    startRefresh(token, m_selectedMicrosoftKey, false);
}

void AccountsController::applyRefreshSuccess(const MicrosoftIdentity &identity,
                                             const QString &targetKey)
{
    m_identity = identity;
    m_needsReloginKey.clear();
    const QVector<StoredMicrosoftAccount> previous = m_microsoftAccounts;
    bool found = false;
    for (auto &saved : m_microsoftAccounts) {
        if ((!targetKey.isEmpty() && (saved.key == targetKey || saved.uuid == targetKey))
            || saved.uuid == identity.uuid) {
            saved = StoredMicrosoftAccount::fromIdentity(identity);
            found = true;
            break;
        }
    }
    if (!found && m_setup.enableCredentialPersistence) {
        m_microsoftAccounts.append(StoredMicrosoftAccount::fromIdentity(identity));
    }
    m_selectedMicrosoftKey = identity.uuid;
    bool persisted = true;
    QString error;
    if (m_setup.enableCredentialPersistence) {
        persisted = m_credentials.saveAccounts(m_microsoftAccounts, &error);
        if (persisted) persisted = saveCredentialSelection(m_selectedMicrosoftKey);
        if (!persisted) m_microsoftAccounts = previous;
    }
    clearFailure();
    const QString protection = m_credentials.protectionLevel();
    if (!persisted) {
        setStatus(AccountsText::fromBuilder([identity, error] {
            const QString detail = error.isEmpty()
                ? i18n::text("accounts.controller.error.save_login_credentials") : error;
            return i18n::text("accounts.controller.status.microsoft_refreshed_persist_failed")
                .arg(identity.name, detail);
        }));
    } else if (m_refreshAutomatic) {
        setStatus(AccountsText::fromBuilder([this, identity, protection] {
            return i18n::text("accounts.controller.status.microsoft_restored")
                .arg(identity.name, m_setup.enableCredentialPersistence
                                        ? protection
                                        : i18n::text("accounts.controller.protection.not_enabled"));
        }));
    } else {
        setStatus(AccountsText::fromBuilder([this, identity, protection] {
            return i18n::text("accounts.controller.status.microsoft_refreshed")
                .arg(identity.name, m_setup.enableCredentialPersistence
                                        ? protection
                                        : i18n::text("accounts.controller.protection.not_enabled"));
        }));
    }
    emit accountsChanged();
    emit currentIdentityChanged();
    emit credentialProtectionChanged();
}

void AccountsController::refreshFinished()
{
    clearRefreshTask();
    m_refreshCancelTimer.stop();
    if (m_shuttingDown) return;
    m_refreshPending = false;
    const QString targetKey = m_refreshTargetKey;
    m_refreshTargetKey.clear();
    const MicrosoftAuthResult result = m_refreshWatcher.result();
    const bool cancelled = m_refreshCancelRequested;
    m_refreshCancelRequested = false;
    emit signInStateChanged();

    if (cancelled) {
        m_refreshAutomatic = false;
        // 取消刷新不当作登录失败；保留已有在线身份。没有有效身份时标记需重新登录，
        // 绝不自动改用离线账号。
        if (identityMatchesSelected()) {
            setStatus(i18n::message("accounts.controller.status.refresh_cancelled_identity_kept"));
        } else if (selectedIsMicrosoft()) {
            m_needsReloginKey = m_selectedMicrosoftKey;
            setStatus(i18n::message("accounts.controller.status.refresh_cancelled_relogin_required"));
            emit accountsChanged();
            emit currentIdentityChanged();
        } else {
            setStatus(i18n::message("accounts.controller.status.refresh_cancelled"));
        }
        return;
    }

    if (result.ok()) {
        applyRefreshSuccess(result.identity, targetKey);
        m_refreshAutomatic = false;
        return;
    }
    m_refreshAutomatic = false;

    // 刷新失败：保留所选微软账号并标记需要重新登录，绝不自动改用离线身份。
    if (selectedIsMicrosoft()) {
        QString key = m_selectedMicrosoftKey;
        if (!findStored(key)) {
            const auto *byTarget = findStored(targetKey);
            if (byTarget)
                key = byTarget->key;
            else if (!m_microsoftAccounts.isEmpty())
                key = m_microsoftAccounts.first().key;
        }
        m_selectedMicrosoftKey = key;
        m_identity = MicrosoftIdentity{};
        m_needsReloginKey = m_selectedMicrosoftKey;
        persistSelection();
    } else {
        m_identity = MicrosoftIdentity{};
        m_needsReloginKey.clear();
    }
    showMicrosoftFailure(result, i18n::message("accounts.controller.suggestion.relogin_suffix"));
    emit accountsChanged();
    emit currentIdentityChanged();
}

// ---- 设备码 ----

void AccountsController::showDeviceCode(const QString &code, const QString &uri, int expiresIn)
{
    m_deviceCodeMode = true;
    m_deviceCode = code;
    m_deviceVerificationUri = uri;
    m_deviceRemaining = qMax(0, expiresIn);
    m_deviceCodeTimer.start();
    emit deviceCodeChanged();
    setStatus(i18n::message("accounts.controller.status.device_code_instructions", QVariantList{uri, code, m_deviceRemaining}));
}

void AccountsController::hideDeviceCodePanel()
{
    m_deviceCodeTimer.stop();
    const bool changed = m_deviceCodeMode || !m_deviceCode.isEmpty()
        || !m_deviceVerificationUri.isEmpty() || m_deviceRemaining != 0;
    m_deviceCodeMode = false;
    m_deviceCode.clear();
    m_deviceVerificationUri.clear();
    m_deviceRemaining = 0;
    if (changed) emit deviceCodeChanged();
}

void AccountsController::deviceCodeTick()
{
    if (!m_signInPending || m_deviceCode.isEmpty()) {
        m_deviceCodeTimer.stop();
        return;
    }
    m_deviceRemaining = qMax(0, m_deviceRemaining - 1);
    emit deviceCodeChanged();
    if (m_deviceRemaining > 0) return;
    m_deviceCodeTimer.stop();
    m_cancelRequested = true;
    m_cancelSilent = false;
    m_cancelReason = i18n::message("accounts.controller.error.device_code_expired");
    m_cancelSuggestion = i18n::message("accounts.controller.suggestion.device_code_retry");
    hideDeviceCodePanel();
    if (m_auth) m_auth->cancel();
    setFailure(m_cancelReason, m_cancelSuggestion, i18n::message("accounts.controller.status.microsoft_incomplete"));
}

void AccountsController::copyDeviceCode()
{
    if (m_deviceCode.isEmpty()) return;
    if (m_clipboardWriter) {
        m_clipboardWriter(m_deviceCode);
    } else if (auto *gui = qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        if (auto *clipboard = gui->clipboard()) clipboard->setText(m_deviceCode);
    }
    setStatus(i18n::message("accounts.controller.status.device_code_copied"));
}

void AccountsController::openDeviceVerificationUri()
{
    if (m_deviceVerificationUri.isEmpty()) return;
    const QUrl uri(m_deviceVerificationUri);
    if (!msauth::isOfficialVerificationUri(uri)) {
        setFailure(i18n::message("accounts.controller.error.verification_uri_not_official"),
                   i18n::message("accounts.controller.suggestion.verification_uri_not_official"), i18n::message("accounts.controller.status.verification_uri_not_opened"));
        return;
    }
    if (m_urlOpener) {
        m_urlOpener(uri);
    } else {
        QDesktopServices::openUrl(uri);
    }
}

// ---- 登出 ----

void AccountsController::signOutMicrosoftAccount(const QString &key)
{
    if (m_shuttingDown) return;
    if (m_signInPending) cancelSignInSilently();
    QString raw = key.trimmed();
    if (raw.startsWith("msa:")) raw = raw.mid(4);
    if (raw.isEmpty()) {
        if (!selectedIsMicrosoft()) {
            setFailure(i18n::message("accounts.controller.error.no_microsoft_account_to_sign_out"),
                       i18n::message("accounts.controller.suggestion.select_microsoft_account_to_sign_out"), i18n::message("accounts.controller.status.microsoft_not_signed_out"));
            return;
        }
        raw = m_selectedMicrosoftKey;
    }
    const StoredMicrosoftAccount *found = findStored(raw);
    const bool sessionIdentity = m_identity.isValid() && m_identity.uuid == raw;
    if (!found && !sessionIdentity) {
        setFailure(i18n::message("accounts.controller.error.microsoft_not_found_sign_out"),
                   i18n::message("accounts.controller.suggestion.refresh_saved_accounts"), i18n::message("accounts.controller.status.microsoft_not_signed_out"));
        return;
    }
    const StoredMicrosoftAccount saved = found ? *found : StoredMicrosoftAccount{};
    const QString removeKey = found ? saved.key : raw;
    const QString accountName = found ? saved.name : m_identity.name;
    const QString accountUuid = found ? saved.uuid : raw;
    const bool removingSelected = selectedIsMicrosoft()
        && (m_selectedMicrosoftKey == removeKey || m_selectedMicrosoftKey == accountUuid
            || (m_identity.isValid() && m_identity.uuid == accountUuid));

    if (found) {
        QString error;
        if (!m_credentials.removeAccount(removeKey, &error)) {
            setFailure(AccountsText::fromBuilder([error] {
                           return i18n::text("accounts.controller.error.delete_saved_credentials")
                               .arg(error.isEmpty()
                                        ? i18n::text("accounts.controller.error.unknown_reason") : error);
                       }),
                       i18n::message("accounts.controller.suggestion.check_credentials_permissions"),
                       i18n::message("accounts.controller.status.microsoft_not_signed_out"));
            return;
        }
        for (int index = m_microsoftAccounts.size() - 1; index >= 0; --index) {
            if (m_microsoftAccounts.at(index).key == removeKey
                || m_microsoftAccounts.at(index).uuid == accountUuid)
                m_microsoftAccounts.removeAt(index);
        }
    }

    if (!removingSelected) {
        // 退出非当前选中的已保存账号：当前身份与选择保持不变。
        clearFailure();
        setStatus(i18n::message("accounts.controller.status.microsoft_signed_out", QVariantList{accountName}));
        emit accountsChanged();
        return;
    }

    if (m_identity.isValid() && m_identity.uuid == accountUuid) m_identity = MicrosoftIdentity{};
    m_needsReloginKey.clear();
    const OfflineAccount offline = m_accounts.selected();
    bool startedRefresh = false;
    if (offline.isValid()) {
        m_selectedMicrosoftKey.clear();
        persistSelection();
        clearFailure();
        setStatus(i18n::message("accounts.controller.status.microsoft_signed_out_back_to_offline"));
    } else if (!m_microsoftAccounts.isEmpty()) {
        const StoredMicrosoftAccount next = m_microsoftAccounts.first();
        m_selectedMicrosoftKey = next.key;
        persistSelection();
        clearFailure();
        if (!next.refreshToken.isEmpty() && m_setup.enableCredentialPersistence) {
            setStatus(i18n::message("accounts.controller.status.microsoft_signed_out_restoring", QVariantList{next.name}));
            startRefresh(next.refreshToken, next.key, false);
            startedRefresh = true;
        } else {
            m_needsReloginKey = next.key;
            setStatus(i18n::message("accounts.controller.status.microsoft_signed_out_relogin", QVariantList{next.name}));
        }
    } else {
        m_selectedMicrosoftKey.clear();
        persistSelection();
        clearFailure();
        setStatus(i18n::message("accounts.controller.status.microsoft_signed_out_no_selection"));
    }
    emit accountsChanged();
    emit currentIdentityChanged();
    if (!startedRefresh) emit signInStateChanged();
}