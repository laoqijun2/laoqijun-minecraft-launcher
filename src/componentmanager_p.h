#pragma once

// 内部实现头：ComponentManager 的共享状态与辅助函数（不对外安装）。
#include "componentmanager.h"
#include "i18n.h"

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
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QUrl>
#include <QVersionNumber>

#include <functional>
#include <memory>
#include <type_traits>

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

// 状态文案：保存稳定键 + 原始参数（i18n::Message），或按稳定状态数据动态重算的函数；
// 读取时按当前界面语言渲染。嵌套文案不把已翻译字符串当作稳定数据，也不从译文反查键。
struct StateText {
    i18n::Message message;
    std::function<QString()> dynamic;

    StateText() = default;
    StateText(const i18n::Message &value) : message(value) {}

    static StateText raw(const QString &text) { return StateText(i18n::Message::raw(text)); }
    static StateText dynamicText(std::function<QString()> renderer)
    {
        StateText value;
        value.dynamic = std::move(renderer);
        return value;
    }

    bool isEmpty() const { return !dynamic && message.isEmpty(); }
    QString render() const { return dynamic ? dynamic() : message.render(); }
};

inline StateText bootstrapCoreMessage()
{
    return StateText(i18n::message("components.bootstrap.core_message"));
}

// 稳定键文案构造器：componentText("key").arg(a).arg(b) -> i18n::message("key", {a, b})。
// 参数保存原始值；若目标需要 QString（如 info() 行展示），立即按当前语言渲染。
struct TextBuilder {
    QString key;
    QVariantList args;

    TextBuilder &arg(const QVariant &value) { args.append(value); return *this; }
    template <typename T, std::enable_if_t<!std::is_same_v<std::decay_t<T>, QVariant>, int> = 0>
    TextBuilder &arg(const T &value) { args.append(QVariant::fromValue(value)); return *this; }
    template <std::size_t N>
    TextBuilder &arg(const char (&value)[N]) { args.append(QString::fromUtf8(value)); return *this; }
    TextBuilder &arg(const char *value) { args.append(QString::fromUtf8(value ? value : "")); return *this; }
    // 嵌套动态文案（如冲突原因/候选标题）：参数按当前语言取一次；需要随语言切换重算的
    // 外层模板请用 StateText::dynamicText 重新构造，而不是依赖这里的一次性渲染。
    TextBuilder &arg(const StateText &value) { args.append(value.render()); return *this; }
    TextBuilder &arg(const TextBuilder &value) { args.append(value.render()); return *this; }

    // QString::arg 支持一次传多个参数；这里同样按顺序追加。每个参数各自转换/追加，避免
    // 多参数调用落到单参数模板上。
    template <typename First, typename Second, typename... Rest>
    TextBuilder &arg(const First &first, const Second &second, const Rest &...rest)
    {
        arg(first);
        arg(second);
        return arg(rest...);
    }
    TextBuilder &arg() { return *this; }

    QString render() const { return i18n::message(key, args).render(); }
    operator StateText() const { return StateText(i18n::message(key, args)); }
    operator QString() const { return render(); }
};

inline TextBuilder componentText(const char *key)
{
    return TextBuilder{QString::fromUtf8(key), {}};
}

// 兼容候选（供“换成兼容版本”）：只调整安装选择，不直接写实例。
// title/description 按稳定状态数据在读取时重算，语言热切换后候选列表同样重译。
struct Alternative {
    StateText title;
    StateText description;
    QString identity;
    Selection selection;
    bool keepCurrent = false;
};

QString gameRootFor(const GameInstance &instance, const components::Plan &plan);
bool effectiveBootstrap(const components::Plan &plan, const QList<Profile> &profiles);

// 当前选择与已启用组件/补丁的冲突。返回 true 表示存在冲突；reason 为给玩家看的原因；
// candidates 为有发布方依据的兼容候选（可能为空：无候选时保留现状）。
bool selectionConflicts(const components::Plan &plan, const Selection &pending,
                        const OptiFineCatalog *catalog, StateText *reason);
QList<Alternative> candidatesFor(const components::Plan &plan, const Selection &pending,
                                 const OptiFineCatalog *catalog, bool includeKeepCurrent);

} // namespace componentmanager_detail

struct ComponentManager::Private {
    using Profile = componentmanager_detail::Profile;
    using Selection = componentmanager_detail::Selection;
    using Alternative = componentmanager_detail::Alternative;
    using StateText = componentmanager_detail::StateText;

    ComponentManager *q = nullptr;
    InstanceStore ownStore;
    InstanceStore *store = nullptr;
    DownloadController *installer = nullptr;
    std::function<QString(const QString &)> guard;
    std::function<bool(const QUrl &)> openUrl;
    bool hasOpenUrl = false;

    bool busy = false;
    QString activeId;
    StateText error;
    QString errorOwnerId;
    StateText status;
    QString statusOwnerId;
    QString alternativesOwnerId;
    QList<Alternative> alternativeOps;
    // 已渲染消息保留区：QML 按 token 保存所属操作的快照，语言切换后仍按当前语言重译。
    QMap<qint64, StateText> retainedMessages;
    qint64 nextMessageToken = 1;
    qint64 errorToken = 0;
    qint64 statusToken = 0;
    qint64 conflictToken = 0;
    // 最近一次操作所属实例（error/status 归属）与最近使用共享 versionInstaller 的预选实例。
    QString currentActorId;
    QString preselectOwnerId;
    // 行操作或安装会话冲突的发起实例；候选与 conflictPending 只属于该实例。
    QString conflictOwnerId;
    // 最近一次因冲突被拒绝的选择（例如启用的 OptiFine 与加载器冲突），供 offerAlternatives
    // 在安装面板尚未改动选择时仍能按同一冲突重算候选。
    Selection conflictPending;
    StateText conflictReason;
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
    void setError(const StateText &value);
    void setStatus(const StateText &value);
    void setAlternatives(const QList<Alternative> &ops);
    void clearAlternatives();
    void applyConflictState(const QString &id, const Selection &pending, const StateText &reason,
                            const QList<Alternative> &candidates, bool pendingForOffer);
    bool isConflictOwner(const QString &id) const;
    void setConflictFor(const QString &id, const Selection &pending, const StateText &reason,
                        const QList<Alternative> &candidates);
    // 安装会话内冲突：候选属于本会话实例，但 offerAlternatives 仍按安装器当前选择重算。
    void setSessionConflictFor(const QString &id, const Selection &pending, const StateText &reason,
                               const QList<Alternative> &candidates);
    bool reportConflict(const QString &id, const Selection &pending, const StateText &reason,
                        const QList<Alternative> &candidates);
    qint64 retainMessage(const StateText &value);
    QVariantMap snapshot(const StateText &value, qint64 token) const;
    static bool sameAlternatives(const QList<Alternative> &a, const QList<Alternative> &b);
    void clearConflictFor(const QString &id);
    // 新会话按实例组件预选前清理共享安装器遗留的 OptiFine 构建与本地包路径。
    void prepareOptiFineForSession(const components::Plan &plan, bool foreignOwner);

    // 绑定的实例（重新读取索引）。失败时填充 error。
    bool loadInstance(const QString &id, GameInstance *instance, components::Plan *plan,
                      StateText *error) const;
    bool guardAllows(const QString &id);
    bool fail(const StateText &message);
    bool succeed(const StateText &message);
    bool applyPlan(const QString &id, const components::Plan &next, const StateText &successStatus,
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