#include "credentials.h"
#include "auth.h"
#include "i18n.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>
#include <utility>

#if __has_include(<openssl/evp.h>) && __has_include(<openssl/rand.h>) \
    && !defined(LAUNCHER_NO_OPENSSL)
#  define LAUNCHER_HAS_OPENSSL 1
#  include <openssl/evp.h>
#  include <openssl/rand.h>
#endif

#if __has_include(<qt6keychain/keychain.h>) && !defined(LAUNCHER_NO_KEYCHAIN)
#  define LAUNCHER_HAS_KEYCHAIN 1
#  include <QEventLoop>
#  include <QTimer>
#  include <qt6keychain/keychain.h>
#endif

#ifdef Q_OS_UNIX
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

namespace {
constexpr int kMasterKeySize = 32;
constexpr int kIvSize = 12;
constexpr int kTagSize = 16;
constexpr int kKeychainTimeoutMs = 5000;

constexpr auto kServiceName = "local-launcher";
constexpr auto kKeychainEntryKey = "microsoft-accounts";
constexpr auto kMasterKeyFileName = "master.key";
constexpr auto kAccountsFileName = "accounts.enc";

// 清除堆上的敏感字节，避免刷新令牌/主密钥在进程内长期残留。
void secureClear(QByteArray &data)
{
    if (data.isEmpty()) return;
    volatile unsigned char *bytes = reinterpret_cast<volatile unsigned char *>(data.data());
    for (int i = 0; i < data.size(); ++i) bytes[i] = 0;
    data.clear();
}

void assignError(QString *error, const QString &text)
{
    if (error) *error = text;
}

// 兜底脱敏：任何错误信息都不允许包含刷新令牌。
void scrubError(QString *error, const QVector<StoredMicrosoftAccount> &accounts)
{
    if (!error) return;
    for (const auto &account : accounts) {
        if (!account.refreshToken.isEmpty())
            error->replace(account.refreshToken, i18n::text("accounts.credentials.redacted"));
    }
}

QString redactFromPayload(QString message, const QByteArray &payload)
{
    const auto document = QJsonDocument::fromJson(payload);
    if (document.isArray()) {
        for (const auto &value : document.array()) {
            const auto token = value.toObject().value(QStringLiteral("refreshToken")).toString();
            if (!token.isEmpty()) message.replace(token, i18n::text("accounts.credentials.redacted"));
        }
    }
    return message;
}

QString defaultDirectory()
{
    auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) base = QDir::home().filePath(QStringLiteral(".local-launcher"));
    return base + QStringLiteral("/credentials");
}

QString masterKeyPath(const QString &directory)
{
    return directory + QStringLiteral("/") + QLatin1String(kMasterKeyFileName);
}

QString accountsPath(const QString &directory)
{
    return directory + QStringLiteral("/") + QLatin1String(kAccountsFileName);
}

QByteArray serializeAccounts(const QVector<StoredMicrosoftAccount> &accounts)
{
    QJsonArray array;
    for (const auto &account : accounts) array.append(account.toJson());
    return QJsonDocument(array).toJson(QJsonDocument::Compact);
}

bool parseAccounts(const QByteArray &bytes, QVector<StoredMicrosoftAccount> *accounts,
                   QString *error)
{
    const auto document = QJsonDocument::fromJson(bytes);
    if (!document.isArray()) {
        assignError(error, redactFromPayload(i18n::text("accounts.credentials.error.invalid_payload_format"), bytes));
        return false;
    }
    QVector<StoredMicrosoftAccount> parsed;
    for (const auto &value : document.array()) {
        if (!value.isObject()) {
            assignError(error, redactFromPayload(i18n::text("accounts.credentials.error.invalid_account_record"), bytes));
            return false;
        }
        const auto account = StoredMicrosoftAccount::fromJson(value.toObject());
        if (account.key.isEmpty()) {
            assignError(error, i18n::text("accounts.credentials.error.account_missing_key"));
            return false;
        }
        parsed.append(account);
    }
    *accounts = std::move(parsed);
    return true;
}

#if defined(LAUNCHER_HAS_OPENSSL)
struct EvpCipherCtx {
    EVP_CIPHER_CTX *ctx = nullptr;

