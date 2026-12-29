#pragma once

#include "packworkflow.h"
#include <QObject>
#include <QThreadPool>
#include <QVariantList>

class PackController final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString status READ status NOTIFY progressChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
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
    // lastError 用于在安装未能开始时转达下载控制器的具体原因（省略时使用通用提示）。
    void setCreator(std::function<bool()> start, std::function<void()> stop,
                    std::function<QString()> lastError = {});
    void finishCreation(const InstallResult &result, const QString &failure);

    bool busy() const { return working; }
    QString status() const { return message; }
    QString error() const { return failure; }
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
    // 导出树：对目录递归设置 bundle/manifest/exclude；selectAllExport 全选/全不选。
    // 补丁只由作者逐项勾选随包，全选不会自动打包补丁；替换与 OptiFine 永不随包。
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
        QString error, status;
    };
    using Work = std::function<Result(const packs::Context &)>;
    using Done = std::function<void(Result &)>;
    void run(const QString &label, Work work, Done done);
    // 全选/逐项连续修改时合并通知：一次事件循环只重建并通知一次列表，避免大清单 O(n²)。
    void schedulePreviewChanged();
    void scheduleExportChanged();
    void started(const QString &label);
    void finished(const QString &status, const QString &error = {});
    bool fail(const QString &error);
    bool canWrite();
    bool exportValid();
    QThreadPool pool;
    DownloadCancelPtr token;
    packs::Setup setup;
    std::function<QString()> guard;
    std::function<bool()> create;
    std::function<void()> cancelCreate;
    std::function<QString()> createError;
    InstanceRequest pending;
    bool working = false, creating = false;
    bool previewNotifyPending = false, exportNotifyPending = false;
    QString message, failure, exportId;
    double fraction = -1;
    packs::Preview source, output;
};
