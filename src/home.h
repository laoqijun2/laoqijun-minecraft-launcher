#pragma once

#include "accounts.h"
#include "auth.h"
#include "credentials.h"
#include "catalog.h"
#include "instances.h"
#include "import.h"
#include "install.h"
#include "launch.h"
#include "moddeps.h"
#include "readiness.h"
#include "windowpolicy.h"
#include <QFutureWatcher>
#include <QWidget>
#include <functional>
#include <memory>

class QComboBox;
class QFrame;
class QLabel;
class QLineEdit;
class QPushButton;
class QTimer;

// 微软登录接缝：界面测试注入可控官方响应、虚构浏览器与本地回调，不联网；
// 真实启动器在 main.cpp 注入 authfetch.cpp 的实现。未配置 clientId 时不会发出请求。
struct MicrosoftAuthSetup {
    MicrosoftAppConfig config;
    AuthHttp http;
    AuthBrowser browser;
    AuthCallbackFactory callback;
    // 真实启动器启用；自动化测试默认关闭，避免读取或写入开发者的真实凭据库。
    bool enableCredentialPersistence = false;
};

class Home : public QWidget {
public:
    Home();
    ~Home() override;

    // 检查接缝：界面测试注入可控延迟的检查结果，真实启动器使用 checkLocalGame()。
    // 检查仍然是启动前的必要条件，注入只用于在测试里控制结果返回的时机。
    using ReadinessCheck = std::function<QFuture<Readiness>(const QString &gamePath,
                                                            const QString &javaPath)>;
    void setReadinessCheck(ReadinessCheck check);

    // 检查结果接缝：测量入口据此记录「首页恢复到可启动」的时点，不在界面里轮询。
    void setReportHandler(std::function<void(const Readiness &)> handler);

    // 取数接缝：界面测试注入录制好的官方响应，真实启动器使用 httpFetch()。
    void setCatalogSetup(const CatalogSetup &setup);

    // 后台版本刷新的启动延迟：首帧绘制后等待该时长的单次刷新，首页不等待它。
    void setVersionRefreshDelay(int milliseconds);

    // 安装接缝：游戏文件与 Java 运行时的来源、目标目录与可复用运行时可注入，
    // 界面测试因此可以在临时目录里完成一次真实安装流程而不联网。
    void setInstallSetup(const InstallSetup &setup);

    // 导入接缝：导入实验版压缩包时按版本描述声明的地址准备缺失文件；测试注入自己的
    // 取数与下载实现，不联网。
    void setImportSetup(const ImportSetup &setup);

    // 窗口意图接缝：应用在执行窗口动作前从这里接收意图；测试用同一入口记录意图序列，
    // 不在测试进程内执行窗口动作或退出。
    void setWindowIntentHandler(std::function<void(WindowIntent)> handler);

    // 微软登录接缝：与首页「登录微软账号」共用同一个应用入口。
    void setMicrosoftAuthSetup(const MicrosoftAuthSetup &setup);
    void setAccountSelectionHandler(std::function<void()> handler);

    // 重新打开首次运行引导的入口（主程序注入；测试可保持为空）。
    void setOnboardingLauncher(std::function<void()> launcher);
    // 引导或外部设置更新后重新载入下载源与凭据状态。
    void reloadExternalSettings();

    // 启动准备接缝：默认在后台线程运行 prepareLaunch()；测试可注入可控延迟或失败，
    // 用来确定性地观察准备期间界面仍可操作、取消/关闭与错误路径。
    void setLaunchPreparation(LaunchPrepare prepare);

