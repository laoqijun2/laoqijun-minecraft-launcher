#include "gamedirectorycontroller.h"
#include "i18n.h"
#include "instances.h"

#include <QDir>
#include <QFileInfo>
#include <QtConcurrent/QtConcurrentRun>

GameDirectoryController::GameDirectoryController(const QString &index, QObject *parent)
    : QObject(parent)
{
    const InstanceStore store(index);
    m_index = store.filePath();
    m_path = store.managedGameRoot();
    m_legacy = store.needsMigration();
    // 语言热切换：错误文案是 i18n::Message，getter 重新渲染后通知绑定。
    if (I18n *context = I18n::instance())
        connect(context, &I18n::languageChanged, this, [this] { emit errorChanged(); });
    connect(&m_copy, &QFutureWatcher<QString>::finished, this, [this] {
        const auto failure = m_copy.result();
        m_busy = false;
        if (failure.isEmpty()) {
            const InstanceStore current(m_index);
            m_path = current.managedGameRoot();
            m_legacy = current.needsMigration();
            emit directoryChanged();
        } else {
            setError(i18n::Message::raw(failure));
        }
        emit busyChanged();
    });
}

GameDirectoryController::~GameDirectoryController()
{
    // 不允许退出打断正在发布的目录和索引。
    m_copy.waitForFinished();
}

QString GameDirectoryController::defaultPath() const
{
    return QFileInfo(m_index).absolutePath() + QStringLiteral("/game");
}

QString GameDirectoryController::installationError() const
{
    if (m_busy) return i18n::text("launch.gamedirectory.error.busy");
    const InstanceStore store(m_index);
    QString error;
    if (!store.storageAvailable(&error)) return error;
    if (store.managedGameRoot() != m_path)
        return i18n::text("launch.gamedirectory.error.changed_restart_to_install");
    return {};
}

void GameDirectoryController::setError(const i18n::Message &message)
{
    if (m_error.render() == message.render()) return;
    m_error = message;
    emit errorChanged();
}

void GameDirectoryController::requestChange()
{
    if (m_busy) return;
    setError({});
    emit changeRequested();
}

bool GameDirectoryController::confirm(const QString &target)
{
    if (m_busy) return false;
    if (m_blocked && m_blocked()) {
        setError(i18n::message("launch.gamedirectory.error.close_game_and_wait"));
        return false;
    }
    const auto destination = QDir::cleanPath(QDir::fromNativeSeparators(target.trimmed()));
    if (destination.isEmpty() || !QDir::isAbsolutePath(destination) || destination.startsWith(':')
        || QDir(destination).isRoot()) {
        setError(i18n::message("launch.gamedirectory.error.invalid_path"));
        return false;
    }
    if (!m_legacy && destination == m_path) {
        setError(i18n::message("launch.gamedirectory.error.already_in_use"));
        return false;
    }
    setError({});
    m_busy = true;
    emit busyChanged();
    // 只在玩家确认后启动。工作线程重新读取索引，不复用上次打开窗口时的实例列表。
    m_copy.setFuture(QtConcurrent::run([index = m_index, source = m_path, destination] {
        InstanceStore store(index);
        if (store.managedGameRoot() != source)
            return i18n::text("launch.gamedirectory.error.changed_in_other_window");
        QString error;
        if (!store.relocate(destination, &error) && error.isEmpty())
            return i18n::text("launch.gamedirectory.error.relocate_failed_kept_original");
        return error;
    }));
    return true;
}
