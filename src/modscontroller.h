#pragma once

#include "download.h"
#include "i18n.h"
#include "instances.h"
#include "moddeps.h"

#include <QFutureWatcher>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QThreadPool>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>
#include <memory>

class AppController;

// 模组前置库控制器（工单 06）：从 Home::addModsToInstance 与 ModDependencyDialog 提取。
// 只读实例信息（InstanceStore + 版本目录 + 实例实际使用的 Java），把选中的模组 JAR 交给
// ModDependencyApp 查询/核对/补齐；写入只发生在实例的 mods 目录，预览不改动实例。
//
// 状态机（state）：
//  - idle       尚未查询，或实例/模组选择已变化
//  - querying   正在后台查询 Modrinth 官方 Fabric API 版本并核对 SHA1/大小
//  - preview    预览成功且有可补齐内容；canInstall 表示能否立即补齐（无待处理项）
//  - ready      预览成功且无需写入（所选模组与前置库已就绪）
//  - error      查询或补齐失败（errorText/errorSuggestion 给原因与恢复建议；必要时 preview 仍保留）
//  - installing 正在后台补齐（下载前置库并写入实例 mods 目录）
//  - cancelled  玩家取消（实例与已写入内容保持原样）
//  - done       补齐完成（installResult/resultText/addedFiles 给出结果）
//
// 取消：查询/补齐任务登记到注入的 AppController（kind "mods"，label「模组前置库」）；
// 取消会置位 DownloadCancel 令牌，包装后的取数/下载实现据此中止在途请求并保留断点。
// 进度：ModDependencyApp 不提供逐字节进度，本控制器只暴露不确定进度（busy/progressText）。
class ModsController : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList instanceOptions READ instanceOptions NOTIFY instancesChanged)
    Q_PROPERTY(bool hasInstances READ hasInstances NOTIFY instancesChanged)
    Q_PROPERTY(QString currentInstanceId READ currentInstanceId NOTIFY currentInstanceChanged)
    Q_PROPERTY(QString currentInstanceName READ currentInstanceName NOTIFY currentInstanceChanged)
    Q_PROPERTY(QString modsDirectory READ modsDirectory NOTIFY currentInstanceChanged)
    Q_PROPERTY(QString versionDirectory READ versionDirectory NOTIFY currentInstanceChanged)
    Q_PROPERTY(QString gameVersion READ gameVersion NOTIFY currentInstanceChanged)
    Q_PROPERTY(QString loaderName READ loaderName NOTIFY currentInstanceChanged)
    Q_PROPERTY(QString javaText READ javaText NOTIFY currentInstanceChanged)
    Q_PROPERTY(QVariantList modFiles READ modFiles NOTIFY modFilesChanged)
    Q_PROPERTY(int modFileCount READ modFileCount NOTIFY modFilesChanged)
    Q_PROPERTY(QString state READ state NOTIFY stateChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY stateChanged)
    Q_PROPERTY(QString progressText READ progressText NOTIFY stateChanged)
    Q_PROPERTY(QString errorText READ errorText NOTIFY stateChanged)
    Q_PROPERTY(QString errorSuggestion READ errorSuggestion NOTIFY stateChanged)
    Q_PROPERTY(QString previewSummary READ previewSummary NOTIFY stateChanged)
    Q_PROPERTY(QString previewText READ previewText NOTIFY stateChanged)
    Q_PROPERTY(QVariantList previewItems READ previewItems NOTIFY stateChanged)
    Q_PROPERTY(QStringList previewNotes READ previewNotes NOTIFY stateChanged)
    Q_PROPERTY(bool canInstall READ canInstall NOTIFY stateChanged)
    Q_PROPERTY(QString installBlockedReason READ installBlockedReason NOTIFY stateChanged)
    Q_PROPERTY(QString resultText READ resultText NOTIFY resultChanged)
    Q_PROPERTY(QVariantMap installResult READ installResult NOTIFY resultChanged)
    Q_PROPERTY(QStringList addedFiles READ addedFiles NOTIFY resultChanged)
    Q_PROPERTY(int addedCount READ addedCount NOTIFY resultChanged)
    Q_PROPERTY(int downloadedCount READ downloadedCount NOTIFY resultChanged)
    Q_PROPERTY(int reusedCount READ reusedCount NOTIFY resultChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusChanged)

