#pragma once

#include "catalog.h"
#include "checksettings.h"
#include "componentstate.h"
#include "instances.h"
#include "java.h"
#include "launch.h"
#include "launchidentity.h"
#include "readiness.h"
#include "windowpolicy.h"

#include <QAbstractListModel>
#include <QFutureWatcher>
#include <QHash>
#include <QObject>
#include <QStringList>
#include <QVariantList>
#include <QVector>
#include <functional>
#include <memory>

class GameLauncher;
class QFileSystemWatcher;
class QThreadPool;

// 首页实例与启动控制器的构造选项：全部可选，测试用显式路径隔离数据。
// instancesFile/instancesRoot 为空时使用应用数据目录；windowSettingsFile 为空时使用默认 window.json；
// readOnboardingJava 为 true 时初始 Java 路径沿用 setup.json 的引导选择（没有则系统 java）。
struct InstancesControllerOptions {
    QString instancesFile;
    QString instancesRoot;
    QString windowSettingsFile;
    QString javaPath;
    QString javaRoot;
    bool readOnboardingJava = true;
    bool autoCheckOnRestore = true;
};

// 实例列表模型的一行：只含展示所需的派生值，由 InstancesController 统一计算。
// readyState 取值：ready（就绪）/ problem（需处理）/ checking（检查中）/ unchecked（待检查）。
struct InstanceView {
    GameInstance instance;
    QString loaderText;
    QString javaText;
    QString javaTip;
    QString readyState;
    QString readyText;
    int problemCount = 0;
    bool selected = false;
};

// 实例列表（C++ 模型）：供 QML 的 ListView / ComboBox 直接使用。
// 角色名：instanceId、name、gameVersion、loaderText、javaText、javaTip、readyState、readyText、
// problemCount、selected、directory、versionDirectory、hasJavaChoice、groupName、instanceIcon。
class InstancesModel : public QAbstractListModel {
    Q_OBJECT

public:
    enum Role {
        IdRole = Qt::UserRole + 1,
        NameRole,
        GameVersionRole,
        LoaderTextRole,
        JavaTextRole,
        JavaTipRole,
        ReadyStateRole,
        ReadyTextRole,
        ProblemCountRole,
        SelectedRole,
        DirectoryRole,
        VersionDirectoryRole,
        HasJavaChoiceRole,
        GroupNameRole,
        InstanceIconRole,
    };
    explicit InstancesModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    void setRows(const QList<InstanceView> &rows);
    const QList<InstanceView> &rows() const { return m_rows; }

private:
    QList<InstanceView> m_rows;
};

// 首页「实例与启动」控制器：从经典 Home 提取实例列表、就绪检查、启动准备与阶段、
// 窗口策略意图、身份、Java 指派、新建/删除、诊断与版本提示。不依赖任何控件；
// QML 只绑定属性并调用 Q_INVOKABLE。检查/启动准备/版本刷新都在后台线程执行，
// 切换路径、实例或身份后的过期结果会被丢弃。
class InstancesController : public QObject {
    Q_OBJECT

    // ---- 实例列表与当前实例 ----
    Q_PROPERTY(InstancesModel *model READ model CONSTANT)
    Q_PROPERTY(int instanceCount READ instanceCount NOTIFY instancesChanged)
    Q_PROPERTY(bool hasInstances READ hasInstances NOTIFY instancesChanged)
    Q_PROPERTY(int currentInstanceIndex READ currentInstanceIndex NOTIFY currentInstanceChanged)
    Q_PROPERTY(QString currentInstanceId READ currentInstanceId NOTIFY currentInstanceChanged)
    Q_PROPERTY(QString currentInstanceName READ currentInstanceName NOTIFY currentInstanceChanged)
    Q_PROPERTY(QString currentInstanceGameVersion READ currentInstanceGameVersion NOTIFY currentInstanceChanged)
    Q_PROPERTY(QString currentInstanceLoaderText READ currentInstanceLoaderText NOTIFY currentInstanceChanged)
    Q_PROPERTY(QString currentInstanceDirectory READ currentInstanceDirectory NOTIFY currentInstanceChanged)
    Q_PROPERTY(QString currentInstanceVersionDirectory READ currentInstanceVersionDirectory NOTIFY currentInstanceChanged)
    Q_PROPERTY(QString currentInstanceJavaText READ currentInstanceJavaText NOTIFY currentInstanceChanged)
    Q_PROPERTY(QString currentInstanceJavaTip READ currentInstanceJavaTip NOTIFY currentInstanceChanged)
    Q_PROPERTY(bool currentInstanceHasJavaChoice READ currentInstanceHasJavaChoice NOTIFY currentInstanceChanged)
    Q_PROPERTY(bool canAssignJava READ canAssignJava NOTIFY currentInstanceChanged)
    Q_PROPERTY(bool canFollowJava READ canFollowJava NOTIFY currentInstanceChanged)
    Q_PROPERTY(QVariantList compatibleJavaChoices READ compatibleJavaChoices NOTIFY currentInstanceChanged)

