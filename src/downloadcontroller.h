#pragma once

#include "catalog.h"
#include "download.h"
#include "i18n.h"
#include "install.h"
#include "installgroups.h"
#include "loader.h"
#include "optifinecompat.h"
#include "optifinemeta.h"
#include "versionlistmodel.h"

#include <QFutureWatcher>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

// 下载页控制器（无控件依赖，供 QML 绑定）：版本清单、版本分区模型、版本预览、
// 加载器与 OptiFine 选择、安装清单分组与确认数据、安装/取消/恢复与进度。
//
// 用法（main.cpp 注入真实取数；测试注入假取数）：
//   CatalogSetup catalog; catalog.fetch = httpFetch(); catalog.cache = CatalogCache::defaults();
//   catalog.reuseRoot = ...; catalog.source = policy;
//   InstallSetup install; install.fetch = catalog.fetch; install.download = httpDownloadFetch();
//   install.source = policy; install.gameRoot = ...; install.javaRoot = ...; install.systemJava = ...;
//   auto *downloads = new DownloadController(catalog, install, parent);
// 所有公开方法都应在控制器所属线程（GUI 线程）调用；后台工作经 QtConcurrent 执行，
// 结果回到所属线程后才更新状态与发出信号。
class DownloadController : public QObject {
    Q_OBJECT
    // ---- 版本清单 ----
    Q_PROPERTY(bool catalogLoading READ catalogLoading NOTIFY catalogChanged)
    Q_PROPERTY(bool catalogLoaded READ catalogLoaded NOTIFY catalogChanged)
    Q_PROPERTY(QString catalogError READ catalogError NOTIFY catalogChanged)
    Q_PROPERTY(bool catalogEmpty READ catalogEmpty NOTIFY catalogChanged)
    Q_PROPERTY(QString latestRelease READ latestRelease NOTIFY catalogChanged)
    Q_PROPERTY(QString latestSnapshot READ latestSnapshot NOTIFY catalogChanged)
    // 来源描述：例如「Mojang 官方版本清单（在线）」或「…（本地缓存）」；notes 另见 catalogNotes。
    Q_PROPERTY(QString catalogSourceText READ catalogSourceText NOTIFY catalogChanged)
    Q_PROPERTY(QStringList catalogNotes READ catalogNotes NOTIFY catalogChanged)
    // 版本列表模型（分区头 + 版本行）；QML ListView 的 model 指向它。
    Q_PROPERTY(VersionListModel *versionModel READ versionModel CONSTANT)

    // ---- 自动安装 / 选中版本 ----
    // "latestRelease"（默认）、"latestSnapshot" 或 ""（手动选择）。setAutoVersion() 会切到对应版本。
    Q_PROPERTY(QString autoVersion READ autoVersion WRITE setAutoVersion NOTIFY autoVersionChanged)
    Q_PROPERTY(QString selectedVersionId READ selectedVersionId NOTIFY selectionChanged)
    // 选中版本的信息：id、type、tag、partition、releaseDate、latestRelease、latestSnapshot。
    Q_PROPERTY(QVariantMap selectedVersion READ selectedVersion NOTIFY selectionChanged)

    // ---- 版本预览 ----
    Q_PROPERTY(bool previewLoading READ previewLoading NOTIFY previewChanged)
    Q_PROPERTY(bool previewReady READ previewReady NOTIFY previewChanged)
    Q_PROPERTY(bool previewBlocked READ previewBlocked NOTIFY previewChanged)
    Q_PROPERTY(QString previewError READ previewError NOTIFY previewChanged)
    // 预览结构：id/type/tag、Java 要求、类别、大小汇总、加载器信息、未知项、notes 等。
    Q_PROPERTY(QVariantMap preview READ preview NOTIFY previewChanged)
    Q_PROPERTY(bool previewGated READ previewGated NOTIFY previewChanged)
    Q_PROPERTY(QString previewGateError READ previewGateError NOTIFY previewChanged)
    Q_PROPERTY(QStringList previewRecovery READ previewRecovery NOTIFY previewChanged)
    Q_PROPERTY(bool previewAllowMetadataSwitch READ allowMetadataSourceSwitch NOTIFY previewChanged)