    EvpCipherCtx() : ctx(EVP_CIPHER_CTX_new()) {}
    ~EvpCipherCtx() { if (ctx) EVP_CIPHER_CTX_free(ctx); }
    EvpCipherCtx(const EvpCipherCtx &) = delete;
    EvpCipherCtx &operator=(const EvpCipherCtx &) = delete;

    EVP_CIPHER_CTX *get() const { return ctx; }
};

bool readMasterKey(const QString &path, QByteArray *key, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        assignError(error, i18n::text("accounts.credentials.error.read_master_key"));
        return false;
    }
#ifdef Q_OS_UNIX
    // 仅当前用户可读是 ADR-0003 的回退前提；组/其他权限过宽时宁可拒绝读取。
    const auto permissions = file.permissions();
    const auto wide = QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup
                    | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther;
    if (permissions & wide) {
        assignError(error, i18n::text("accounts.credentials.error.master_key_permissions"));
        return false;
    }
#endif
    QByteArray bytes = file.read(kMasterKeySize);
    file.close();
    if (bytes.size() != kMasterKeySize) {
        secureClear(bytes);
        assignError(error, i18n::text("accounts.credentials.error.master_key_length"));
        return false;
    }
    *key = std::move(bytes);
    return true;
}

bool createMasterKey(const QString &path, QByteArray *key, QString *error)
{
    QByteArray fresh(kMasterKeySize, '\0');
    if (RAND_bytes(reinterpret_cast<unsigned char *>(fresh.data()), fresh.size()) != 1) {
        secureClear(fresh);
        assignError(error, i18n::text("accounts.credentials.error.generate_master_key"));
        return false;
    }
    QFile file(path);
#ifdef Q_OS_UNIX
    // 先用 0600 创建，避免文件在 chmod 之前短暂暴露给同组/其他用户。
    const int fd = ::open(QFile::encodeName(path).constData(),
                          O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        secureClear(fresh);
        assignError(error, i18n::text("accounts.credentials.error.create_master_key"));
        return false;
    }
    if (!file.open(fd, QIODevice::WriteOnly, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        secureClear(fresh);
        assignError(error, i18n::text("accounts.credentials.error.open_master_key"));
        return false;
    }
#else
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        secureClear(fresh);
        assignError(error, i18n::text("accounts.credentials.error.create_master_key"));
        return false;
    }
#endif
    if (!file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        secureClear(fresh);
        assignError(error, i18n::text("accounts.credentials.error.set_master_key_permissions"));
        return false;
    }
#ifdef Q_OS_UNIX
    ::fchmod(file.handle(), S_IRUSR | S_IWUSR);
#endif
    if (file.write(fresh) != fresh.size() || !file.flush()) {
        secureClear(fresh);
        assignError(error, i18n::text("accounts.credentials.error.write_master_key"));
        return false;
    }
    file.close();
    *key = std::move(fresh);
    return true;
}

// 存储格式：12 字节 IV || 16 字节 GCM 标签 || 密文。
bool encryptPayload(const QByteArray &key, const QByteArray &plaintext, QByteArray *result,
                    QString *error)
{
    QByteArray iv(kIvSize, '\0');
    if (RAND_bytes(reinterpret_cast<unsigned char *>(iv.data()), iv.size()) != 1) {
        secureClear(iv);
        assignError(error, i18n::text("accounts.credentials.error.generate_iv"));
        return false;
    }
    QByteArray buffer(plaintext.size() + EVP_MAX_BLOCK_LENGTH, '\0');
    unsigned char tag[kTagSize] = {};
    EvpCipherCtx ctx;
    bool ok = ctx.get() != nullptr
        && EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, kIvSize, nullptr) == 1
        && EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr,
                              reinterpret_cast<const unsigned char *>(key.constData()),
                              reinterpret_cast<const unsigned char *>(iv.constData())) == 1;
    int written = 0;
    if (ok) {
        ok = EVP_EncryptUpdate(ctx.get(), reinterpret_cast<unsigned char *>(buffer.data()),
                               &written,
                               reinterpret_cast<const unsigned char *>(plaintext.constData()),
                               plaintext.size()) == 1;
    }
    int total = qMax(0, written);
    if (ok) {
        ok = EVP_EncryptFinal_ex(ctx.get(),
                                 reinterpret_cast<unsigned char *>(buffer.data()) + total,
                                 &written) == 1;
        total += qMax(0, written);
    }
    if (ok) {
        ok = EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, kTagSize, tag) == 1;
    }
    if (!ok) {
        secureClear(iv);
        secureClear(buffer);
        OPENSSL_cleanse(tag, sizeof(tag));
        assignError(error, i18n::text("accounts.credentials.error.encrypt_failed"));
        return false;
    }
    buffer.truncate(total);
    QByteArray packed;
    packed.reserve(iv.size() + kTagSize + buffer.size());
    packed.append(iv);
    packed.append(reinterpret_cast<const char *>(tag), kTagSize);
    packed.append(buffer);
    secureClear(iv);
    secureClear(buffer);
    OPENSSL_cleanse(tag, sizeof(tag));
    *result = std::move(packed);
    return true;
}

