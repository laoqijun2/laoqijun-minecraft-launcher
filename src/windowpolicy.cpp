#include "windowpolicy.h"
#include "i18n.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

namespace {
constexpr int schemaVersion = 1;

QString defaultFilePath()
{
    auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) base = QDir::home().filePath(QStringLiteral(".local-launcher"));
    return base + QStringLiteral("/window.json");
}

QString preferenceKey(WindowPreference preference)
{
    switch (preference) {
    case WindowPreference::Keep: return QStringLiteral("keep");
    case WindowPreference::HideUntilExit: return QStringLiteral("hide-until-exit");
    case WindowPreference::QuitOnSuccess: return QStringLiteral("quit-on-success");
    }
    return QStringLiteral("keep");
}

bool preferenceFromKey(const QString &key, WindowPreference *preference)
{
    if (key == QStringLiteral("keep")) *preference = WindowPreference::Keep;
    else if (key == QStringLiteral("hide-until-exit")) *preference = WindowPreference::HideUntilExit;
    else if (key == QStringLiteral("quit-on-success")) *preference = WindowPreference::QuitOnSuccess;
    else return false;
    return true;
}

void assignError(QString *error, const QString &text)
{
    if (error) *error = text;
}
}

WindowSettings::WindowSettings(QString filePath)
    : path(filePath.isEmpty() ? defaultFilePath() : filePath)
{
    load();
}

bool WindowSettings::load()
{
    current = WindowPreference::Keep;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject()) return false;
    const auto root = document.object();
    if (root.value("schema").toInt() != schemaVersion) return false;
    WindowPreference preference;
    if (!preferenceFromKey(root.value("preference").toString(), &preference)) return false;
    current = preference;
    return true;
}

bool WindowSettings::save(WindowPreference preference, QString *error)
{
    const QJsonObject root{{QStringLiteral("schema"), schemaVersion},
                           {QStringLiteral("preference"), preferenceKey(preference)}};
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        assignError(error, i18n::text("app.windowpolicy.error.create_data_dir").arg(info.absolutePath()));
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        assignError(error, i18n::text("app.windowpolicy.error.write_window_setting").arg(path));
        return false;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        assignError(error, i18n::text("app.windowpolicy.error.save_window_setting").arg(path));
        return false;
    }
    current = preference;
    return true;
}

WindowPolicy::WindowPolicy(WindowPreference preference) : mode(preference)
{
}

void WindowPolicy::setIntentHandler(std::function<void(WindowIntent)> handler)
{
    this->handler = std::move(handler);
}

void WindowPolicy::emitIntent(WindowIntent intent)
{
    if (handler) handler(intent);
}

void WindowPolicy::launchStarting()
{
    // Java 进程已创建但游戏尚未确认运行：窗口保持可操作。
    hidden = false;
    quit = false;
    emitIntent(WindowIntent::Keep);
}

void WindowPolicy::launchSucceeded()
{
    // 只有取得游戏已开始运行的信号后，隐藏与退出才生效。
    if (hidden || quit) {
        emitIntent(WindowIntent::Keep);
        return;
    }
    switch (mode) {
    case WindowPreference::Keep:
        emitIntent(WindowIntent::Keep);
        return;
    case WindowPreference::HideUntilExit:
        hidden = true;
        emitIntent(WindowIntent::Hide);
        return;
    case WindowPreference::QuitOnSuccess:
        quit = true;
        emitIntent(WindowIntent::Quit);
        return;
    }
}

void WindowPolicy::gameEnded()
{
    // 游戏正常结束或崩溃：隐藏模式恢复窗口，其余偏好不再改变窗口。
    if (!hidden) {
        emitIntent(WindowIntent::Keep);
        return;
    }
    hidden = false;
    emitIntent(WindowIntent::Restore);
}

void WindowPolicy::launchFailed()
{
    // 启动成功前失败：保留可操作窗口。窗口若已隐藏（防御路径）则恢复它。
    if (!hidden) {
        emitIntent(WindowIntent::Keep);
        return;
    }
    hidden = false;
    emitIntent(WindowIntent::Restore);
}