    // 模组前置库补齐接缝：界面测试注入可控的 Modrinth 响应与下载，真实启动器
    // 使用官方 Modrinth API 与 CDN。首页「添加模组」与命令行共用 ModDependencyApp。
    void setModDependencySetup(const ModDependencySetup &setup);

private:
    void startMicrosoftSignIn();
    void startMicrosoftDeviceSignIn();
    void beginMicrosoftSignIn(MicrosoftAuthMode mode);
    void updateDeviceCodeUi();
    void showDeviceCode(const QString &code, const QString &verificationUri, int expiresIn);
    void hideDeviceCodePanel();
    void deviceCodeTick();
    void copyDeviceCode();
    void openDeviceVerificationUri();
    void microsoftSignInFinished();
    void restoreMicrosoftAccounts();
    void microsoftRefreshFinished();
    void signOutMicrosoftAccount();
    void saveCredentialSelection();
    QString loadCredentialSelection() const;
    void showMicrosoftFailure(const MicrosoftAuthResult &result);
    void updateIdentityEditing();
    static QString microsoftAccountKey(const QString &uuid);
    void openCatalog();
    void installedVersion(const QString &versionDirectory, const QString &javaExecutable);
    void selectGame();
    void selectJava();
    void restoreLastSelection();
    void applyInstanceSelection(const GameInstance &item);
    void beginCheck(bool automatic);
    void startRestoreCheck();
    void refreshVersions();
    void versionRefreshFinished();
    void noteSelectionChange();
    void resetReport();
    void startCheck();
    void showReport();
    void showIssues();
    void setBusy(bool busy);
    void setBadge(const QString &text, bool needsAttention);
    QString elideLine(const QString &text) const;
    void launchGame();
    void launchPreparationFinished();
    void cancelPendingLaunch();
    void refreshLaunchAvailability();
    void showPhase(LaunchPhase phase, const QString &detail);
    void createInstance();
    void importInstance();
    void addModsToInstance();
    void chooseInstance(int index);
    void deleteSelectedInstance();
    QString instanceName() const;
    void populateInstances();
    void populateSourceModes();
    void chooseSourceMode(int index);
    DownloadSourcePolicy sourcePolicy() const;
    void refreshInstanceJava();
    void assignSelectedInstanceJava();
    void followCheckedJava();
    bool blockLaunchForInstanceJava(const GameInstance &chosen);
    void showJavaProblem(const GameInstance &chosen, const QString &message,
                         const JavaRequirement &requirement, bool blocked);
    QVector<JavaRuntime> compatibleJavaChoices(const GameInstance &chosen,
                                               const JavaRequirement &requirement) const;
    QString managedJavaRoot() const;
    bool ensureInstance();
    void selectInstanceForVersion(const QString &versionDirectory);
    void savePlayer();
    void chooseAccount(int index);
    void populateAccounts(const QString &uuid);
    void chooseWindowPreference(int index);
    void handleWindowIntent(WindowIntent intent);
    void copyDiagnostics();
    QString runningHint() const;
    QString diagnosticsText() const;

protected:
    void showEvent(QShowEvent *event) override;

private:
    QLabel *badge;
    QLabel *title;
    QLabel *description;
    QLabel *hint;
    QLineEdit *game;
    QLineEdit *java;
    QComboBox *account;
    QComboBox *windowPreference;
    QComboBox *sourceMode;
    QPushButton *browseGame;
    QPushButton *browseJava;
    QPushButton *browseCatalog;
    QPushButton *installGame;
    QPushButton *check;
    QPushButton *details;
    QPushButton *copyReport;
    QPushButton *launch;
    QLineEdit *player;
    QPushButton *saveAccount;
    QPushButton *microsoftSignIn;
    QPushButton *microsoftDeviceSignIn;
    QPushButton *signOutMicrosoft;
    QFrame *deviceCodePanel;
    QLabel *deviceCodeValue;
    QLabel *deviceCodeCountdown;
    QPushButton *copyDeviceCodeButton;
    QPushButton *openDeviceUriButton;
    QTimer *deviceCodeTimer;
    QPushButton *rerunOnboarding;
    QComboBox *instance;
    QPushButton *newInstance;
    QPushButton *importInstanceButton;
    QPushButton *addModsButton;
    QPushButton *deleteInstance;
    QLabel *instanceJava;
    QPushButton *followCheck;
    QPushButton *assignJava;
    QFutureWatcher<Readiness> watcher;
    QFutureWatcher<Catalog> versionWatcher;
    QFutureWatcher<MicrosoftAuthResult> microsoftWatcher;
    QFutureWatcher<MicrosoftAuthResult> refreshWatcher;
    QFutureWatcher<LaunchPreparation> launchWatcher;
    ReadinessCheck readinessCheck;
    LaunchPrepare launchPrepare;
    std::function<void(const Readiness &)> reportHandler;
    GameLauncher launcher;
    CatalogSetup catalogSetup;
    InstallSetup installSetup;
    ModDependencySetup modSetup;
    ImportSetup importSetup;
    MicrosoftAuthSetup microsoftSetup;
    // 登录在后台线程执行；用共享所有权让后台任务在窗口关闭后自行收尾，
    // 窗口析构不必等待它（避免与界面线程互相等待）。
    std::shared_ptr<MicrosoftAuth> microsoftAuth;
    MicrosoftIdentity microsoftIdentity;
    CredentialStore credentialStore;
    QVector<StoredMicrosoftAccount> microsoftAccounts;
    QString selectedMicrosoftKey;
    std::function<void()> accountSelectionHandler;
    AccountStore accounts;
    InstanceStore instances;
    WindowSettings windowSettings;
    WindowPolicy windowPolicy;
    SourcePreferenceStore sourceSettings;
    std::function<void(WindowIntent)> windowIntentHandler;
    std::function<void()> onboardingLauncher;
    Readiness report;
    QString lastCheckedJava;  // 最近一次检查通过的 Java，用于给出兼容选择
    QString importNotice;
    QStringList issues;
    QStringList failureReport;
    bool pendingInstanceAfterInstall = false;
    // 安装窗口交回的 OptiFine 模组放置信息（Forge 组合）；建立/选中实例后放入其 mods/。
    QVector<ModFilePlacement> pendingModPlacements;
    QString pendingModVersionDirectory;
    bool restorePending = false;
    bool automaticCheck = false;
    bool versionRefreshScheduled = false;
    int versionRefreshDelay = 1200;
    QString idleHint;
    quint64 selectionEpoch = 0;
    quint64 checkEpoch = 0;
    quint64 launchEpoch = 0;
    quint64 launchRequestEpoch = 0;
    QString installSummary;
    LaunchCancelToken launchCancel;
    bool launchPreparing = false;
    // 析构期间不再允许任何迟到的完成回调进入界面或创建新进程。
    bool shuttingDown = false;
    bool microsoftPending = false;
    bool microsoftChosen = false;
    // 静默刷新失败：保留所选微软账号并标记为需重新登录，绝不自动改用离线身份。
    bool microsoftNeedsRelogin = false;
    // 玩家在后台登录结束前点了「取消登录」：即使结果已成功也不切换身份。
    bool microsoftCancelRequested = false;
    QString microsoftCancelReason;
    // 设备码登录时玩家需要看到的代码；等待期间不被阶段提示覆盖。
    QString microsoftDeviceHint;
    QString microsoftDeviceCode;
    QString microsoftDeviceUri;
    int microsoftDeviceRemaining = 0;
};
