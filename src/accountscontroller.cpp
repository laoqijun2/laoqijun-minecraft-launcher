#include "accountscontroller.h"

#include "appcontroller.h"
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

QString defaultCancelReason()
{
    return "已取消微软登录，本次没有切换身份。";
}

QString defaultCancelSuggestion()
{
    return "可以重新登录微软账号，或手动改选已保存的离线账号。";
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
                guard->setStatus(status);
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
    if (!m_setup.enableCredentialPersistence) return "未启用凭据持久化（仅本次会话有效）";
    return m_credentials.useSystemStore() ? "系统凭据库（KWallet / QtKeychain）"
                                          : "本地加密文件（AES-256-GCM）";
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

void AccountsController::setStatus(const QString &text)
{
    if (m_statusText == text) return;
    m_statusText = text;
    emit statusChanged();
}

void AccountsController::clearFailure()
{
    if (m_failureText.isEmpty() && m_failureSuggestion.isEmpty()) return;
    m_failureText.clear();
    m_failureSuggestion.clear();
    emit failureChanged();
}

void AccountsController::setFailure(const QString &reason, const QString &suggestion,
                                    const QString &status)
{
    const auto safeReason = reason.isEmpty() ? QString("操作没有完成。") : reason;
    const auto safeSuggestion = suggestion;
    const bool changed = m_failureText != safeReason || m_failureSuggestion != safeSuggestion;
    m_failureText = safeReason;
    m_failureSuggestion = safeSuggestion;
    if (changed) emit failureChanged();
    setStatus(status);
}

void AccountsController::showMicrosoftFailure(const MicrosoftAuthResult &result,
                                              const QString &suffix)
{
    const auto reason = redactSecrets(result.reason.isEmpty() ? QString("微软登录没有完成。")
                                                              : result.reason);
    QString suggestion = result.suggestion.isEmpty() ? defaultCancelSuggestion()
                                                     : result.suggestion;
    if (!suffix.isEmpty()) suggestion += suffix;
    setFailure(reason, suggestion, "微软登录未完成。");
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
        setFailure(QString("无法读取已保存的微软登录凭据：%1").arg(error),
                   "可以重试登录微软账号，或检查应用数据目录权限。",
                   "无法读取已保存的微软登录凭据。");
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
        setFailure(QString("微软账号 %1 需要重新登录。").arg(saved->name),
                   "点击「浏览器登录」或「设备码登录」重新登录该账号。",
                   QString("微软账号 %1 需要重新登录。").arg(saved->name));
        return;
    }
    if (allowSilentRefresh) {
        setStatus(QString("正在恢复微软账号 %1 的登录状态…").arg(saved->name));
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
    setStatus(QString());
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
        setFailure("离线玩家名需要 1–16 个字符，且不能包含空白",
                   "请修改玩家名后重试。", "离线账号未保存。");
        return false;
    }
    bool existed = false;
    for (const auto &account : m_accounts.accounts()) {
        if (account.name == clean) existed = true;
    }
    QString error;
    const OfflineAccount saved = m_accounts.remember(clean, &error);
    if (!saved.isValid()) {
        setFailure(error.isEmpty() ? QString("无法保存这个离线账号") : error,
                   "请检查玩家名与应用数据目录权限后重试。", "离线账号未保存。");
        return false;
    }
    m_selectedMicrosoftKey.clear();
    m_needsReloginKey.clear();
    persistSelection();
    clearFailure();
    setStatus(existed ? QString("已切换到离线账号 %1；重启后会继续使用它。").arg(saved.name)
                      : QString("已保存离线账号 %1；重启后会继续使用它。").arg(saved.name));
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
        setFailure("没有保存过这个离线账号", "请刷新账号列表后重试。", "离线账号未重命名。");
        return false;
    }
    const QString clean = normalizedPlayerName(newName);
    if (clean.isEmpty()) {
        setFailure("离线玩家名需要 1–16 个字符，且不能包含空白",
                   "请修改玩家名后重试。", "离线账号未重命名。");
        return false;
    }
    if (clean == old.name) {
        clearFailure();
        setStatus(QString("离线账号仍是 %1。").arg(old.name));
        return true;
    }
    for (const auto &account : m_accounts.accounts()) {
        if (account.name == clean) {
            setFailure(QString("已存在同名离线账号 %1，请直接选择它或换一个玩家名。").arg(clean),
                       "换一个玩家名后重试。", "离线账号未重命名。");
            return false;
        }
    }
    const bool currentOffline = !selectedIsMicrosoft() && m_accounts.selected().uuid == old.uuid;
    const bool wasOfflineChosen = m_accounts.selected().uuid == old.uuid;
    QString error;
    const OfflineAccount added = m_accounts.add(clean, &error);
    if (!added.isValid()) {
        setFailure(error.isEmpty() ? QString("无法保存这个离线账号") : error,
                   "请检查应用数据目录权限后重试。", "离线账号未重命名。");
        return false;
    }
    if (!m_accounts.remove(old.uuid, &error)) {
        m_accounts.remove(added.uuid);
        if (wasOfflineChosen) m_accounts.select(old.uuid);
        setFailure(error.isEmpty() ? QString("无法更新离线账号") : error,
                   "请检查应用数据目录权限后重试。", "离线账号未重命名。");
        return false;
    }
    if (wasOfflineChosen && !m_accounts.select(added.uuid, &error)) {
        setFailure(error.isEmpty() ? QString("无法保存离线账号选择") : error,
                   "请检查应用数据目录权限后重试。", "离线账号已重命名，但选择未能保存。");
        emit accountsChanged();
        emit currentIdentityChanged();
        return true;
    }
    clearFailure();
    setStatus(currentOffline
                  ? QString("已将离线账号 %1 重命名为 %2；重启后会继续使用它。")
                        .arg(old.name, added.name)
                  : QString("已将离线账号 %1 重命名为 %2。").arg(old.name, added.name));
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
        setFailure("没有保存过这个离线账号", "请刷新账号列表后重试。", "离线账号未删除。");
        return false;
    }
    const bool wasCurrent = !selectedIsMicrosoft() && m_accounts.selected().uuid == target.uuid;
    QString error;
    if (!m_accounts.remove(target.uuid, &error)) {
        setFailure(error.isEmpty() ? QString("无法删除离线账号") : error,
                   "请检查应用数据目录权限后重试。", "离线账号未删除。");
        return false;
    }
    clearFailure();
    setStatus(wasCurrent ? QString("已删除离线账号 %1；当前没有选中的账号，请选择或新建账号。")
                              .arg(target.name)
                        : QString("已删除离线账号 %1。").arg(target.name));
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
            setFailure("没有找到这个微软账号，请重新登录。",
                       "点击「刷新」重新读取已保存账号，或重新登录微软账号。",
                       "微软账号未切换。");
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
            setStatus(QString("已切换到微软账号 %1；将以这个在线身份启动游戏。").arg(m_identity.name));
            return true;
        }
        // 目标账号尚未在本会话刷新：清空旧身份，必要时后台静默刷新。
        m_identity = MicrosoftIdentity{};
        emit accountsChanged();
        emit currentIdentityChanged();
        if (saved && m_setup.enableCredentialPersistence) {
            if (!saved->refreshToken.isEmpty()) {
                setStatus(QString("正在刷新微软账号 %1 的登录状态…").arg(saved->name));
                startRefresh(saved->refreshToken, saved->key, false);
            } else {
                m_needsReloginKey = saved->key;
                setFailure(QString("微软账号 %1 需要重新登录。").arg(saved->name),
                           "点击「浏览器登录」或「设备码登录」重新登录该账号。",
                           QString("微软账号 %1 需要重新登录。").arg(saved->name));
            }
            return true;
        }
        m_needsReloginKey = newKey;
        setFailure(QString("微软账号 %1 需要重新登录。").arg(saved ? saved->name : raw),
                   "点击「浏览器登录」或「设备码登录」重新登录该账号。",
                   QString("微软账号 %1 需要重新登录。").arg(saved ? saved->name : raw));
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
        setFailure("没有保存过这个离线账号", "请新建该离线账号后重试。", "离线账号未切换。");
        return false;
    }
    QString error;
    if (!m_accounts.select(target.uuid, &error)) {
        setFailure(error.isEmpty() ? QString("无法保存离线账号选择") : error,
                   "请检查应用数据目录权限后重试。", "离线账号未切换。");
        return false;
    }
    m_selectedMicrosoftKey.clear();
    m_needsReloginKey.clear();
    persistSelection();
    clearFailure();
    setStatus(QString("已切换到离线账号 %1；重启后会继续使用它。").arg(target.name));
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
        setStatus("正在刷新微软账号登录状态，请稍候再登录。");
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
    setStatus(mode == MicrosoftAuthMode::DeviceCode ? QString("正在获取设备码…")
                                                    : QString("正在打开系统浏览器完成微软登录…"));
    if (m_app) {
        QPointer<AccountsController> guard(this);
        m_taskId = m_app->registerCancelable("auth", "微软登录", [guard] {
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
            setStatus("正在取消刷新微软账号登录状态…");
        }
        return;
    }
    m_cancelRequested = true;
    m_cancelSilent = false;
    if (!reason.trimmed().isEmpty()) {
        m_cancelReason = reason.trimmed();
        m_cancelSuggestion = "点击「设备码登录」重新获取；本次没有切换身份。";
    } else {
        m_cancelReason = defaultCancelReason();
        m_cancelSuggestion = defaultCancelSuggestion();
    }
    hideDeviceCodePanel();
    setStatus("正在取消微软登录…");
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
    setStatus("正在取消微软登录…");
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
        const QString reason = m_cancelReason.isEmpty() ? defaultCancelReason() : m_cancelReason;
        const QString suggestion = m_cancelSuggestion.isEmpty() ? defaultCancelSuggestion()
                                                                : m_cancelSuggestion;
        m_cancelReason.clear();
        m_cancelSuggestion.clear();
        if (!silent) setFailure(reason, suggestion, "微软登录未完成。");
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
        setStatus(QString("将以微软账号 %1 启动；登录凭据只用于启动游戏，不会显示或写入日志。")
                      .arg(identity.name));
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
        setStatus(QString("微软登录成功，但登录凭据未能持久化（%1）；重启后需要重新登录。")
                      .arg(error.isEmpty() ? QString("无法保存登录凭据") : error));
        emit accountsChanged();
        emit currentIdentityChanged();
        emit credentialProtectionChanged();
        return;
    }
    setStatus(QString("将以微软账号 %1 启动；登录凭据只用于启动游戏，不会显示或写入日志。")
                  .arg(identity.name));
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
        m_refreshTaskId = m_app->registerCancelable("auth", "微软登录", [guard] {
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
        setStatus("微软登录正在进行中，请稍候。");
        return;
    }
    if (m_refreshPending) {
        setStatus("正在刷新微软账号登录状态，请稍候。");
        return;
    }
    QString raw = key.trimmed();
    if (raw.startsWith("msa:")) raw = raw.mid(4);
    if (!raw.isEmpty()) {
        const StoredMicrosoftAccount *saved = findStored(raw);
        const bool session = m_identity.isValid() && m_identity.uuid == raw;
        if (!saved && !session) {
            setFailure("没有找到这个微软账号，无法刷新。",
                       "点击「刷新」重新读取已保存账号，或重新登录微软账号。",
                       "微软账号未刷新。");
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
        setFailure("当前没有选中的微软账号可刷新。",
                   "请先登录或选择一个已保存的微软账号。", "微软账号未刷新。");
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
        setFailure(QString("微软账号 %1 没有保存刷新凭据，需要重新登录。").arg(displayName),
                   "点击「浏览器登录」或「设备码登录」重新登录该账号。",
                   QString("微软账号 %1 需要重新登录。").arg(displayName));
        emit accountsChanged();
        emit currentIdentityChanged();
        return;
    }
    setStatus(QString("正在刷新微软账号 %1 的登录状态…").arg(displayName));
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
        setStatus(QString("已刷新微软账号 %1 的登录状态，但登录凭据未能持久化（%2）；重启后需要重新登录。")
                      .arg(identity.name, error.isEmpty() ? QString("无法保存登录凭据") : error));
    } else if (m_refreshAutomatic) {
        setStatus(QString("已自动恢复微软账号 %1 的登录状态（凭据保护：%2）。")
                      .arg(identity.name, m_setup.enableCredentialPersistence ? protection
                                                                              : QString("未启用")));
    } else {
        setStatus(QString("已刷新微软账号 %1 的登录状态（凭据保护：%2）。")
                      .arg(identity.name, m_setup.enableCredentialPersistence ? protection
                                                                              : QString("未启用")));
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
            setStatus("已取消刷新微软账号的登录状态；当前在线身份保持不变。");
        } else if (selectedIsMicrosoft()) {
            m_needsReloginKey = m_selectedMicrosoftKey;
            setStatus("已取消刷新微软账号的登录状态；该账号需要重新登录后才能使用。");
            emit accountsChanged();
            emit currentIdentityChanged();
        } else {
            setStatus("已取消刷新微软账号的登录状态。");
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
    showMicrosoftFailure(result, "；当前微软账号需重新登录，不会自动改用离线身份。");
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
    setStatus(QString("在浏览器打开 %1 并输入代码 %2（%3 秒内有效）；登录期间启动器保持可操作。")
                  .arg(uri, code)
                  .arg(m_deviceRemaining));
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
    m_cancelReason = "设备码已过期，请重新获取设备码。";
    m_cancelSuggestion = "点击「设备码登录」重新获取；本次没有切换身份。";
    hideDeviceCodePanel();
    if (m_auth) m_auth->cancel();
    setFailure(m_cancelReason, m_cancelSuggestion, "微软登录未完成。");
}

void AccountsController::copyDeviceCode()
{
    if (m_deviceCode.isEmpty()) return;
    if (m_clipboardWriter) {
        m_clipboardWriter(m_deviceCode);
    } else if (auto *gui = qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        if (auto *clipboard = gui->clipboard()) clipboard->setText(m_deviceCode);
    }
    setStatus("设备码已复制到剪贴板。");
}

void AccountsController::openDeviceVerificationUri()
{
    if (m_deviceVerificationUri.isEmpty()) return;
    const QUrl uri(m_deviceVerificationUri);
    if (!msauth::isOfficialVerificationUri(uri)) {
        setFailure("验证地址不是微软官方入口，已拒绝打开。",
                   "请重新点击「设备码登录」获取新的验证地址。", "验证地址未打开。");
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
            setFailure("当前没有选中的微软账号可退出。",
                       "请先在账号列表中选择要退出的微软账号。", "微软账号未退出。");
            return;
        }
        raw = m_selectedMicrosoftKey;
    }
    const StoredMicrosoftAccount *found = findStored(raw);
    const bool sessionIdentity = m_identity.isValid() && m_identity.uuid == raw;
    if (!found && !sessionIdentity) {
        setFailure("没有找到这个微软账号，无法退出。",
                   "点击「刷新」重新读取已保存账号。", "微软账号未退出。");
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
            setFailure(QString("无法删除本机保存的登录凭据：%1")
                           .arg(error.isEmpty() ? QString("未知原因") : error),
                       "请检查凭据库或应用数据目录权限后重试。", "微软账号未退出。");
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
        setStatus(QString("已退出微软账号 %1 并删除本机保存的登录凭据。").arg(accountName));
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
        setStatus("已退出微软账号并删除本机保存的登录凭据；当前回到离线账号。");
    } else if (!m_microsoftAccounts.isEmpty()) {
        const StoredMicrosoftAccount next = m_microsoftAccounts.first();
        m_selectedMicrosoftKey = next.key;
        persistSelection();
        clearFailure();
        if (!next.refreshToken.isEmpty() && m_setup.enableCredentialPersistence) {
            setStatus(QString("已退出微软账号并删除本机保存的登录凭据；正在恢复微软账号 %1 的登录状态…")
                          .arg(next.name));
            startRefresh(next.refreshToken, next.key, false);
            startedRefresh = true;
        } else {
            m_needsReloginKey = next.key;
            setStatus(QString("已退出微软账号并删除本机保存的登录凭据；当前选择微软账号 %1，需要重新登录。")
                          .arg(next.name));
        }
    } else {
        m_selectedMicrosoftKey.clear();
        persistSelection();
        clearFailure();
        setStatus("已退出微软账号并删除本机保存的登录凭据；当前没有选中的账号。");
    }
    emit accountsChanged();
    emit currentIdentityChanged();
    if (!startedRefresh) emit signInStateChanged();
}