bool decryptPayload(const QByteArray &key, const QByteArray &stored, QByteArray *plaintext,
                    QString *error)
{
    if (stored.size() < kIvSize + kTagSize) {
        assignError(error, i18n::text("accounts.credentials.error.corrupt_payload"));
        return false;
    }
    const QByteArray iv = stored.left(kIvSize);
    QByteArray tag = stored.mid(kIvSize, kTagSize);
    const QByteArray ciphertext = stored.mid(kIvSize + kTagSize);
    QByteArray buffer(ciphertext.size() + EVP_MAX_BLOCK_LENGTH, '\0');
    EvpCipherCtx ctx;
    bool ok = ctx.get() != nullptr
        && EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, kIvSize, nullptr) == 1
        && EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr,
                              reinterpret_cast<const unsigned char *>(key.constData()),
                              reinterpret_cast<const unsigned char *>(iv.constData())) == 1;
    int written = 0;
    if (ok) {
        ok = EVP_DecryptUpdate(ctx.get(), reinterpret_cast<unsigned char *>(buffer.data()),
                               &written,
                               reinterpret_cast<const unsigned char *>(ciphertext.constData()),
                               ciphertext.size()) == 1;
    }
    int total = qMax(0, written);
    if (ok) {
        ok = EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, kTagSize, tag.data()) == 1;
    }
    // GCM 标签校验不通过即拒绝解密结果，不泄露底层库错误或任何载荷内容。
    if (ok) {
        ok = EVP_DecryptFinal_ex(ctx.get(),
                                 reinterpret_cast<unsigned char *>(buffer.data()) + total,
                                 &written) == 1;
        total += qMax(0, written);
    }
    secureClear(tag);
    if (!ok) {
        secureClear(buffer);
        assignError(error, i18n::text("accounts.credentials.error.decrypt_failed"));
        return false;
    }
    buffer.truncate(total);
    *plaintext = std::move(buffer);
    secureClear(buffer);
    return true;
}
#else
// 未安装 OpenSSL 开发库时不链接 libcrypto，本地加密回退不可用但程序仍可构建运行。
bool readMasterKey(const QString &, QByteArray *, QString *error)
{
    assignError(error, i18n::text("accounts.credentials.error.openssl_unavailable"));
    return false;
}

bool createMasterKey(const QString &, QByteArray *, QString *error)
{
    assignError(error, i18n::text("accounts.credentials.error.openssl_unavailable"));
    return false;
}

bool encryptPayload(const QByteArray &, const QByteArray &, QByteArray *, QString *error)
{
    assignError(error, i18n::text("accounts.credentials.error.openssl_unavailable"));
    return false;
}

bool decryptPayload(const QByteArray &, const QByteArray &, QByteArray *, QString *error)
{
    assignError(error, i18n::text("accounts.credentials.error.openssl_unavailable"));
    return false;
}
#endif

bool writeEncryptedFile(const QString &path, const QByteArray &bytes, QString *error)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        assignError(error, i18n::text("accounts.credentials.error.write_file"));
        return false;
    }
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        assignError(error, i18n::text("accounts.credentials.error.save_file"));
        return false;
    }
    return true;
}

#if defined(LAUNCHER_HAS_KEYCHAIN)
enum class KeychainOutcome { Success, NotFound, Failure };