    // ---- 游戏目录与 Java ----
    Q_PROPERTY(QString gamePath READ gamePath WRITE setGamePath NOTIFY gamePathChanged)
    Q_PROPERTY(QString javaPath READ javaPath WRITE setJavaPath NOTIFY javaPathChanged)
    Q_PROPERTY(QString effectiveJavaPath READ effectiveJavaPath NOTIFY javaPathChanged)

    // ---- 就绪检查 ----
    Q_PROPERTY(bool checking READ checking NOTIFY checkChanged)
    Q_PROPERTY(bool checkLocked READ checkLocked NOTIFY checkChanged)
    Q_PROPERTY(bool ready READ ready NOTIFY reportChanged)
    Q_PROPERTY(QString badgeText READ badgeText NOTIFY statusChanged)
    Q_PROPERTY(int badgeLevel READ badgeLevel NOTIFY statusChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusChanged)
    Q_PROPERTY(QString reportSummary READ reportSummary NOTIFY reportChanged)
    Q_PROPERTY(QStringList issues READ issues NOTIFY reportChanged)
    Q_PROPERTY(bool hasIssues READ hasIssues NOTIFY reportChanged)
    Q_PROPERTY(QString reportVersion READ reportVersion NOTIFY reportChanged)
    Q_PROPERTY(QString reportLoaderName READ reportLoaderName NOTIFY reportChanged)
    Q_PROPERTY(QString reportLoaderVersion READ reportLoaderVersion NOTIFY reportChanged)
    Q_PROPERTY(QString reportLoaderText READ reportLoaderText NOTIFY reportChanged)
    Q_PROPERTY(QString reportJava READ reportJava NOTIFY reportChanged)
    Q_PROPERTY(QString reportArchitecture READ reportArchitecture NOTIFY reportChanged)
    Q_PROPERTY(QString reportJavaText READ reportJavaText NOTIFY reportChanged)
    Q_PROPERTY(QStringList reportNotes READ reportNotes NOTIFY reportChanged)
    Q_PROPERTY(QStringList versionChoices READ versionChoices NOTIFY reportChanged)
    Q_PROPERTY(QString diagnosticsText READ diagnosticsText NOTIFY diagnosticsChanged)
    Q_PROPERTY(QString diagnosticsCopyStatus READ diagnosticsCopyStatus NOTIFY diagnosticsChanged)

    // ---- 启动 ----
    Q_PROPERTY(QString launchState READ launchState NOTIFY launchChanged)
    Q_PROPERTY(QString launchPhaseText READ launchPhaseText NOTIFY launchChanged)
    Q_PROPERTY(QString launchDetail READ launchDetail NOTIFY launchChanged)
    Q_PROPERTY(QString launchFailureReason READ launchFailureReason NOTIFY launchChanged)
    Q_PROPERTY(QString launchSuggestion READ launchSuggestion NOTIFY launchChanged)
    Q_PROPERTY(QString launchLogExcerpt READ launchLogExcerpt NOTIFY launchChanged)
    Q_PROPERTY(bool running READ running NOTIFY launchChanged)
    // 当前正在启动准备或运行的实例 id；一次至多一个，空闲时为空。
    Q_PROPERTY(QString runningInstanceId READ runningInstanceId NOTIFY launchChanged)
    Q_PROPERTY(bool canLaunch READ canLaunch NOTIFY launchAvailabilityChanged)
    Q_PROPERTY(bool canCheck READ canCheck NOTIFY launchAvailabilityChanged)
    Q_PROPERTY(int launchCount READ launchCount NOTIFY launchChanged)

    // ---- 身份 ----
    Q_PROPERTY(QString identitySummary READ identitySummary NOTIFY identityChanged)
    Q_PROPERTY(bool identityOnline READ identityOnline NOTIFY identityChanged)
    Q_PROPERTY(QString identityName READ identityName NOTIFY identityChanged)

