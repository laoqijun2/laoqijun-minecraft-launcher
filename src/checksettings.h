#pragma once

#include "i18n.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QString>
#include <QStringList>

// 启动前检查的全局设置（应用数据目录 checks.json，默认两项开启）。
// 实例的「使用全局设置」是每个实例自己的开关：开启时两项逐项使用这里的全局值；关闭时
// 两项完全使用实例自己记住的本地值（本地值在切换「使用全局设置」时保留），因此全局关闭
// 某一项不会强制关闭已改用本地值的实例。
struct GlobalCheckSettings {
    bool verifyGame = true;
    bool verifyJava = true;
};

// 某个实例当前真正生效的检查设置。
struct EffectiveChecks {
    bool verifyGame = true;
    bool verifyJava = true;

    bool operator==(const EffectiveChecks &other) const
    {
        return verifyGame == other.verifyGame && verifyJava == other.verifyJava;
    }
    bool operator!=(const EffectiveChecks &other) const { return !(*this == other); }
};

inline QString globalChecksPath()
{
    auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) base = QDir::home().filePath(QStringLiteral(".local-launcher"));
    return base + QStringLiteral("/checks.json");
}

inline GlobalCheckSettings loadGlobalChecks()
{
    GlobalCheckSettings settings;
    QFile file(globalChecksPath());
    if (!file.open(QIODevice::ReadOnly)) return settings;
    const auto root = QJsonDocument::fromJson(file.readAll()).object();
    if (root.value(QStringLiteral("schema")).toInt() != 1) return settings;
    // 缺省或类型不对时保持开启：验证默认开启比静默关闭更安全。
    settings.verifyGame = root.value(QStringLiteral("verifyGame")).toBool(true);
    settings.verifyJava = root.value(QStringLiteral("verifyJava")).toBool(true);
    return settings;
}

inline bool saveGlobalChecks(const GlobalCheckSettings &settings, QString *error = nullptr)
{
    const QFileInfo info(globalChecksPath());
    if (!QDir().mkpath(info.absolutePath())) {
        if (error) *error = i18n::text("app.checksettings.error.create_data_dir").arg(info.absolutePath());
        return false;
    }
    const QJsonObject root{{QStringLiteral("schema"), 1},
                           {QStringLiteral("verifyGame"), settings.verifyGame},
                           {QStringLiteral("verifyJava"), settings.verifyJava}};
    QSaveFile file(globalChecksPath());
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = i18n::text("app.checksettings.error.write_file").arg(globalChecksPath());
        return false;
    }
    const auto data = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (file.write(data) != data.size() || !file.commit()) {
        if (error) *error = i18n::text("app.checksettings.error.save_file").arg(globalChecksPath());
        return false;
    }
    return true;
}

// 有效设置：逐项选择来源。useGlobalChecks 为 true 时两项逐项取自全局；为 false 时两项完全
// 取自实例记住的本地值（不再受全局关闭影响）。
inline EffectiveChecks effectiveChecks(bool useGlobalChecks, bool localVerifyGame,
                                       bool localVerifyJava,
                                       const GlobalCheckSettings &global = loadGlobalChecks())
{
    return EffectiveChecks{useGlobalChecks ? global.verifyGame : localVerifyGame,
                           useGlobalChecks ? global.verifyJava : localVerifyJava};
}

// 没有实例上下文（例如手动检查任意目录）时只看全局设置。
inline EffectiveChecks globalEffectiveChecks(const GlobalCheckSettings &global = loadGlobalChecks())
{
    return EffectiveChecks{global.verifyGame, global.verifyJava};
}

