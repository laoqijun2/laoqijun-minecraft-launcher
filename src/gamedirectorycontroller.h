#pragma once

#include "i18n.h"

#include <QFutureWatcher>
#include <QObject>
#include <QUrl>
#include <functional>
#include <utility>

// 首页与下载页共享同一个已确认位置；编辑中的路径仅属于对话框。
class GameDirectoryController final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString path READ path NOTIFY directoryChanged)
    Q_PROPERTY(QString defaultPath READ defaultPath CONSTANT)
    Q_PROPERTY(bool needsMigration READ needsMigration NOTIFY directoryChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
public:
    explicit GameDirectoryController(const QString &index = {}, QObject *parent = nullptr);
    ~GameDirectoryController() override;

    QString path() const { return m_path; }
    QString defaultPath() const;
    QString installationError() const;
    bool needsMigration() const { return m_legacy; }
    bool busy() const { return m_busy; }
    QString error() const { return m_error.render(); }
    void setBusyCheck(std::function<bool()> check) { m_blocked = std::move(check); }

    Q_INVOKABLE void requestChange();
    Q_INVOKABLE QString localPath(const QUrl &folder) const { return folder.toLocalFile(); }
    Q_INVOKABLE bool confirm(const QString &target);

signals:
    void changeRequested();
    void directoryChanged();
    void busyChanged();
    void errorChanged();

private:
    void setError(const i18n::Message &message);
    QString m_index;
    QString m_path;
    i18n::Message m_error;
    bool m_legacy = false;
    bool m_busy = false;
    std::function<bool()> m_blocked;
    QFutureWatcher<QString> m_copy;
};