public:
    // setup.fetch / setup.download 可注入假实现用于离屏测试；sourcePolicy 跟随设置页的下载源。
    explicit ModsController(const ModDependencySetup &setup = ModDependencySetup(),
                            AppController *app = nullptr, QObject *parent = nullptr);
    ~ModsController() override;

    void setModDependencySetup(const ModDependencySetup &setup);
    ModDependencySetup modDependencySetup() const { return m_setup; }
    // 跟随 SettingsController::sourcePolicyChanged 更新；已锁定的来源策略会阻止从 Modrinth 下载。
    void setSourcePolicy(const DownloadSourcePolicy &policy);
    DownloadSourcePolicy sourcePolicy() const { return m_sourcePolicy; }
    void setAppController(AppController *app);
    AppController *appController() const { return m_app; }

    QVariantList instanceOptions() const;
    bool hasInstances() const { return !m_instances.isEmpty(); }
    QString currentInstanceId() const { return m_currentInstanceId; }
    QString currentInstanceName() const { return m_currentInstanceName; }
    QString modsDirectory() const { return m_modsDirectory; }
    QString versionDirectory() const { return m_versionDirectory; }
    QString gameVersion() const { return m_gameVersion; }
    QString loaderName() const { return m_loaderName; }
    QString javaText() const { return m_javaText; }
    QVariantList modFiles() const;
    int modFileCount() const { return m_modFiles.size(); }
    QString state() const { return m_state; }
    bool busy() const;
    QString progressText() const;
    QString errorText() const { return m_errorText.render(); }
    QString errorSuggestion() const { return m_errorSuggestion.render(); }
    QString previewSummary() const { return m_previewSummary; }
    QString previewText() const { return m_previewText; }
    QVariantList previewItems() const { return m_previewItems; }
    QStringList previewNotes() const { return m_previewNotes; }
    bool canInstall() const;
    QString installBlockedReason() const;
    QString resultText() const { return m_resultText.render(); }
    QVariantMap installResult() const;
    QStringList addedFiles() const { return m_addedFiles; }
    int addedCount() const { return m_installResult.added; }
    int downloadedCount() const { return m_installResult.downloaded; }
    int reusedCount() const { return m_installResult.reused; }
    QString statusText() const { return m_statusText.render(); }

    // 重新读取实例列表（首页/实例页新建或导入后调用）；保留仍存在的当前选择。
    Q_INVOKABLE void refresh();
    Q_INVOKABLE bool selectInstance(const QString &id);
    // 选择要添加的模组 JAR（多个文件）；改变选择会清空上一次预览。
    Q_INVOKABLE void setModFiles(const QStringList &paths);
    Q_INVOKABLE void addModFile(const QString &path);
    Q_INVOKABLE void removeModFile(const QString &path);
    Q_INVOKABLE void clearModFiles();
    // 查询前置库并生成预览（后台线程；可取消）。
    Q_INVOKABLE void query();
    // 按当前预览补齐到实例（后台线程；可取消；失败/取消不留下本次新增文件）。
    Q_INVOKABLE void start();
    // 取消进行中的查询/补齐；结果到达后进入 cancelled，不写入文件。
    Q_INVOKABLE void cancel();
    // 失败/取消后的恢复入口：预览可复用则重试补齐，否则重新查询。
    Q_INVOKABLE void retry();

signals:
    void instancesChanged();
    void currentInstanceChanged();
    void modFilesChanged();
    void stateChanged();
    void resultChanged();
    void statusChanged();
    void sourcePolicyChanged();

private:
    struct InstanceInfo {
        QString id;
        QString name;
        QString gameVersion;
        QString loaderName;
        QString javaText;
    };

    void refreshInstances();
    void recomputeTarget();
    const GameInstance *currentInstance() const;
    ModDependencyTarget buildTarget(const GameInstance &chosen) const;
    InstanceInfo describeInstance(const GameInstance &instance) const;
    ModDependencySetup workerSetup(const std::shared_ptr<DownloadCancel> &token) const;
    QVariantList buildPreviewItems(const ModDependencyPreview &preview) const;
    QString buildPreviewSummary(const ModDependencyPreview &preview) const;
    void previewFinished();
    void installFinished();
    void resetPreview();
    void setError(const i18n::Message &reason, const i18n::Message &suggestion, const i18n::Message &status);
    void clearError();
    void setStatus(const i18n::Message &text);
    void clearTask();
    bool previewInstallable() const;

    ModDependencySetup m_setup;
    DownloadSourcePolicy m_sourcePolicy;
    AppController *m_app = nullptr;
    QThreadPool m_pool;
    QFutureWatcher<ModDependencyPreview> m_previewWatcher;
    QFutureWatcher<ModDependencyInstallResult> m_installWatcher;

    QList<GameInstance> m_instances;
    QString m_currentInstanceId;
    QString m_currentInstanceName;
    QString m_modsDirectory;
    QString m_versionDirectory;
    QString m_gameVersion;
    QString m_loaderName;
    QString m_javaText;

    QStringList m_modFiles;
    QString m_state = "idle";
    i18n::Message m_errorText;
    i18n::Message m_errorSuggestion;
    QString m_previewSummary;
    QString m_previewText;
    QVariantList m_previewItems;
    QStringList m_previewNotes;
    ModDependencyPreview m_preview;
    ModDependencyInstallResult m_installResult;
    i18n::Message m_resultText;
    QStringList m_addedFiles;
    i18n::Message m_statusText;

    std::shared_ptr<DownloadCancel> m_cancelToken;
    bool m_cancelRequested = false;
    QString m_taskId;
    bool m_shuttingDown = false;
};
