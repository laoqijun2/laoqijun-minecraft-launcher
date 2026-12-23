#pragma once

#include "accounts.h"
#include "catalog.h"
#include "instances.h"
#include "install.h"
#include "launch.h"
#include "readiness.h"
#include "windowpolicy.h"

#include <QFutureWatcher>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QVariantMap>
#include <functional>
#include <memory>

// Qt Quick 候选界面与 Qt Widgets 首页共用的应用接口：
// AccountStore / InstanceStore / WindowSettings / WindowPolicy / checkLocalGame /
// GameLauncher / loadCatalog / previewVersion / installVersion 全部来自 src/，
// 这里只做界面状态收集与动作转发，不重复安装、账号、实例或启动规则。
//
// 这是工单 30 用于实测对比的最小等价候选，不替代维护中的完整 Qt Widgets 界面：
// 覆盖首页恢复与检查、启动、窗口行为、版本列表滚动、实例切换与安装进度。
class QuickBridge : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantMap state READ state NOTIFY stateChanged)
    Q_PROPERTY(QVariantList versions READ versions NOTIFY versionsChanged)
    Q_PROPERTY(QVariantList accounts READ accounts NOTIFY accountsChanged)
    Q_PROPERTY(QVariantList instances READ instances NOTIFY instancesChanged)

public:
    explicit QuickBridge(QObject *parent = nullptr);
    ~QuickBridge() override;

    QVariantMap state() const { return cachedState; }
    QVariantList versions() const { return versionList; }
    QVariantList accounts() const { return accountList; }
    QVariantList instances() const { return instanceList; }

    // 与 src/main.cpp 相同的接缝注入：测试/基准可注入本地夹具，真实启动器注入 httpFetch。
    void setCatalogSetup(const CatalogSetup &setup);
    void setInstallSetup(const InstallSetup &setup);
    void setWindowIntentHandler(std::function<void(WindowIntent)> handler);
    void setReportHandler(std::function<void(const Readiness &)> handler);
    void setVersionRefreshDelay(int milliseconds);
    void beginBackgroundRefresh();

    Q_INVOKABLE void registerCatalogWindow(QObject *window);

    Q_INVOKABLE void startCheck();
    Q_INVOKABLE void launchOrStop();
    Q_INVOKABLE void selectInstance(int index);
    Q_INVOKABLE void selectAccount(int index);
    Q_INVOKABLE void savePlayer(const QString &name);
    Q_INVOKABLE void setPlayerName(const QString &name);
    Q_INVOKABLE void setWindowPreference(int index);
    Q_INVOKABLE void setGamePath(const QString &path);
    Q_INVOKABLE void setJavaPath(const QString &path);

    Q_INVOKABLE void openCatalog();
    Q_INVOKABLE void closeCatalog();
    Q_INVOKABLE void selectVersion(int index);
    Q_INVOKABLE void requestInstall();
    Q_INVOKABLE void confirmInstall();
    Q_INVOKABLE void cancelInstall();

    // 基准观察口：界面状态与目标位置由 bench 驱动程序读取，不参与产品逻辑。
    QVariantMap benchState() const;
    QObject *catalogWindow() const { return catalogWindowObject.data(); }

signals:
    void stateChanged();
    void versionsChanged();
    void accountsChanged();
    void instancesChanged();

private:
    void rebuild();
    void updateLists();
    void resetReport();
    void restoreLastSelection();
    void applyInstanceSelection(const GameInstance &item);
    void noteSelectionChange();
    void beginCheck(bool automatic);
    void checkFinished();
    void refreshVersions();
    void versionRefreshFinished();
    void handleWindowIntent(WindowIntent intent);
    void launchFailed(const QString &detail);
    void showPhase(LaunchPhase phase, const QString &detail);
    bool ensureInstance();
    QString selectedInstanceId() const;
    QString runningHint() const;
    void catalogFinished();
    void previewFinished();
    void installFinished();
    void pollInstallProgress();
    QString progressText() const;
    QString confirmationText() const;
    static QString recoverySuggestion(const QString &reason);
    static QString sizeText(qint64 bytes);
    static QString typeLabel(const QString &type, const QString &id);

    AccountStore accountStore;
    InstanceStore instanceStore;
    WindowSettings windowSettings;
    WindowPolicy windowPolicy;
    GameLauncher launcher;
    QFutureWatcher<Readiness> watcher;
    QFutureWatcher<Catalog> catalogWatcher;
    QFutureWatcher<Catalog> refreshWatcher;
    QFutureWatcher<VersionPreview> previewWatcher;
    QFutureWatcher<InstallResult> installWatcher;
    QTimer installTimer;
    QPointer<QObject> catalogWindowObject;

    CatalogSetup catalogSetup;
    InstallSetup installSetup;
    std::function<void(const Readiness &)> reportHandler;
    std::function<void(WindowIntent)> windowIntentHandler;

    Readiness report;
    Catalog catalog;
    VersionPreview preview;
    std::shared_ptr<InstallProgressState> installProgress;
    InstallResult installResult;

    QString badge;
    QString title;
    QString description;
    QString hint;
    QString idleHint;
    QString checkText;
    QString gamePath;
    QString javaPath;
    QString playerName;
    QString lastCheckedJava;
    QString importNotice;
    QString catalogStatus;
    QString selectedVersionId;
    QString installStatus;
    QString installButtonText;
    QString installSummary;
    QStringList issues;
    QStringList failureReport;

    int accountIndex = -1;
    int instanceIndex = -1;
    int windowPreference = 0;
    int versionRefreshDelay = 1200;
    bool restorePending = false;
    bool automaticCheck = false;
    bool manualChecking = false;
    bool versionRefreshScheduled = false;
    bool ready = false;
    bool launchEnabled = false;
    bool catalogOpen = false;
    bool previewLoaded = false;
    bool confirming = false;
    bool installing = false;
    bool pendingInstanceAfterInstall = false;
    quint64 selectionEpoch = 0;
    quint64 checkEpoch = 0;
    quint64 catalogRequest = 0;
    quint64 previewRequest = 0;
    QVariantMap cachedState;
    QVariantList versionList;
    QVariantList accountList;
    QVariantList instanceList;
};