    // ---- 窗口策略偏好（只读提示；设置页写入 window.json 后调用 reloadWindowPreference） ----
    Q_PROPERTY(int windowPreference READ windowPreference NOTIFY windowPreferenceChanged)
    Q_PROPERTY(QString windowPreferenceText READ windowPreferenceText NOTIFY windowPreferenceChanged)
    Q_PROPERTY(QString windowPreferenceHint READ windowPreferenceHint NOTIFY windowPreferenceChanged)

    // ---- 版本清单提示（可选） ----
    Q_PROPERTY(QString latestRelease READ latestRelease NOTIFY versionsChanged)
    Q_PROPERTY(QString latestSnapshot READ latestSnapshot NOTIFY versionsChanged)
    Q_PROPERTY(bool versionsRefreshing READ versionsRefreshing NOTIFY versionsChanged)
    Q_PROPERTY(QString versionsError READ versionsError NOTIFY versionsChanged)

    Q_PROPERTY(QString actionError READ actionError NOTIFY actionErrorChanged)

public:
    explicit InstancesController(const InstancesControllerOptions &options = {},
                                 QObject *parent = nullptr);
    ~InstancesController() override;

    // ---- 接缝（测试与主程序注入；保持与经典 Home 相同的语义） ----
    using ReadinessCheck = std::function<QFuture<Readiness>(const QString &gamePath,
                                                            const QString &javaPath)>;
    using CancelableRegistrar = std::function<QString(const QString &kind, const QString &label,
                                                      std::function<void()> cancel)>;
    using CancelableRemover = std::function<void(const QString &id)>;
    using OptionsReadinessCheck = std::function<QFuture<Readiness>(
        const QString &gamePath, const QString &javaPath, const ReadinessOptions &options)>;
    void setReadinessCheck(ReadinessCheck check);
    void setOptionsReadinessCheck(OptionsReadinessCheck check);
    void setReportHandler(std::function<void(const Readiness &)> handler);
    void setLaunchPreparation(LaunchPrepare prepare);
    void setIdentityProvider(std::function<LaunchIdentity()> provider);
    void setWindowIntentHandler(std::function<void(WindowIntent)> handler);
    void setClipboardHandler(std::function<void(const QString &text)> handler);
    void setOpenFolderHandler(std::function<bool(const QString &directory)> handler);
    void setCatalogSetup(const CatalogSetup &setup);
    void setCancelableRegistry(CancelableRegistrar registrar, CancelableRemover remover);
    void setAutoCheckOnRestore(bool enabled) { m_autoCheckOnRestore = enabled; }
    void setJavaRoot(const QString &javaRoot) { m_javaRoot = javaRoot; }
    // 组件、安装或目录切换等占用实例的任务检查：返回 true 时该实例暂不能启动或删除。
    // 由集成层（main.cpp）注入；不注入时视为没有占用。
    void setComponentBusyCheck(std::function<bool(const QString &)> check);

    // ---- 属性读取 ----
    InstancesModel *model() { return &m_model; }
    int instanceCount() const { return m_store.instances().size(); }
    bool hasInstances() const { return !m_store.instances().isEmpty(); }
    int currentInstanceIndex() const;
    QString currentInstanceId() const;
    QString currentInstanceName() const;
    QString currentInstanceGameVersion() const;
    QString currentInstanceLoaderText() const;
    QString currentInstanceDirectory() const;
    QString currentInstanceVersionDirectory() const;
    QString currentInstanceJavaText() const { return m_currentJavaText; }
    QString currentInstanceJavaTip() const { return m_currentJavaTip; }
    bool currentInstanceHasJavaChoice() const { return m_currentHasJavaChoice; }
    bool canAssignJava() const { return m_canAssignJava; }
    bool canFollowJava() const { return m_canFollowJava; }
    QVariantList compatibleJavaChoices() const { return m_javaChoices; }

    QString gamePath() const { return m_gamePath; }
    QString javaPath() const { return m_javaPath; }
    QString effectiveJavaPath() const;
    // 导入等入口使用的 Java：检查通过时用核对过的可执行文件，否则用当前 Java 字段解析结果。
    QString effectiveJavaExecutable() const;

