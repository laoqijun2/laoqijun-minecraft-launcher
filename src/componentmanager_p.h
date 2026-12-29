#pragma once

// 内部实现头：ComponentManager 的共享状态与辅助函数（不对外安装）。
#include "componentmanager.h"

#include "componentjars.h"
#include "downloadcontroller.h"
#include "lwjglcomponents.h"
#include "optifinecompat.h"
#include "optifinemeta.h"
#include "versionmeta.h"

#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QUrl>
#include <QVersionNumber>

#include <functional>
#include <memory>

namespace componentmanager_detail {

// 本机已安装的一个版本 profile（共享 versions/<目录>）。
struct Profile {
    QString id;
    QString directory;
    QString baseId;        // 继承链最内层的原版版本（或自身）
    QString loader;        // 加载器键；无加载器为空
    QString loaderVersion;
    QString optiFine;      // 独立 OptiFine 构建；无则空
    bool bootstrap = false; // Forge/NeoForge 的 BootstrapLauncher 启动（客户端 JAR 不在 classpath）
};

struct Selection {
    QString minecraft;
    QString loader;        // none/fabric/...
    QString loaderVersion;
    QString optiFine;
};

QString canonicalLoader(const QString &key);
QString loaderKeyFromName(const QString &name);
QString loaderDisplayName(const QString &key);
QString normalizeLoaderVersion(const QString &loader, const QString &minecraft, const QString &raw);
bool loaderNeedsBootstrap(const QString &loader, const QString &minecraft);
bool usesBootstrapData(const QJsonObject &data);
QString pathFromValue(const QString &value);
bool parsePatchKey(const QString &key, int *index);
QString patchKey(int index);
QString optiFineModFileName(const QString &minecraft, const QString &build);
bool safeFileName(const QString &name);

inline QString bootstrapCoreMessage()
{
    return QStringLiteral("当前加载器使用 BootstrapLauncher 启动，客户端 JAR 不在 classpath，替换 JAR 与补丁无法生效；请先禁用或移除补丁与替换 JAR，再切换到该加载器。");
}

// 扫描 <gameRoot>/versions 下可解析的版本 profile。
QList<Profile> scanProfiles(const QString &gameRoot);
// 读取单个目录；不是可用版本目录时返回 false。
bool inspectProfile(const QString &directory, Profile *profile);

const Profile *findLoaderProfile(const QList<Profile> &profiles, const QString &minecraft,
                                 const QString &loader, const QString &loaderVersion);
const Profile *findOptiFineProfile(const QList<Profile> &profiles, const QString &minecraft,
                                   const QString &build);
const Profile *findVanillaProfile(const QList<Profile> &profiles, const QString &minecraft);
const Profile *findProfileByDirectory(const QList<Profile> &profiles, const QString &directory);
// 解析当前版本目录继承链最内层的原版目录；找不到时退回 versions/<minecraft>。
QString baseDirectoryFor(const components::Plan &plan, const QList<Profile> &profiles,
                         const QString &gameRoot);

// 兼容候选（供“换成兼容版本”）：只调整安装选择，不直接写实例。
struct Alternative {
    QString title;
    QString description;
    Selection selection;
    bool keepCurrent = false;
};

QString gameRootFor(const GameInstance &instance, const components::Plan &plan);
bool effectiveBootstrap(const components::Plan &plan, const QList<Profile> &profiles);

// 当前选择与已启用组件/补丁的冲突。返回 true 表示存在冲突；reason 为给玩家看的原因；
// candidates 为有发布方依据的兼容候选（可能为空：无候选时保留现状）。
bool selectionConflicts(const components::Plan &plan, const Selection &pending,
                        const OptiFineCatalog *catalog, QString *reason);
QList<Alternative> candidatesFor(const components::Plan &plan, const Selection &pending,
                                 const OptiFineCatalog *catalog, bool includeKeepCurrent);

} // namespace componentmanager_detail

struct ComponentManager::Private {
    using Profile = componentmanager_detail::Profile;
    using Selection = componentmanager_detail::Selection;
    using Alternative = componentmanager_detail::Alternative;

    ComponentManager *q = nullptr;
    InstanceStore ownStore;
    InstanceStore *store = nullptr;
    DownloadController *installer = nullptr;
    std::function<QString(const QString &)> guard;
    std::function<bool(const QUrl &)> openUrl;
    bool hasOpenUrl = false;