    // ---- 加载器 ----
    Q_PROPERTY(bool loadersLoading READ loadersLoading NOTIFY loadersChanged)
    // 加载器族与构建列表：原版 / Forge / NeoForge / Fabric / Quilt / OptiFine / LiteLoader / Legacy Fabric。
    Q_PROPERTY(QVariantList loaderFamilies READ loaderFamilies NOTIFY loadersChanged)
    // 当前族键：none / forge / neoforge / fabric / quilt / optifine / liteloader / legacyfabric。
    Q_PROPERTY(QString loaderFamily READ loaderFamily NOTIFY loaderSelectionChanged)
    Q_PROPERTY(QString loaderFamilyName READ loaderFamilyName NOTIFY loaderSelectionChanged)
    Q_PROPERTY(QString loaderBuild READ loaderBuild NOTIFY loaderSelectionChanged)
    Q_PROPERTY(QString loaderStatus READ loaderStatus NOTIFY loadersChanged)
    // 所选加载器不可用时的原因（来自预览的 loaderError）；空表示可用。
    Q_PROPERTY(QString loaderError READ loaderError NOTIFY previewChanged)

    // ---- OptiFine ----
    Q_PROPERTY(bool optiFineLoading READ optiFineLoading NOTIFY optiFineChanged)
    // 官方下载页为当前版本列出的发行版；每项带 build、label、兼容结论与推荐标记。
    Q_PROPERTY(QVariantList optiFineBuilds READ optiFineBuilds NOTIFY optiFineChanged)
    Q_PROPERTY(QString optiFineBuild READ optiFineBuild NOTIFY optiFineChanged)
    Q_PROPERTY(bool optiFineEnabled READ optiFineEnabled NOTIFY optiFineChanged)
    Q_PROPERTY(QString optiFineStatus READ optiFineStatus NOTIFY optiFineChanged)
    Q_PROPERTY(QString optiFineGuidance READ optiFineGuidance NOTIFY optiFineChanged)
    Q_PROPERTY(QString optiFinePackagePath READ optiFinePackagePath NOTIFY optiFineChanged)
    Q_PROPERTY(bool optiFinePackageReady READ optiFinePackageReady NOTIFY optiFineChanged)
    Q_PROPERTY(QString optiFinePackageMessage READ optiFinePackageMessage NOTIFY optiFineChanged)
    Q_PROPERTY(QString optiFinePackageProblem READ optiFinePackageProblem NOTIFY optiFineChanged)
    Q_PROPERTY(QVariantMap optiFineCompatibility READ optiFineCompatibility NOTIFY optiFineChanged)
    Q_PROPERTY(QString optiFinePageUrl READ optiFinePageUrl NOTIFY optiFineChanged)

    // ---- 安装清单分组 / 安装前确认 ----
    // 分组列表：必需项·游戏本体、必需项·游戏资源、必需项·运行环境、附加组件（可选）、已可复用。
    Q_PROPERTY(QVariantList installGroups READ installGroups NOTIFY installGroupsChanged)
    // 汇总：expectedDownloadBytes / reusableBytes / unknownItems / 格式化文本 / summaryText 等。
    Q_PROPERTY(QVariantMap installSummary READ installSummary NOTIFY installGroupsChanged)
    // 安装前确认数据（版本、类型、来源与策略、安装位置、加载器、OptiFine、预计下载/可复用、分组摘要、Java）。
    Q_PROPERTY(QVariantMap confirmation READ confirmation NOTIFY confirmationChanged)
    Q_PROPERTY(QString confirmationText READ confirmationText NOTIFY confirmationChanged)
    Q_PROPERTY(bool installReady READ installReady NOTIFY installAvailabilityChanged)
    Q_PROPERTY(QString installBlockedReason READ installBlockedReason NOTIFY installAvailabilityChanged)