    bool checking() const { return m_checking; }
    bool checkLocked() const { return m_checking && !m_automaticCheck; }
    bool ready() const
    {
        if (m_checking) return false;
        if (m_report.version.size() == 0 || m_report.versionDirectory.size() == 0
            || m_report.issues.size() > 0)
            return false;
        // 报告必须仍适用于当前实例/路径：切换实例、同版多实例的不同 Java/开关或全局开关变化后失效。
        return reportFresh();
    }
    QString badgeText() const { return m_badgeText; }
    int badgeLevel() const { return m_badgeLevel; }
    QString statusText() const { return m_statusText; }
    QString reportSummary() const;
    QStringList issues() const { return m_issues; }
    bool hasIssues() const { return !m_issues.isEmpty(); }
    QString reportVersion() const { return m_report.version; }
    QString reportLoaderName() const { return m_report.loaderName; }
    QString reportLoaderVersion() const { return m_report.loaderVersion; }
    QString reportLoaderText() const;
    QString reportJava() const { return m_report.javaVersion; }
    QString reportArchitecture() const { return m_report.javaArchitecture; }
    QString reportJavaText() const;
    QStringList reportNotes() const { return m_report.notes; }
    QStringList versionChoices() const { return m_versionChoices; }
    QString diagnosticsText() const;
    QString diagnosticsCopyStatus() const { return m_diagnosticsCopyStatus; }

    QString launchState() const { return m_launchState; }
    QString launchPhaseText() const { return m_launchPhaseText; }
    QString launchDetail() const { return m_launchDetail; }
    QString launchFailureReason() const { return m_launchFailureReason; }
    QString launchSuggestion() const { return m_launchSuggestion; }
    QString launchLogExcerpt() const { return m_launchLogExcerpt; }
    bool running() const;
    QString runningInstanceId() const { return m_runningInstanceId; }
    bool canLaunch() const;
    bool canCheck() const;
    int launchCount() const { return m_launchCount; }

    QString identitySummary() const;
    bool identityOnline() const { return m_identity.online; }
    QString identityName() const { return m_identity.username; }

    int windowPreference() const;
    QString windowPreferenceText() const;
    QString windowPreferenceHint() const;
    QString latestRelease() const { return m_latestRelease; }
    QString latestSnapshot() const { return m_latestSnapshot; }
    bool versionsRefreshing() const { return m_versionsRefreshing; }
    QString versionsError() const { return m_versionsError; }
    QString actionError() const { return m_actionError; }