// QtKeychain 是异步作业：用局部 QEventLoop + 超时把同步接口包装起来，
// 与 src/downloadfetch.cpp 的取数模式一致。作业的错误文本可能带后端细节，
// 这里只映射为枚举，绝不回报到日志或错误信息中。
template <typename Job, typename OnSuccess>
KeychainOutcome runKeychainJob(Job *job, OnSuccess onSuccess)
{
    job->setAutoDelete(true);
    KeychainOutcome outcome = KeychainOutcome::Failure;
    bool finished = false;
    QEventLoop loop;
    const auto connection = QObject::connect(
        job, &QKeychain::Job::finished, &loop,
        [&](QKeychain::Job *doneJob) {
            if (doneJob->error() == QKeychain::NoError) {
                outcome = KeychainOutcome::Success;
                onSuccess(doneJob);
            } else if (doneJob->error() == QKeychain::EntryNotFound) {
                outcome = KeychainOutcome::NotFound;
            }
            finished = true;
            loop.quit();
        });
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
    guard.start(kKeychainTimeoutMs);
    job->start();
    loop.exec();
    guard.stop();
    // 超时后作业可能稍后才完成；断开捕获局部变量的回调，避免悬垂引用。
    QObject::disconnect(connection);
    return finished ? outcome : KeychainOutcome::Failure;
}

KeychainOutcome readKeychainPayload(QByteArray *payload)
{
    auto *job = new QKeychain::ReadPasswordJob(QLatin1String(kServiceName));
    job->setKey(QLatin1String(kKeychainEntryKey));
    return runKeychainJob(job, [payload](QKeychain::Job *doneJob) {
        const auto *read = static_cast<const QKeychain::ReadPasswordJob *>(doneJob);
        QByteArray data = read->binaryData();
        if (data.isEmpty()) data = read->textData().toUtf8();
        *payload = std::move(data);
    });
}

KeychainOutcome writeKeychainPayload(const QByteArray &payload)
{
    auto *job = new QKeychain::WritePasswordJob(QLatin1String(kServiceName));
    job->setKey(QLatin1String(kKeychainEntryKey));
    job->setBinaryData(payload);
    return runKeychainJob(job, [](QKeychain::Job *) {});
}

KeychainOutcome deleteKeychainPayload()
{
    auto *job = new QKeychain::DeletePasswordJob(QLatin1String(kServiceName));
    job->setKey(QLatin1String(kKeychainEntryKey));
    return runKeychainJob(job, [](QKeychain::Job *) {});
}
#endif
} // namespace

QJsonObject StoredMicrosoftAccount::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("key"), key);
    obj.insert(QStringLiteral("name"), name);
    obj.insert(QStringLiteral("uuid"), uuid);
    obj.insert(QStringLiteral("xuid"), xuid);
    obj.insert(QStringLiteral("refreshToken"), refreshToken);
    obj.insert(QStringLiteral("updatedAt"),
               updatedAt.isValid() ? updatedAt.toString(Qt::ISODateWithMs) : QString());
    return obj;
}

StoredMicrosoftAccount StoredMicrosoftAccount::fromJson(const QJsonObject &obj)
{
    StoredMicrosoftAccount account;
    account.key = obj.value(QStringLiteral("key")).toString();
    account.name = obj.value(QStringLiteral("name")).toString();
    account.uuid = obj.value(QStringLiteral("uuid")).toString();
    account.xuid = obj.value(QStringLiteral("xuid")).toString();
    account.refreshToken = obj.value(QStringLiteral("refreshToken")).toString();
    const auto updated = obj.value(QStringLiteral("updatedAt")).toString();
    if (!updated.isEmpty()) {
        account.updatedAt = QDateTime::fromString(updated, Qt::ISODateWithMs);
        if (!account.updatedAt.isValid())
            account.updatedAt = QDateTime::fromString(updated, Qt::ISODate);
    }
    return account;
}

StoredMicrosoftAccount StoredMicrosoftAccount::fromIdentity(const MicrosoftIdentity &identity)
{
    StoredMicrosoftAccount account;
    account.key = identity.uuid;
    account.name = identity.name;
    account.uuid = identity.uuid;
    account.xuid = identity.xuid;
    account.refreshToken = identity.refreshToken;
    account.updatedAt = QDateTime::currentDateTime();
    return account;
}

CredentialStore::CredentialStore(QString directory)
    : directory(directory.isEmpty() ? defaultDirectory() : std::move(directory))
{
    systemAvailable = probeSystemStore();
}

QString CredentialStore::protectionLevel() const
{
    return systemAvailable ? QStringLiteral("system-keychain")
                           : QStringLiteral("local-encrypted");
}