    // ---- 安装状态 ----
    // idle / running / succeeded / failed / cancelled。
    Q_PROPERTY(QString installState READ installState NOTIFY installStateChanged)
    Q_PROPERTY(bool installing READ installing NOTIFY installStateChanged)
    Q_PROPERTY(bool cancelling READ cancelling NOTIFY installStateChanged)
    Q_PROPERTY(QString installError READ installError NOTIFY installStateChanged)
    Q_PROPERTY(QStringList installRecoveryActions READ installRecoveryActions NOTIFY installStateChanged)
    Q_PROPERTY(QStringList installNotes READ installNotes NOTIFY installStateChanged)
    // 锁定来源缺项而暂停的文件：每项 { relativePath, label, failure, recoveryHint, hasLocalFile, otherSourceAllowed }。
    Q_PROPERTY(QVariantList pausedFiles READ pausedFiles NOTIFY installStateChanged)
    Q_PROPERTY(bool installGated READ installGated NOTIFY installStateChanged)
    // 最近一次安装结果（含 installed 信息：versionId/versionDirectory/loaderInstalled/optiFineInstalled/java 等）。
    Q_PROPERTY(QVariantMap installResult READ installResult NOTIFY installStateChanged)
    // 完成摘要（例如「已安装 1.20.1：…」）或取消提示（「已取消，可续传」）。
    Q_PROPERTY(QString installSummaryText READ installSummaryText NOTIFY installStateChanged)
    // 面向玩家的状态文本：运行中为阶段/进度，结束时为完成/失败/取消说明（失败含恢复提示）。
    Q_PROPERTY(QString installStatusText READ installStatusText NOTIFY installStateChanged)

    // ---- 安装进度（约 100 ms 节流；QML 不轮询） ----
    Q_PROPERTY(QString progressPhase READ progressPhase NOTIFY progressChanged)
    Q_PROPERTY(QString progressCurrentFile READ progressCurrentFile NOTIFY progressChanged)
    Q_PROPERTY(QString progressCurrentSource READ progressCurrentSource NOTIFY progressChanged)
    Q_PROPERTY(int progressFilesTotal READ progressFilesTotal NOTIFY progressChanged)
    Q_PROPERTY(int progressFilesCompleted READ progressFilesCompleted NOTIFY progressChanged)
    Q_PROPERTY(qint64 progressBytesTotal READ progressBytesTotal NOTIFY progressChanged)
    Q_PROPERTY(qint64 progressBytesCompleted READ progressBytesCompleted NOTIFY progressChanged)
    // 在途字节：正在下载但尚未完成的字节，计入进度比例（避免大文件长时间停在 0%）。
    Q_PROPERTY(qint64 progressBytesInFlight READ progressBytesInFlight NOTIFY progressChanged)
    // 0..1：按 (completedBytes + inFlightBytes) / totalBytes 计算；无字节信息时按文件计数。
    Q_PROPERTY(double progressValue READ progressValue NOTIFY progressChanged)
    Q_PROPERTY(QString progressText READ progressText NOTIFY progressChanged)
    // 实际来源统计（下载/复用/换源/本地补件/暂停），尚未有内容时为空。
    Q_PROPERTY(QString progressSourceSummary READ progressSourceSummary NOTIFY progressChanged)

public:
    explicit DownloadController(QObject *parent = nullptr);
    DownloadController(const CatalogSetup &catalog, const InstallSetup &install,
                       QObject *parent = nullptr);
    ~DownloadController() override;

    // 注入配置。真实启动器传入 httpFetch()/httpDownloadFetch() 与默认目录；测试注入假取数。
    void setCatalogSetup(const CatalogSetup &setup);
    void setInstallSetup(const InstallSetup &setup);
    void setDirectoryCheck(const std::function<QString()> &check) { m_directoryCheck = check; }
    CatalogSetup catalogSetup() const { return m_catalogSetup; }
    InstallSetup installSetup() const { return m_installSetup; }
    void setFetch(const CatalogFetch &fetch);
    void setDownloadFetch(const DownloadFetch &download);
    // 下载选项（档位/并发/限速等预留）；cancel 与 recoveries 由控制器在每次安装时填写。
    void setDownloadOptions(const DownloadOptions &options);
    DownloadOptions downloadOptions() const { return m_downloadOptions; }