    // 退出协作：游戏是否在运行；把运行中的游戏交给系统继续运行（AppController 关闭/退出时调用）。
    bool gameRunning() const;
    void detachGame();
    // 取消自有后台工作并在 waitMs 内有界等待；返回自有任务池与检查是否全部结束。
    bool cancelBackgroundWorkAndWait(int waitMs = 1500);

public slots:
    // 重新载入实例、窗口偏好与身份；首次调用会恢复上次选择并在首帧后自动检查。
    Q_INVOKABLE void refresh();
    // 后台读取版本清单，更新最新正式版/最新快照提示（未注入 CatalogFetch 时为空操作）。
    Q_INVOKABLE void refreshVersions();
    // 检查当前游戏目录与 Java；检查中再次调用等同取消检查（与经典 Home 按钮语义一致）。
    Q_INVOKABLE void startCheck();
    Q_INVOKABLE void check() { startCheck(); }
    Q_INVOKABLE void cancelCheck();
    Q_INVOKABLE void chooseVersion(const QString &versionDirectory);
    Q_INVOKABLE void setGamePath(const QString &path);
    Q_INVOKABLE void setJavaPath(const QString &path);
    Q_INVOKABLE bool selectInstance(const QString &id);
    Q_INVOKABLE bool createInstance(const QString &name = QString());
    Q_INVOKABLE bool deleteInstance(const QString &id);
    Q_INVOKABLE bool assignJava(const QString &path = QString());
    Q_INVOKABLE bool followCheckedJava();
    Q_INVOKABLE bool openInstanceFolder(const QString &id = QString());
    Q_INVOKABLE bool launch();
    Q_INVOKABLE void cancelLaunch();
    Q_INVOKABLE bool copyDiagnosticsToClipboard();
    Q_INVOKABLE void reloadWindowPreference();
    Q_INVOKABLE void refreshIdentity();
    Q_INVOKABLE QString instanceIdAt(int row) const;
    Q_INVOKABLE QString versionChoiceAt(int row) const;
    // 实例管理窗口接口：读取完整详情、局部更新（名称/分组/图标/备注/Java 指定/检查开关）。
    Q_INVOKABLE QVariantMap instanceDetails(const QString &id) const;
    Q_INVOKABLE bool updateInstance(const QString &id, const QVariantMap &values);
    // 按 id 直接启动：不依赖首页手动检查，启动时按有效检查设置核对后再准备启动。
    Q_INVOKABLE bool launchInstance(const QString &id);
    // 实例版本组件变更后原位刷新：重新读取索引，保持当前已选实例与选择状态，
    // 不切换选择。当前实例的版本目录/Java 变化使旧检查报告失效时清除它；
    // 正在准备启动的实例若组件变化，准备结果在完成时复核并被取消。
    Q_INVOKABLE void componentsChanged(const QString &id);
    // 停止正在启动准备或运行的实例；id 必须与 runningInstanceId 一致。
    Q_INVOKABLE bool stopInstance(const QString &id);
    // 重新读取全局检查开关，并让失效的检查报告/启动准备立即作废（切换后立即生效）。
    Q_INVOKABLE void revalidateCheckSettings();
    void reloadGameDirectory();
    void onVersionInstalled(const QString &versionDirectory, const QString &javaExecutable);
    // 导入完成后选择新实例并检查其版本路径。
    Q_INVOKABLE void onInstanceImported(const QString &instanceId);

signals:
    void instancesChanged();
    void currentInstanceChanged();
    void gamePathChanged();
    void javaPathChanged();
    void checkChanged();
    void reportChanged();
    void statusChanged();
    void diagnosticsChanged();
    void launchChanged();
    void launchAvailabilityChanged();
    void identityChanged();
    void windowPreferenceChanged();
    void versionsChanged();
    void actionErrorChanged();
    // 启动阶段事件（供测试/集成观察）：phase 为 LaunchPhase 的字符串形式与原始阶段枚举序号。
    void launchPhaseObserved(int phase, const QString &detail);
    void gameEnded();

private:
    void noteSelectionChange(const QString &launchCancelReason = QString());
    void resetReport();
    void beginCheck(bool automatic);
    void showReport();
    void launchPreparationFinished();
    void showPhase(LaunchPhase phase, const QString &detail);
    void versionRefreshFinished();
    bool ensureInstance(QString *error);
    bool componentBusyFor(const QString &id) const;
    bool blockLaunchForInstanceJava(const GameInstance &chosen, const EffectiveChecks &checks);
    bool resolveIdentity(LaunchIdentity *identity, QString *playerName);
    // 有效检查开关与启动用 Java（指定 > 上次使用的可用运行时 > 当前 Java 字段/自动检测）。
    EffectiveChecks effectiveChecksFor(const GameInstance &item) const;
    EffectiveChecks globalChecksEffective() const;
    QString launchJavaFor(const GameInstance &item) const;
    // 检查报告是否仍适用于该实例/当前无实例上下文：版本、有效开关与 Java 都要一致。
    bool reportMatchesInstance(const GameInstance &item) const;
    bool reportMatchesUnbound() const;
    bool reportFresh() const;
    bool launchTargetIsCurrent(const GameInstance &item) const;
    void reloadGlobalChecks();
    void watchChecksFile();
    // 按当前报告与实例/全局设置核对，失效时清理报告（不发起新检查）。
    void invalidateStaleReport();
    void selectInstanceForVersion(const QString &versionDirectory);
    void applyInstanceSelection(const GameInstance &item);
    void refreshInstanceJava(bool clearChoices = true);
    void refreshModel();
    void publishInstances();
    QList<InstanceView> buildRows() const;
    void setStatus(const QString &text);
    void setBadge(const QString &text, int level);
    void setActionError(const QString &text);
    void failAction(const QString &message);
    void failLaunchBeforeStart(const QString &title, const QString &reason, const QString &suggestion,
                               const QStringList &report, const QString &badge = QStringLiteral("启动失败"),
                               int badgeLevel = 3, bool affectsSelection = true);
    void cancelPendingLaunch(const QString &reason);
    void restoreBadge();
    QString instanceNameForReport() const;
    QString managedJavaRoot() const;
    QVariantList choiceList(const QVector<JavaRuntime> &choices) const;
    QVector<JavaRuntime> compatibleChoicesFor(const GameInstance &chosen,
                                              const JavaRequirement &requirement) const;
    void registerTask(const QString &slot, const QString &kind, const QString &label,
                      std::function<void()> cancel);
    void unregisterTask(const QString &slot);
    void setStatusAndBadge(const QString &badge, int level, const QString &status);

