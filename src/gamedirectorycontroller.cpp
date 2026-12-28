#include "gamedirectorycontroller.h"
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
    connect(&m_copy, &QFutureWatcher<QString>::finished, this, [this] {
        const auto failure = m_copy.result();
        m_busy = false;
        if (failure.isEmpty()) {
            const InstanceStore current(m_index);
            m_path = current.managedGameRoot();
            m_legacy = current.needsMigration();
            emit directoryChanged();
        } else {
            setError(failure);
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
    if (m_busy) return QStringLiteral("请等待游戏目录归并完成。");
    const InstanceStore store(m_index);
    QString error;
    if (!store.storageAvailable(&error)) return error;
    if (store.managedGameRoot() != m_path)
        return QStringLiteral("游戏目录已经更改，请重新启动后再安装。");
    return {};
}

void GameDirectoryController::setError(const QString &message)
{
    if (m_error == message) return;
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
        setError(QStringLiteral("请先关闭游戏，等待检查、下载、导入等任务结束后再试。"));
        return false;
    }
    const auto destination = QDir::cleanPath(QDir::fromNativeSeparators(target.trimmed()));
    if (destination.isEmpty() || !QDir::isAbsolutePath(destination) || destination.startsWith(':')
        || QDir(destination).isRoot()) {
        setError(QStringLiteral("请选择本机的游戏根目录，不要选择磁盘根目录或相对路径。"));
        return false;
    }
    if (!m_legacy && destination == m_path) {
        setError(QStringLiteral("已经在使用这个游戏目录。"));
        return false;
    }
    setError({});
    m_busy = true;
    emit busyChanged();
    // 只在玩家确认后启动。工作线程重新读取索引，不复用上次打开窗口时的实例列表。
    m_copy.setFuture(QtConcurrent::run([index = m_index, source = m_path, destination] {
        InstanceStore store(index);
        if (store.managedGameRoot() != source)
            return QStringLiteral("游戏目录已在其他窗口更改，请重新启动后再试。");
        QString error;
        if (!store.relocate(destination, &error) && error.isEmpty())
            return QStringLiteral("无法归并游戏目录，已保留原位置。");
        return error;
    }));
    return true;
}