void CredentialStore::setPreferSystemStore(bool prefer)
{
    preferSystem = prefer;
    systemAvailable = probeSystemStore();
    if (!systemAvailable) forgetPasswordCache();
}

bool CredentialStore::probeSystemStore()
{
#if defined(LAUNCHER_HAS_KEYCHAIN)
    return preferSystem && QKeychain::isAvailable();
#else
    return false;
#endif
}

bool CredentialStore::loadFromSystem(QVector<StoredMicrosoftAccount> *accounts, QString *error)
{
#if defined(LAUNCHER_HAS_KEYCHAIN)
    QByteArray payload;
    const auto outcome = readKeychainPayload(&payload);
    if (outcome == KeychainOutcome::Success) {
        keychainCache = std::move(payload);
        secureClear(payload);
        const bool parsed = parseAccounts(keychainCache, accounts, error);
        secureClear(keychainCache);
        return parsed;
    }
    secureClear(keychainCache);
    secureClear(payload);
    if (outcome == KeychainOutcome::NotFound && !QFile::exists(accountsPath(directory))) {
        return true; // 系统库里没有条目，也没有本地回退文件：视为尚无账号。
    }
    // EntryNotFound 但存在本地回退文件，或系统库作业失败：透明切到本地加密路径。
    systemAvailable = false;
    forgetPasswordCache();
    return loadFromLocal(accounts, error);
#else
    Q_UNUSED(accounts);
    Q_UNUSED(error);
    return false;
#endif
}

bool CredentialStore::saveToSystem(const QByteArray &payload, QString *error)
{
#if defined(LAUNCHER_HAS_KEYCHAIN)
    const auto outcome = writeKeychainPayload(payload);
    if (outcome == KeychainOutcome::Success) {
        // 已迁入系统凭据库，清理可能遗留的本地回退载荷。
        removeFromLocal(nullptr);
        return true;
    }
    systemAvailable = false;
    forgetPasswordCache();
    assignError(error, i18n::text("accounts.credentials.error.system_store_fallback"));
    return false;
#else
    Q_UNUSED(payload);
    Q_UNUSED(error);
    return false;
#endif
}

bool CredentialStore::removeFromSystem(QString *error)
{
#if defined(LAUNCHER_HAS_KEYCHAIN)
    const auto outcome = deleteKeychainPayload();
    if (outcome == KeychainOutcome::Success || outcome == KeychainOutcome::NotFound) return true;
    systemAvailable = false;
    forgetPasswordCache();
    assignError(error, i18n::text("accounts.credentials.error.system_store_delete_failed"));
    return false;
#else
    Q_UNUSED(error);
    return true;
#endif
}

bool CredentialStore::loadFromLocal(QVector<StoredMicrosoftAccount> *accounts, QString *error)
{
    const QString path = accountsPath(directory);
    QFile file(path);
    if (!file.exists()) return true;
    if (!file.open(QIODevice::ReadOnly)) {
        assignError(error, i18n::text("accounts.credentials.error.read_file"));
        return false;
    }
    const QByteArray stored = file.readAll();
    file.close();
    QByteArray key;
    if (!readMasterKey(masterKeyPath(directory), &key, error)) return false;
    QByteArray plaintext;
    const bool decrypted = decryptPayload(key, stored, &plaintext, error);
    secureClear(key);
    if (!decrypted) return false;
    const bool parsed = parseAccounts(plaintext, accounts, error);
    secureClear(plaintext);
    if (!parsed) {
        *accounts = {};
        return false;
    }
    scrubError(error, *accounts);
    return true;
}

bool CredentialStore::saveToLocal(const QByteArray &payload, QString *error)
{
    if (!QDir().mkpath(directory)) {
        assignError(error, i18n::text("accounts.credentials.error.create_dir"));
        return false;
    }
    const QString keyPath = masterKeyPath(directory);
    QByteArray key;
    if (QFile::exists(keyPath)) {
        // 已有主密钥损坏或权限过宽时拒绝覆盖，避免把旧密文变成不可解数据。
        if (!readMasterKey(keyPath, &key, error)) return false;
    } else if (!createMasterKey(keyPath, &key, error)) {
        return false;
    }
    QByteArray ciphertext;
    const bool encrypted = encryptPayload(key, payload, &ciphertext, error);
    secureClear(key);
    if (!encrypted) return false;
    const bool written = writeEncryptedFile(accountsPath(directory), ciphertext, error);
    secureClear(ciphertext);
    return written;
}