    // ---- 版本清单 ----
    Q_INVOKABLE void loadCatalog();
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void cancelLoad();
    // 语言热切换：按已保存的稳定状态重算文案并只读通知界面；不重新取数、不重新安装，
    // 保留当前版本/加载器/OptiFine 选择、版本列表的搜索/过滤/折叠与编辑中的状态。
    void retranslate();
    // ---- 选择与预览 ----
    Q_INVOKABLE void selectVersion(const QString &versionId);
    Q_INVOKABLE void setAutoVersion(const QString &key);
    Q_INVOKABLE bool refreshPreview();
    // 玩家授权「仅为本次预览/安装所需的元数据临时改用另一来源」后重试预览与加载器列表。
    Q_INVOKABLE bool retryPreviewMetadata();
    // ---- 加载器 / OptiFine ----
    Q_INVOKABLE bool selectLoaderFamily(const QString &familyKey);
    Q_INVOKABLE bool selectLoaderBuild(const QString &build);
    // 选择 OptiFine 发行版；空字符串表示不安装 OptiFine。
    Q_INVOKABLE bool selectOptiFine(const QString &build);
    // 选择从 OptiFine 官网取得的本地安装包；空字符串表示清除本地包（改用缓存或等待选择）。
    Q_INVOKABLE bool selectOptiFinePackage(const QString &path);
    Q_INVOKABLE void clearOptiFinePackage();
    // ---- 安装 / 取消 / 恢复 ----
    Q_INVOKABLE bool install();
    Q_INVOKABLE bool retryInstall();
    // 取消安装：置取消令牌；结果为已取消时保留 .part 断点，可再次安装续传。
    Q_INVOKABLE void cancel();
    // 为某个暂停文件提供经 SHA1/大小校验的本地补件，然后重试同一份安装清单。
    Q_INVOKABLE bool recoverLocalFile(const QString &relativePath, const QString &localPath);
    // 仅为某个暂停文件临时改用另一来源，然后重试同一份安装清单。
    Q_INVOKABLE bool recoverOtherSource(const QString &relativePath);
    // 授权仅为元数据临时改用另一来源，然后重试预览（或上次安装）。
    Q_INVOKABLE bool recoverMetadataSource();
    // 清空玩家为单个文件选择的恢复方式（下一次 install() 从头按原锁定设置进行）。
    Q_INVOKABLE void clearRecoveries();

    // ---- 读取属性（C++/测试） ----
    bool catalogLoading() const { return m_catalogLoading; }
    bool catalogLoaded() const { return m_catalogLoaded; }
    QString catalogError() const;
    bool catalogEmpty() const { return m_catalogEmpty; }
    QString latestRelease() const { return m_catalog.latestRelease; }
    QString latestSnapshot() const { return m_catalog.latestSnapshot; }
    QString catalogSourceText() const;
    QStringList catalogNotes() const;
    VersionListModel *versionModel() const { return m_model; }
    const Catalog &catalog() const { return m_catalog; }
    QString autoVersion() const { return m_autoVersion; }
    QString selectedVersionId() const { return m_selectedVersionId; }
    QVariantMap selectedVersion() const;
    bool previewLoading() const { return m_previewLoading; }
    bool previewReady() const { return !m_previewLoading && m_preview.loaded; }
    bool previewBlocked() const;
    QString previewError() const;
    QVariantMap preview() const;
    const VersionPreview &currentPreview() const { return m_preview; }
    bool previewGated() const { return m_previewGated; }
    QString previewGateError() const;
    QStringList previewRecovery() const;
    bool allowMetadataSourceSwitch() const { return m_allowMetadataSwitch; }
    bool loadersLoading() const { return m_loadersLoading; }
    QVariantList loaderFamilies() const { return m_loaderFamilies; }
    QString loaderFamily() const;
    QString loaderFamilyName() const;
    QString loaderBuild() const { return m_loaderBuild; }
    QString loaderStatus() const { return m_loaderStatus; }
    QString loaderError() const;
    LoaderSelection loaderSelection() const;
    bool optiFineLoading() const { return m_optiFineLoading; }
    QVariantList optiFineBuilds() const { return m_optiFineBuilds; }
    QString optiFineBuild() const { return m_optiFineBuild; }
    bool optiFineEnabled() const { return !m_optiFineBuild.isEmpty(); }
    QString optiFineStatus() const { return m_optiFineStatus; }
    QString optiFineGuidance() const;
    QString optiFinePackagePath() const { return m_optiFinePackagePath; }
    bool optiFinePackageReady() const { return m_optiFinePackageReady; }
    QString optiFinePackageMessage() const;
    QString optiFinePackageProblem() const;
    QVariantMap optiFineCompatibility() const;
    QString optiFinePageUrl() const;
    OptiFineSelection optiFineSelection() const;
    const OptiFineCatalog &optiFineCatalog() const { return m_optiFineCatalog; }
    QVariantList installGroups() const { return m_installGroups; }
    QVariantMap installSummary() const { return m_installSummary; }
    const InstallGroups &installGroupsData() const { return m_installGroupsData; }
    QVariantMap confirmation() const { return m_confirmation; }
    QString confirmationText() const { return m_confirmationText; }
    bool installReady() const { return m_installReady; }
    QString installBlockedReason() const { return m_installBlockedReason; }
    QString installState() const { return m_installState; }
    bool installing() const { return m_installing; }
    bool cancelling() const { return m_cancelRequested; }
    QString installError() const;
    // 以下状态由已保存的稳定结果按当前语言重算；失败原因/说明/恢复动作/暂停文件里的
    // 稳定键消息在前，外部原始文本原样直通。
    QStringList installRecoveryActions() const;
    QStringList installNotes() const;
    QVariantList pausedFiles() const;
    bool installGated() const { return m_installGated; }
    QVariantMap installResult() const;
    QString installSummaryText() const;
    QString installStatusText() const;
    const InstallResult &lastInstallResult() const { return m_lastResult; }
    QHash<QString, DownloadItemRecovery> recoveries() const { return m_recoveries; }
    QString progressPhase() const;
    QString progressCurrentFile() const;
    QString progressCurrentSource() const { return m_lastProgress.currentSource; }
    int progressFilesTotal() const { return m_lastProgress.total; }
    int progressFilesCompleted() const { return m_lastProgress.completed; }
    qint64 progressBytesTotal() const { return m_lastProgress.totalBytes; }
    qint64 progressBytesCompleted() const { return m_lastProgress.completedBytes; }
    qint64 progressBytesInFlight() const { return m_lastProgress.inFlightBytes; }
    double progressValue() const;
    QString progressText() const;
    QString progressSourceSummary() const;

signals:
    void catalogChanged();
    void selectionChanged();
    void previewChanged();
    void loadersChanged();
    void loaderSelectionChanged();
    void optiFineChanged();
    void installGroupsChanged();
    void confirmationChanged();
    void installAvailabilityChanged();
    void installStateChanged();
    void progressChanged();
    void autoVersionChanged();
    // 安装结束（成功/失败/取消）；ok 仅在成功时为 true。
    void installFinished(bool ok);
    void installSucceeded();
    void installFailed();
    void installCancelled();

private:
    struct VersionEntry {
        CatalogVersion version;
        VersionClassification classification;
    };

