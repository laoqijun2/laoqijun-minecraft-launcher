#pragma once

#include "i18n.h"
#include "packworkflow.h"

#include <QObject>
#include <QMap>
#include <QThreadPool>
#include <QVariantList>
#include <QVariantMap>

class PackController final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString status READ status NOTIFY progressChanged)
    Q_PROPERTY(QVariantMap statusMessage READ statusMessage NOTIFY progressChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    Q_PROPERTY(QVariantMap errorMessage READ errorMessage NOTIFY errorChanged)
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(QVariantMap preview READ preview NOTIFY previewChanged)
    Q_PROPERTY(QVariantList entries READ entries NOTIFY previewChanged)
    Q_PROPERTY(QVariantMap exportInfo READ exportInfo NOTIFY exportChanged)
    Q_PROPERTY(QVariantList exportItems READ exportItems NOTIFY exportChanged)
public:
    explicit PackController(QObject *parent = nullptr);
    ~PackController() override;
    void setSetup(const packs::Setup &value) { setup = value; }
    void setGuard(std::function<QString()> check) { guard = std::move(check); }
    void setCreator(std::function<bool()> start, std::function<void()> stop,
                    std::function<QString()> lastError = {});
    void finishCreation(const InstallResult &result, const QString &failure);
    bool busy() const { return working; }
    QString status() const { return message.render(); }
    QString error() const { return failure.render(); }
    QVariantMap statusMessage() const;
    QVariantMap errorMessage() const;
    Q_INVOKABLE QString messageText(qint64 token) const;
    double progress() const { return fraction; }
    QVariantMap preview() const;
    QVariantList entries() const;
    QVariantMap exportInfo() const;
    QVariantList exportItems() const;
    Q_INVOKABLE bool createInstance(const QString &name, const QString &group, const QString &icon);
    Q_INVOKABLE bool inspectSource(const QString &source);
    Q_INVOKABLE void setSelected(int index, bool enabled);
    Q_INVOKABLE void replaceFile(int index, const QString &fileUrl);
    Q_INVOKABLE bool importPack(const QString &name, const QString &group, const QString &icon);
    Q_INVOKABLE bool prepareExport(const QString &id);
    Q_INVOKABLE void selectExport(int index, bool enabled);
    Q_INVOKABLE void setExportMode(int index, const QString &mode);
    Q_INVOKABLE void selectAllExport(bool enabled);
    Q_INVOKABLE void setModIds(int index, const QString &platform, const QString &projectId, const QString &versionId);
    Q_INVOKABLE bool identifyMods();
    Q_INVOKABLE bool exportPack(const QString &outputUrl, const QString &name, const QString &icon,
                                const QString &description, const QString &version);
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void reset();
signals:
    void busyChanged();
    void progressChanged();
    void errorChanged();
    void previewChanged();
    void exportChanged();
    void created(const QString &id);
    void imported(const QString &id);
    void exported(const QString &path);
private:
    struct Result {
        packs::Preview data;
        packs::Prepared prepared;
        QString error;
        i18n::Message keyedError;
        i18n::Message keyedStatus;
    };
    using Work = std::function<Result(const packs::Context &)>;
    using Done = std::function<void(Result &)>;
    void run(const i18n::Message &label, Work work, Done done);
    void schedulePreviewChanged();
    void scheduleExportChanged();
    void started(const i18n::Message &label);
    void finished(const i18n::Message &status, const i18n::Message &error = {});
    bool fail(const i18n::Message &error);
    bool canWrite();
    bool exportValid();
    QVariantMap snapshot(const i18n::Message &value, qint64 token) const;
    qint64 retainMessage(const i18n::Message &value);
    void setState(i18n::Message &slot, qint64 &token, const i18n::Message &value);
    QThreadPool pool;
    DownloadCancelPtr token;
    packs::Setup setup;
    std::function<QString()> guard;
    std::function<bool()> create;
    std::function<void()> cancelCreate;
    std::function<QString()> createError;
    InstanceRequest pending;
    bool working = false;
    bool creating = false;
    bool previewNotifyPending = false;
    bool exportNotifyPending = false;
    i18n::Message message;
    i18n::Message failure;
    qint64 messageToken = 0;
    qint64 failureToken = 0;
    qint64 nextMessageToken = 1;
    QMap<qint64, i18n::Message> retainedMessages;
    QString exportId;
    double fraction = -1;
    packs::Preview source, output;
};