    InstancesModel m_model;
    InstanceStore m_store;
    WindowSettings m_windowSettings;
    WindowPolicy m_windowPolicy;
    std::unique_ptr<GameLauncher> m_launcher;
    QThreadPool *m_pool = nullptr;
    QFutureWatcher<Readiness> m_watcher;
    QFutureWatcher<LaunchPreparation> m_launchWatcher;
    QFutureWatcher<Catalog> m_versionWatcher;

    ReadinessCheck m_readinessCheck;
    OptionsReadinessCheck m_optionsReadinessCheck;
    LaunchPrepare m_launchPrepare;
    std::function<void(const Readiness &)> m_reportHandler;
    std::function<LaunchIdentity()> m_identityProvider;
    std::function<void(WindowIntent)> m_windowIntentHandler;
    std::function<void(const QString &)> m_clipboardHandler;
    std::function<bool(const QString &)> m_openFolderHandler;
    std::function<bool(const QString &)> m_componentBusyCheck;
    CancelableRegistrar m_cancelableRegistrar;
    CancelableRemover m_cancelableRemover;
    QHash<QString, QString> m_taskIds;
    CatalogSetup m_catalogSetup;

    Readiness m_report;
    // 报告对应的有效检查开关与 Java；切换设置或实例 Java 后报告立即失效。
    EffectiveChecks m_reportOptions;
    QString m_reportJavaPath;
    QStringList m_issues;
    QStringList m_failureReport;
    QStringList m_versionChoices;
    QStringList m_reportNotes;
    QString m_gamePath;
    QString m_javaPath;
    QString m_onboardingJavaPath;
    QString m_javaRoot;
    QString m_windowSettingsPath;
    QString m_badgeText = QStringLiteral("等待检查");
    int m_badgeLevel = 0;
    QString m_statusText = QStringLiteral("检查不会修改文件，也不会启动游戏。");
    QString m_diagnosticsCopyStatus;
    QString m_actionError;
    QString m_lastCheckedJava;
    QString m_currentJavaText;
    QString m_currentJavaTip;
    QVariantList m_javaChoices;
    bool m_currentHasJavaChoice = false;
    bool m_canAssignJava = false;
    bool m_canFollowJava = false;

    bool m_checking = false;
    bool m_automaticCheck = false;
    bool m_checkCancelled = false;
    bool m_restorePending = false;
    bool m_autoCheckOnRestore = true;
    int m_selectionEpoch = 0;
    int m_checkEpoch = 0;
    EffectiveChecks m_checkOptions;
    QString m_checkInstanceId;
    QString m_checkJavaPath;
    QString m_checkVersionDirectory;
    GlobalCheckSettings m_globalChecks;
    QFileSystemWatcher *m_checksWatcher = nullptr;

    bool m_launchPreparing = false;
    int m_launchEpoch = 0;
    int m_launchRequestEpoch = 0;
    std::shared_ptr<LaunchCancellation> m_launchCancel;
    QString m_launchState = QStringLiteral("idle");
    QString m_launchPhaseText;
    QString m_launchDetail;
    QString m_launchFailureReason;
    QString m_launchSuggestion;
    QString m_launchLogExcerpt;
    bool m_launchSuppressed = false;
    int m_launchCount = 0;
    bool m_destroying = false;
    // 本次启动准备的目标实例与上下文（旧 launch() 与 launchInstance() 共用同一套准备/进程状态）。
    QString m_launchTargetId;
    QString m_launchCheckDirectory;
    QString m_launchCheckVersionDirectory;
    EffectiveChecks m_launchCheckOptions;
    QString m_launchCheckJava;
    std::shared_ptr<Readiness> m_launchCheck;
    bool m_launchDirect = false;
    bool m_launchAffectsSelection = true;
    // 正在启动准备或运行的实例 id（runningInstanceId 属性）；一次至多一个。
    QString m_runningInstanceId;
    // 本次启动准备开始时固定的版本组件方案；准备完成时与索引中的最新方案比对，
    // 组件在准备期间变化则不得沿用旧方案启动。
    components::Plan m_launchPlan;

    LaunchIdentity m_identity;
    QString m_latestRelease;
    QString m_latestSnapshot;
    bool m_versionsRefreshing = false;
    QString m_versionsError;
};