    bool busy = false;
    QString activeId;
    QString error;
    QString errorOwnerId;
    QString status;
    QString statusOwnerId;
    QVariantList alternatives;
    QString alternativesOwnerId;
    QList<Alternative> alternativeOps;
    // 最近一次操作所属实例（error/status 归属）与最近使用共享 versionInstaller 的预选实例。
    QString currentActorId;
    QString preselectOwnerId;
    // 行操作或安装会话冲突的发起实例；候选与 conflictPending 只属于该实例。
    QString conflictOwnerId;
    // 最近一次因冲突被拒绝的选择（例如启用的 OptiFine 与加载器冲突），供 offerAlternatives
    // 在安装面板尚未改动选择时仍能按同一冲突重算候选。
    Selection conflictPending;
    QString conflictReason;
    bool hasConflictPending = false;

    struct Session {
        bool active = false;
        QString id;
        components::Plan plan;      // beginInstall 时的组件快照（预选与修复用）
        QString targetVersion;      // 预选时按此游戏版本选择
        bool initialSetupDone = false;
        bool settingUp = false;
        bool catalogRequested = false;
        bool loaderApplied = false;
        bool optiFineAttempted = false;
        bool repair = false;        // repair 动作：完成后强制完整安装
        bool autoStartInstall = false; // 预选完成后自动开始安装（repair）
        bool autoStartCheckQueued = false; // 已排队一次自动启动检查（合并安装器信号，避免重入）
        bool releaseAfterFinish = false;
        bool installPending = false; // 已调用 installer->install()，等 installFinished
        Selection target;           // 安装中的目标组件（applyInstall / repair 快照）
        bool hasDeferredAlternative = false;
        Alternative deferredAlternative;
    } session;

    InstanceStore *storePtr() const { return store ? store : const_cast<InstanceStore *>(&ownStore); }

    void setBusy(bool value);
    void setActiveId(const QString &value);
    void noteActor(const QString &id);
    // 只有发起实例能清除自己的错误；其他实例清空错误时保留原归属。
    void setError(const QString &value);
    void setStatus(const QString &value);
    void setAlternatives(const QList<Alternative> &ops);
    void clearAlternatives();
    void applyConflictState(const QString &id, const Selection &pending, const QString &reason,
                            const QList<Alternative> &candidates, bool pendingForOffer);
    bool isConflictOwner(const QString &id) const;
    void setConflictFor(const QString &id, const Selection &pending, const QString &reason,
                        const QList<Alternative> &candidates);
    // 安装会话内冲突：候选属于本会话实例，但 offerAlternatives 仍按安装器当前选择重算。
    void setSessionConflictFor(const QString &id, const Selection &pending, const QString &reason,
                               const QList<Alternative> &candidates);
    bool reportConflict(const QString &id, const Selection &pending, const QString &reason,
                        const QList<Alternative> &candidates);
    void clearConflictFor(const QString &id);
    // 新会话按实例组件预选前清理共享安装器遗留的 OptiFine 构建与本地包路径。
    void prepareOptiFineForSession(const components::Plan &plan, bool foreignOwner);

    // 绑定的实例（重新读取索引）。失败时填充 error。
    bool loadInstance(const QString &id, GameInstance *instance, components::Plan *plan,
                      QString *error) const;
    bool guardAllows(const QString &id);
    bool fail(const QString &message);
    bool succeed(const QString &message);
    bool applyPlan(const QString &id, const components::Plan &next, const QString &successStatus,
                   bool *written = nullptr);

    // 组件操作（componentmanager.cpp）。
    bool toggle(const QString &id, const QString &key);
    bool remove(const QString &id, const QString &key);
    bool movePatch(const QString &id, int index, bool up);
    bool addPatch(const QString &id, const QString &value);
    bool replaceClient(const QString &id, const QString &value);
    bool changeLwjgl(const QString &id, const QString &value);
    bool adoptLocalVersion(const QString &id, const QString &value);
    bool rollback(const QString &id);
    bool reload(const QString &id);
    bool openDirectory(const QString &id, bool libraries);
    bool offerAlternatives(const QString &id);

    // 安装会话（componentmanagerinstall.cpp）。
    bool beginInstall(const QString &id);
    bool applyInstall(const QString &id);
    void endInstall(const QString &id);
    void cancel();
    void advanceSetup();
    void releaseSession(bool keepStatus = false);
    bool applyAlternativeSelection(const Alternative &alt);
    void onInstallerChanged();
    void onInstallFinished(bool ok);
    Selection currentSelection() const;
    Selection planSelection(const components::Plan &plan) const;
    bool startInstallForSelection(const Selection &target, bool forceDownload);
    bool applyInstallResult();
    bool repair(const QString &id);
    bool chooseAlternative(const QString &id, int index);
};
