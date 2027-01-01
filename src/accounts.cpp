#include "accounts.h"

#include "i18n.h"
#include "launch.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

namespace {
constexpr int maxNameLength = 16;
constexpr int schemaVersion = 1;

QString defaultFilePath()
{
    auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) base = QDir::home().filePath(QStringLiteral(".local-launcher"));
    return base + QStringLiteral("/accounts.json");
}

void assignError(QString *error, const QString &text)
{
    if (error) *error = text;
}
}

QString normalizedPlayerName(const QString &name)
{
    const auto clean = name.trimmed();
    if (clean.isEmpty() || clean.size() > maxNameLength) return {};
    for (const auto character : clean) {
        if (character.isSpace() || !character.isPrint()) return {};
    }
    return clean;
}

AccountStore::AccountStore(QString filePath)
    : path(filePath.isEmpty() ? defaultFilePath() : filePath)
{
    load();
}

bool AccountStore::load()
{
    items.clear();
    chosen.clear();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject()) return false;
    const auto root = document.object();
    if (root.value("schema").toInt() != schemaVersion) return false;
    for (const auto &entry : root.value("accounts").toArray()) {
        const auto object = entry.toObject();
        const auto name = normalizedPlayerName(object.value("name").toString());
        if (name.isEmpty()) continue;
        const auto uuid = offlineUuid(name);
        // 只接受与玩家名一致的身份，避免手改文件后两名玩家互相混淆。
        if (object.value("uuid").toString() != uuid) continue;
        if (indexOf(uuid) >= 0) continue;
        items.append({name, uuid});
    }
    const auto remembered = root.value("selected").toString();
    if (indexOf(remembered) >= 0) chosen = remembered;
    return true;
}

bool AccountStore::write(QString *error) const
{
    QJsonArray list;
    for (const auto &item : items) {
        list.append(QJsonObject{{QStringLiteral("name"), item.name},
                                {QStringLiteral("uuid"), item.uuid}});
    }
    const QJsonObject root{{QStringLiteral("schema"), schemaVersion},
                           {QStringLiteral("selected"), chosen},
                           {QStringLiteral("accounts"), list}};
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        assignError(error, i18n::text("accounts.store.error.create_dir").arg(info.absolutePath()));
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        assignError(error, i18n::text("accounts.store.error.write_file").arg(path));
        return false;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        assignError(error, i18n::text("accounts.store.error.save_file").arg(path));
        return false;
    }
    return true;
}

int AccountStore::indexOf(const QString &uuid) const
{
    if (uuid.isEmpty()) return -1;
    for (int index = 0; index < items.size(); ++index) {
        if (items.at(index).uuid == uuid) return index;
    }
    return -1;
}

OfflineAccount AccountStore::selected() const
{
    const auto index = indexOf(chosen);
    return index < 0 ? OfflineAccount{} : items.at(index);
}

bool AccountStore::hasSelection() const
{
    return indexOf(chosen) >= 0;
}

OfflineAccount AccountStore::add(const QString &name, QString *error)
{
    const auto clean = normalizedPlayerName(name);
    if (clean.isEmpty()) {
        assignError(error, i18n::text("accounts.store.error.invalid_player_name")
                               .arg(maxNameLength));
        return {};
    }
    const auto uuid = offlineUuid(clean);
    const auto existing = indexOf(uuid);
    if (existing >= 0) return items.at(existing);
    items.append({clean, uuid});
    if (!write(error)) {
        items.removeLast();
        return {};
    }
    return items.last();
}

bool AccountStore::select(const QString &uuid, QString *error)
{
    if (indexOf(uuid) < 0) {
        assignError(error, i18n::text("accounts.common.error.offline_account_missing"));
        return false;
    }
    if (chosen == uuid) return true;
    const auto previous = chosen;
    chosen = uuid;
    if (!write(error)) {
        chosen = previous;
        return false;
    }
    return true;
}

OfflineAccount AccountStore::remember(const QString &name, QString *error)
{
    const auto account = add(name, error);
    if (!account.isValid()) return {};
    if (!select(account.uuid, error)) return {};
    return account;
}

bool AccountStore::remove(const QString &uuid, QString *error)
{
    const auto index = indexOf(uuid);
    if (index < 0) {
        assignError(error, i18n::text("accounts.common.error.offline_account_missing"));
        return false;
    }
    const auto removed = items.at(index);
    const bool wasChosen = chosen == uuid;
    items.removeAt(index);
    if (wasChosen) chosen.clear();
    if (!write(error)) {
        items.insert(index, removed);
        if (wasChosen) chosen = uuid;
        return false;
    }
    return true;
}