bool CredentialStore::removeFromLocal(QString *error)
{
    const QString path = accountsPath(directory);
    if (!QFile::exists(path)) return true;
    if (!QFile::remove(path)) {
        assignError(error, i18n::text("accounts.credentials.error.delete_file"));
        return false;
    }
    return true;
}

bool CredentialStore::clearPayload(QString *error)
{
    bool ok = true;
    if (systemAvailable) ok = removeFromSystem(error) && ok;
    return removeFromLocal(error) && ok;
}

bool CredentialStore::loadAccounts(QVector<StoredMicrosoftAccount> *accounts, QString *error)
{
    if (!accounts) {
        assignError(error, i18n::text("accounts.credentials.error.missing_output"));
        return false;
    }
    accounts->clear();
    if (systemAvailable) return loadFromSystem(accounts, error);
    return loadFromLocal(accounts, error);
}

bool CredentialStore::saveAccounts(const QVector<StoredMicrosoftAccount> &accounts, QString *error)
{
    if (accounts.isEmpty()) return clearPayload(error);
    const QByteArray payload = serializeAccounts(accounts);
    if (systemAvailable) {
        QString systemError;
        if (saveToSystem(payload, &systemError)) {
            scrubError(&systemError, accounts);
            return true;
        }
        // 系统库不可用或写入失败：透明回退本地加密路径，不把回退提示当成错误返回。
    }
    QString localError;
    if (saveToLocal(payload, &localError)) return true;
    assignError(error, localError);
    scrubError(error, accounts);
    return false;
}

bool CredentialStore::upsertAccount(const StoredMicrosoftAccount &account, QString *error)
{
    if (account.key.isEmpty()) {
        assignError(error, i18n::text("accounts.credentials.error.empty_account_key"));
        return false;
    }
    QVector<StoredMicrosoftAccount> accounts;
    if (!loadAccounts(&accounts, error)) return false;
    StoredMicrosoftAccount entry = account;
    entry.updatedAt = QDateTime::currentDateTimeUtc();
    int index = -1;
    for (int i = 0; i < accounts.size(); ++i) {
        if (accounts.at(i).key == entry.key) { index = i; break; }
    }
    if (index < 0) accounts.append(entry);
    else accounts[index] = entry;
    if (!saveAccounts(accounts, error)) return false;
    scrubError(error, {entry});
    return true;
}

bool CredentialStore::removeAccount(const QString &key, QString *error)
{
    if (key.isEmpty()) {
        assignError(error, i18n::text("accounts.credentials.error.empty_account_key"));
        return false;
    }
    QVector<StoredMicrosoftAccount> accounts;
    if (!loadAccounts(&accounts, error)) return false;
    const auto before = accounts.size();
    accounts.erase(std::remove_if(accounts.begin(), accounts.end(),
                                  [&key](const StoredMicrosoftAccount &account) {
                                      return account.key == key;
                                  }),
                   accounts.end());
    if (accounts.size() == before) return true;
    if (!saveAccounts(accounts, error)) return false;
    scrubError(error, accounts);
    return true;
}

void CredentialStore::forgetPasswordCache()
{
    // QtKeychain 0.18 未公开清理内部 keyring 会话缓存的接口；本模块不使用
    // insecureFallback，也不在实例中长期持有口令，这里清零瞬时载荷缓冲。
    secureClear(keychainCache);
    keychainCache.squeeze();
}

QString credentialSelectionPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/msa-selection.json");
}

QString loadCredentialSelection()
{
    QFile file(credentialSelectionPath());
    if (!file.open(QIODevice::ReadOnly)) return {};
    const auto doc = QJsonDocument::fromJson(file.readAll());
    return doc.isObject() ? doc.object().value(QStringLiteral("selected")).toString()
                          : QString();
}

bool saveCredentialSelection(const QString &key)
{
    const QString path = credentialSelectionPath();
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    const auto body = QJsonDocument(QJsonObject{{QStringLiteral("selected"), key}})
                          .toJson(QJsonDocument::Compact);
    if (file.write(body) != body.size() || !file.commit()) {
        file.cancelWriting();
        return false;
    }
    return true;
}