    // 清单与版本选择。
    const CatalogVersion *findVersion(const QString &id) const;
    QString autoVersionTarget() const;
    void applyCatalog(const Catalog &catalog);
    void selectVersionInternal(const QString &versionId, bool resetSelections);
    void refreshSelection();
    void clearSelection();
    void resetPreviewState();

    // 预览。
    void requestPreview();
    void applyPreview(const VersionPreview &preview);

    // 加载器。
    void reloadLoaders();
    void applyLoaderCatalogs(const QVector<LoaderCatalog> &catalogs);
    const LoaderCatalog *loaderCatalog(LoaderKind kind) const;
    QString defaultLoaderBuild(LoaderKind kind) const;
    QString loaderFamilyKey() const;
    void rebuildLoaderFamilies();

    // OptiFine。
    void reloadOptiFine(bool resetSelection = true);
    void applyOptiFineCatalog(const OptiFineCatalog &catalog, const QString &error);
    void updateOptiFineState();
    const OptiFineBuild *currentOptiFineBuild() const;
    QVariantList buildOptiFineBuildList() const;
    QString optiFineShortName(const OptiFineBuild &build) const;
    QString optiFineBlockText(const OptiFineCompatibility &compat) const;
    QString compatibilityKey(OptiFineCompatibilityStatus status) const;

    // 安装清单与确认数据。
    void updateInstallGroups();
    void updateConfirmation();
    void updateInstallAvailability();
    InstallGroupInput installGroupInput() const;
    QVariantMap buildConfirmationMap() const;
    QString buildConfirmationText() const;

    // 安装流程。
    InstallRequest buildInstallRequest() const;
    bool startInstall(const InstallRequest &request);
    void onInstallFinished(const InstallResult &result);
    void failInstall(const i18n::Message &reason);
    void applyProgressSnapshot(const DownloadProgress &snapshot, const i18n::Message &phase);
    void startProgressPump(const std::shared_ptr<InstallProgressState> &state, quint64 epoch);
    void stopProgressPump();
    QVariantMap previewToVariantMap() const;
    QVariantMap resultToVariantMap(const InstallResult &result) const;
    QVariantList pausedFilesFor(const InstallResult &result) const;
    QString successSummary(const InstallResult &result) const;
    void updateFinalProgress(const InstallResult &result);
    // 由稳定状态/稳定键消息生成的可展示文本（读取时按当前语言求值）。
    QString buildLoaderStatus() const;
    QString installFailureDetail(const InstallResult &result) const;
    QString resultSourceSummary(const InstallResult &result) const;
    QString resultSourceModeName(const InstallResult &result) const;
    QStringList resultPausedFileNames(const InstallResult &result) const;

