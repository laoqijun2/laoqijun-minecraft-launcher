#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QJsonObject>
#include <QString>
#include <QVector>

struct MicrosoftIdentity;

// 微软账号的持久化凭据（ADR-0003 / 工单 36）。
//
// 启动器不读取、不保存 Microsoft 账号password：这里只保存微软刷新令牌
// 及已由 Minecraft 官方服务确认过的玩家身份。refreshToken 属于敏感凭据，
// 只允许存在于内存中与加密后的持久化载荷里，绝不写入日志、界面提示或错误信息。
struct StoredMicrosoftAccount {
    QString key;          // 稳定键，例如 Minecraft UUID 或 Microsoft home account id
    QString name;         // Minecraft 玩家名
    QString uuid;
    QString xuid;
    QString refreshToken; // 敏感
    QDateTime updatedAt;

    QJsonObject toJson() const;
    static StoredMicrosoftAccount fromJson(const QJsonObject &obj);
    static StoredMicrosoftAccount fromIdentity(const MicrosoftIdentity &identity);
};

// 凭据存储：优先系统凭据库（QtKeychain / Secret Service / Keychain / DPAPI），
// 不可用时退回仅当前用户可读的本地 AES-256-GCM 加密文件。
//
// 系统库可用时，服务名 "local-launcher"、键 "microsoft-accounts" 下保存一个
// 账号数组的 JSON 载荷；本地回退时把同一个 JSON 载荷加密写入
// <directory>/accounts.enc，格式为 12 字节 IV || 16 字节 GCM 标签 || 密文，
// 32 字节随机主密钥保存在 <directory>/master.key（权限 0600）。
//
// 链接注意：主程序需要链接 Qt6Keychain（`-lqt6keychain` 或
// `pkg-config --cflags --libs qt6keychain`）与 OpenSSL libcrypto（`-lcrypto`）。
// 定义 LAUNCHER_NO_KEYCHAIN 可排除系统库路径，便于离线测试 TLS 之外的存储回退。
class CredentialStore {
public:
    explicit CredentialStore(QString directory = {});

    // "system-keychain" 表示 QtKeychain 当前可用并承载载荷；否则 "local-encrypted"。
    QString protectionLevel() const;
    bool useSystemStore() const { return systemAvailable; }
    void setPreferSystemStore(bool prefer);

    bool loadAccounts(QVector<StoredMicrosoftAccount> *accounts, QString *error = nullptr);
    bool saveAccounts(const QVector<StoredMicrosoftAccount> &accounts, QString *error = nullptr);
    // 按 key 更新或追加，并刷新 updatedAt；失败时不改动既有持久化内容。
    bool upsertAccount(const StoredMicrosoftAccount &account, QString *error = nullptr);
    bool removeAccount(const QString &key, QString *error = nullptr);
    // 清除进程内可能残留的系统凭据库口令缓存（若实现持有）。
    void forgetPasswordCache();

private:
    QString directory;
    bool preferSystem = true;
    bool systemAvailable = false;
    // 瞬时系统库载荷缓冲；每次操作结束及 forgetPasswordCache() 都会清零。
    QByteArray keychainCache;

    bool probeSystemStore();
    bool loadFromSystem(QVector<StoredMicrosoftAccount> *accounts, QString *error);
    bool saveToSystem(const QByteArray &payload, QString *error);
    bool removeFromSystem(QString *error);

    bool loadFromLocal(QVector<StoredMicrosoftAccount> *accounts, QString *error);
    bool saveToLocal(const QByteArray &payload, QString *error);
    bool removeFromLocal(QString *error);

    bool clearPayload(QString *error);
};

// 当前选中的微软账号稳定键（msa-selection.json），Home 与 QML HomeController 共用。
QString credentialSelectionPath();
QString loadCredentialSelection();
bool saveCredentialSelection(const QString &key);
