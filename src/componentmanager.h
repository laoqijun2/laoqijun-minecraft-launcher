#pragma once

#include "componentstate.h"
#include "instances.h"

#include <QObject>
#include <QString>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

#include <functional>
#include <memory>

class DownloadController;

// 实例组件管理（无控件依赖，供 QML 绑定）：把一套 components::Plan 应用到某个实例，
// 并通过独立的 DownloadController（versionInstaller）按需安装同版本的加载器 / OptiFine，
// 不新建实例、不改共享原版 JAR、不影响其他实例。
//
// 组件行（info().rows）按固定顺序给出：minecraft、lwjgl、loader、optifine、replacement、
// patch:0..N-1。每行 { key, name, version, enabled, canToggle, canMoveUp, canMoveDown,
// canRemove, canChange, detail }；不能生效的按钮一律 can*=false，不提供假按钮。
// 基础 Minecraft 与必要 LWJGL 永远不能禁用或删除（canToggle/canRemove=false）；
// 补丁顺序即覆盖顺序，后者优先，首项 canMoveUp=false、末项 canMoveDown=false。
//
// 操作（action）：
//   toggle   key=minecraft|lwjgl|loader|optifine|replacement|patch:N，value 忽略。
//   remove   key=loader|optifine|replacement|patch:N（基础项拒绝）。
//   up/down  key=patch:N，移动补丁顺序；越界或无变化时返回 false 且不改动。
//   patch    value=本地 JAR 的 file URL（或路径），校验后作为新补丁追加。
//   replace  value=本地 JAR 的 file URL（或路径），校验后设为客户端替换 JAR。
//   lwjgl    value=目标 LWJGL 版本（info().lwjglChoices 之一）或空串（跟随版本）。
//   localVersion value=info().localVersions 中的版本目录（key 可传 minecraft）；采用本机
//                已安装的版本 profile（含本机已装的其他游戏版本，不下载、不新建实例；
//                更换游戏版本时不沿用旧版本的 LWJGL 覆盖与禁用槽，补丁/替换 JAR 保留）。
//   rollback 恢复上一次成功变更；只有一条历史，回滚后清空。
//   reload   重新读取实例索引并刷新；openGame/openLibraries 打开目录；
//   repair   用安装器完整重新下载当前组件的全部文件（已校验内容复用）。
//
// 安装会话：beginInstall(id) 独占 versionInstaller 并按该实例的当前组件预选版本、加载器
// 与 OptiFine；玩家在安装面板调整选择后由 applyInstall(id) 下载并切换（同版本已装且可用
// 的 profile 直接复用，不下载）。installFinished 后检查结果再写入实例；失败、取消、
// 验证失败都不写历史。冲突先说明原因；offerAlternatives(id) 给出有依据的兼容候选，
// chooseAlternative(id, index) 经玩家确认后只调整安装选择，仍须显式 applyInstall。
// 没有兼容依据的候选绝不提供，保留现状。
//
// activeId 只绑定发起安装的实例，endInstall(id) 在面板退出时释放；其他实例的窗口调用
// 操作会被拒绝（不改动另一实例）。setGuard 注入跨窗口任务守卫：返回非空文本表示此刻
// 不得改动该实例，所有写操作与安装都会拒绝并报告该文本。
// 冲突与候选也按实例归属：alternativesOwnerId/errorOwnerId/statusOwnerId 标明发起实例，
// 其他实例的窗口不展示、不采用、不清除别人的冲突与候选；未打开安装面板时的行操作冲突
// 只属于发起 id，不阻塞另一个实例正常打开自己的安装面板。
class ComponentManager : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString activeId READ activeId NOTIFY activeIdChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    Q_PROPERTY(QVariantMap errorMessage READ errorMessage NOTIFY errorChanged)
    Q_PROPERTY(QString errorOwnerId READ errorOwnerId NOTIFY errorOwnerIdChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(QVariantMap statusMessage READ statusMessage NOTIFY statusChanged)
    Q_PROPERTY(QString statusOwnerId READ statusOwnerId NOTIFY statusOwnerIdChanged)
    Q_PROPERTY(QVariantList alternatives READ alternatives NOTIFY alternativesChanged)
    Q_PROPERTY(QString alternativesOwnerId READ alternativesOwnerId NOTIFY alternativesOwnerIdChanged)
    Q_PROPERTY(QString conflictOwnerId READ conflictOwnerId NOTIFY conflictOwnerIdChanged)
    Q_PROPERTY(QString conflictReason READ conflictReason NOTIFY conflictReasonChanged)
    Q_PROPERTY(QVariantMap conflictReasonMessage READ conflictReasonMessage NOTIFY conflictReasonChanged)

public:
    // 默认构造：自持一个使用默认应用数据目录的 InstanceStore（与主实例列表同一份
    // instances.json）；主程序与测试可通过 setStore 注入自己的存储。
    explicit ComponentManager(QObject *parent = nullptr);
    ~ComponentManager() override;

    // 注入（不转移所有权）。setInstaller 可传独立于新建窗口的 DownloadController。
    void setStore(InstanceStore *store);
    InstanceStore *store() const;
    void setInstaller(DownloadController *installer);
    DownloadController *installer() const;
    // 跨窗口任务守卫：返回非空错误文本时拒绝操作。
    void setGuard(std::function<QString(const QString &id)> guard);
    // 打开目录的接缝（测试注入）；默认用 QDesktopServices。
    void setUrlOpener(std::function<bool(const QUrl &)> opener);

    bool busy() const;
    QString activeId() const;
    // 状态/错误/冲突原因按当前界面语言渲染；QML 用 *Message 快照 + messageText(token)
    // 保留所属操作的稳定绑定，语言切换后重新渲染，不靠业务信号冒充翻译通知。
    QString error() const;
    QVariantMap errorMessage() const;
    Q_INVOKABLE QString messageText(qint64 token) const;
    QString errorOwnerId() const;
    QString status() const;
    QVariantMap statusMessage() const;
    QString statusOwnerId() const;
    QVariantList alternatives() const;
    QString alternativesOwnerId() const;
    // 当前待处理冲突的发起实例与原因（只有冲突所有者能清除/采用自己的冲突）。
    QString conflictOwnerId() const;
    QString conflictReason() const;
    QVariantMap conflictReasonMessage() const;

    // 语言热切换：按当前语言重渲染已保存的状态/冲突/候选并只读通知界面；
    // 不重跑安装、不重置选择、不改变实例归属或快照 token，也不写实例/索引。
    void retranslate();

    // 实例的组件信息与可操作行；未知实例返回空 map。只读，不写磁盘。
    // 字段：id, name, minecraft, loader, loaderVersion, optiFine, lwjgl, hasRollback,
    //       versionDirectory（当前生效的版本目录）, instanceDirectory, librariesDirectory,
    //       rows, lwjglChoices, localVersions: [{title, path}]。
    Q_INVOKABLE QVariantMap info(const QString &id) const;

    // 组件操作；参数都传，空传空串。成功时写入实例并发出 changed(id)。
    Q_INVOKABLE bool action(const QString &id, const QString &op, const QString &key,
                            const QString &value);

    // 打开该实例的安装会话（activeId=id），让 versionInstaller 读取版本/加载器/OptiFine
    // 并按当前组件预选；重复调用同一实例只刷新预选。另一个实例正在安装时拒绝。
    Q_INVOKABLE bool beginInstall(const QString &id);
    // 按 versionInstaller 当前所选版本、加载器、OptiFine 本地包完成下载并切换；
    // 同版本已装且可用的 profile 直接复用。成功前不改实例。
    Q_INVOKABLE bool applyInstall(const QString &id);
    // 为当前冲突（安装选择与已启用组件、补丁与启动方式等）给出有依据的备选。
    Q_INVOKABLE bool offerAlternatives(const QString &id);
    // 玩家确认某个候选后调整安装选择；不写入实例，仍需显式 applyInstall。
    Q_INVOKABLE bool chooseAlternative(const QString &id, int index);
    // 安装面板退出：释放 activeId；安装进行中则请求取消，完成后释放。
    Q_INVOKABLE void endInstall(const QString &id);
    // 取消在途安装（保留断点与已完成内容，不改实例）。
    Q_INVOKABLE void cancel();

signals:
    // 终态（成功变更、回滚、安装失败/取消后的刷新）与选择变化时发出。
    void changed(const QString &id);
    void busyChanged();
    void activeIdChanged();
    void errorChanged();
    void errorOwnerIdChanged();
    void statusChanged();
    void statusOwnerIdChanged();
    void alternativesChanged();
    void alternativesOwnerIdChanged();
    void conflictOwnerIdChanged();
    void conflictReasonChanged();
    // 语言切换后发出：界面可据此重取 info() 中已渲染的行与标题；不是业务状态变化。
    void retranslated();
    // 在途安装被取消并回到终态时发出。
    void cancelled();

private:
    struct Private;
    std::unique_ptr<Private> d;
};