    CatalogSetup m_catalogSetup;
    InstallSetup m_installSetup;
    std::function<QString()> m_directoryCheck;
    DownloadOptions m_downloadOptions;
    VersionListModel *m_model = nullptr;
    Catalog m_catalog;
    bool m_catalogLoading = false;
    bool m_catalogLoaded = false;
    i18n::Message m_catalogError;
    bool m_catalogEmpty = false;
    i18n::Message m_catalogSourceText;
    QStringList m_catalogNotes;
    QVector<i18n::Message> m_catalogNoteMessages;
    quint64 m_catalogEpoch = 0;
    QFutureWatcher<Catalog> *m_catalogWatcher = nullptr;

    QString m_autoVersion = QStringLiteral("latestRelease");
    QString m_selectedVersionId;
    CatalogVersion m_selectedVersion;
    QHash<QString, VersionEntry> m_versionLookup;

    VersionPreview m_preview;
    bool m_previewLoading = false;
    i18n::Message m_previewError;
    bool m_previewGated = false;
    i18n::Message m_previewGateError;
    QStringList m_previewRecovery;
    QVector<i18n::Message> m_previewRecoveryMessages;
    bool m_allowMetadataSwitch = false;
    quint64 m_previewEpoch = 0;
    QFutureWatcher<VersionPreview> *m_previewWatcher = nullptr;

    QVector<LoaderCatalog> m_loaderCatalogs;
    bool m_loadersLoading = false;
    QString m_loaderStatus;
    i18n::Message m_loaderStatusOverride;  // loading/not_configured 等单一状态消息
    QVariantList m_loaderFamilies;
    LoaderKind m_loaderKind = LoaderKind::None;
    QString m_loaderBuild;
    quint64 m_loaderEpoch = 0;
    QFutureWatcher<QVector<LoaderCatalog>> *m_loaderWatcher = nullptr;

    OptiFineCatalog m_optiFineCatalog;
    QString m_optiFineCatalogError;
    bool m_optiFineLoading = false;
    QString m_optiFineBuild;
    QString m_optiFinePackagePath;
    bool m_optiFinePackageReady = false;
    qint64 m_optiFinePackageBytes = -1;
    bool m_optiFinePackageCached = false;
    i18n::Message m_optiFinePackageMessage;
    i18n::Message m_optiFinePackageProblem;
    QString m_optiFineStatus;
    QVariantList m_optiFineBuilds;
    OptiFineCompatibility m_optiFineCompat;
    quint64 m_optiFineEpoch = 0;
    QFutureWatcher<OptiFineCatalog> *m_optiFineWatcher = nullptr;

    InstallGroups m_installGroupsData;
    QVariantList m_installGroups;
    QVariantMap m_installSummary;
    QVariantMap m_confirmation;
    QString m_confirmationText;
    bool m_installReady = false;
    QString m_installBlockedReason;

    QString m_installState = QStringLiteral("idle");
    bool m_installing = false;
    bool m_cancelRequested = false;
    // 安装前的阻塞/目录检查失败原因：稳定键消息或外部原始文本；失败详情由结果/稳定状态重算。
    i18n::Message m_failMessage;
    bool m_installGated = false;
    bool m_resultAvailable = false;
    InstallResult m_lastResult;
    InstallRequest m_lastRequest;
    bool m_hasLastRequest = false;
    QHash<QString, DownloadItemRecovery> m_recoveries;
    DownloadCancelPtr m_cancel;
    quint64 m_installEpoch = 0;
    QFutureWatcher<InstallResult> *m_installWatcher = nullptr;

    DownloadProgress m_lastProgress;
    i18n::Message m_progressPhase;
    bool m_progressShown = false;
    std::thread m_progressThread;
    std::atomic<bool> m_progressStop{false};
    std::mutex m_progressMutex;
    std::condition_variable m_progressCv;
};