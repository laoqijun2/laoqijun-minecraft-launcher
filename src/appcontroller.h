#pragma once

#include "windowpolicy.h"
#include "i18n.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QVector>
#include <functional>

class QWindow;

// 关闭确认与优雅退出协调器。不依赖任何界面控件（只持有唯一 QML 主窗口的 QWindow 指针），
// 可被 QML 外壳、测量入口与自动化测试共用：
//  - 关闭协调：requestClose() 弹确认（不直接退出）；confirmClose() 幂等退出：置退出中 →
//    取消全部已登记任务 → 有界等待（总 ≤1.5 s，分片处理事件不冻结界面）→ 游戏运行中则
//    detach() → QCoreApplication::quit()；cancelClose() 关闭确认、任务继续。
//  - 任务取消注册表：进行中的可取消任务登记 kind 与 i18n::Message 说明及取消回调；完成后自行注销。
//    busySummary 在读取时按当前语言渲染消息并生成在途任务说明（下载或安装、微软登录、
//    启动准备、版本清单、模组前置库、就绪检查）。
//  - 窗口动作：只操作唯一的 QML 主窗口；窗口策略的
//    Hide/Restore/Quit 意图由这里执行，退出中忽略 Restore/显示窗口。
//  - 关闭时确认：默认每次关闭都弹确认；开关持久化到应用数据目录的 quit.json。
class AppController : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool quitDialogVisible READ quitDialogVisible NOTIFY quitDialogVisibleChanged)
    Q_PROPERTY(QString busySummary READ busySummary NOTIFY quitTextChanged)
    Q_PROPERTY(QString quitDescription READ quitDescription NOTIFY quitTextChanged)
    Q_PROPERTY(bool canQuit READ canQuit NOTIFY quittingChanged)
    Q_PROPERTY(bool quitting READ quitting NOTIFY quittingChanged)
    Q_PROPERTY(bool hiddenByPolicy READ hiddenByPolicy NOTIFY hiddenByPolicyChanged)
    Q_PROPERTY(bool confirmOnClose READ confirmOnClose WRITE setConfirmOnClose NOTIFY confirmOnCloseChanged)
    // 下载源状态文案（例如「自动 · 当前首选 BMCLAPI」「仅官方源」「自动 · 正在测速…」）：
    // 启动时由 main.cpp 按 source.json / 测速缓存 / 后台探测结果更新，QML 绑定展示。
    Q_PROPERTY(QString sourceStatusText READ sourceStatusText NOTIFY sourceStatusChanged)

public:
    // settingsPath 为空时使用应用数据目录下的 quit.json；测试可传入临时文件路径。
    explicit AppController(const QString &settingsPath = QString(), QObject *parent = nullptr);
    ~AppController() override;

    // ---- 关闭协调 ----
    bool quitDialogVisible() const { return m_dialogVisible; }
    QString busySummary() const;
    QString quitDescription() const;
    bool canQuit() const { return !m_quitting; }
    bool quitting() const { return m_quitting; }
    bool hiddenByPolicy() const { return m_hiddenByPolicy; }
    bool hasActiveTasks() const { return !m_tasks.isEmpty(); }
    int activeTaskCount() const { return m_tasks.size(); }
    int quitWaitTimeoutMs() const { return m_quitWaitMs; }
    // 没有可显示的确认对话框时（QML 未加载、测量入口），关闭直接走确认退出。
    void setQuitDialogAvailable(bool available);
    bool quitDialogAvailable() const { return m_dialogAvailable; }

    Q_INVOKABLE void requestClose();
    Q_INVOKABLE void confirmClose();
    Q_INVOKABLE void cancelClose();

    // 「关闭时确认」开关：默认开启；改动立即写入 quit.json。
    bool confirmOnClose() const { return m_confirmOnClose; }
    void setConfirmOnClose(bool enabled);
    void setPersistConfirmOnClose(bool persist) { m_persistConfirmOnClose = persist; }
    QString settingsPath() const;

    // ---- 任务取消注册表 ----
    // 登记一个可取消任务：kind 用于归类说明（download/install、auth、launch、catalog、
    // mods、readiness），label 为可选的补充说明（如版本名、账号来源），按原始文本直通展示，
    // 不查表、不翻译；返回任务 id。任务完成或自行放弃时调用 removeCancelable(id) 注销。
    // 退出过程中新登记的任务会被立即取消。
    QString registerCancelable(const QString &kind, const QString &label, std::function<void()> cancel);
    // 同上，但说明以 i18n::Message 保存：busySummary/quitDescription 在读取时按当前语言重新
    // 渲染，已打开的关闭确认随语言切换重译；原始数据请用 Message::raw 直通。
    QString registerCancelableMessage(const QString &kind, const i18n::Message &message,
                                      std::function<void()> cancel);
    void removeCancelable(const QString &id);

    // ---- 窗口动作 ----
    // 注入唯一的 QML 主窗口（Main.qml 根对象）；窗口策略 Hide/Restore/Quit 作用于它。
    void setMainWindow(QWindow *window);
    // 隐藏主窗口（供窗口策略 Hide 使用），并记住应在 Restore 时恢复。
    Q_INVOKABLE void hideAll();
    // 恢复因策略隐藏的主窗口；退出中忽略。
    Q_INVOKABLE void restoreActive();
    // 页面间导航（QML 外壳用）：只发出请求，由 Main.qml 切换当前页；空字符串忽略。
    Q_INVOKABLE void navigate(const QString &page);
    // 下载源状态文案由 main.cpp 的源策略/异步探测更新；QML 只做展示。
    QString sourceStatusText() const { return m_sourceStatusText; }
    void setSourceStatusText(const QString &text);
    // 语言热切换后重新广播只读文案（busySummary/quitDescription）的 NOTIFY 信号，
    // 让已打开的关闭确认等 QML 绑定立即按新语言求值。
    void retranslate();
    // 窗口策略意图：Keep 无动作；Hide 隐藏当前窗口；Restore 恢复隐藏的窗口（退出中忽略）；
    // Quit 先 detach 游戏再退出启动器（不弹确认，窗口策略本身就是玩家的选择）。
    void handleWindowIntent(WindowIntent intent);

    // ---- 游戏 detach 协作 ----
    void setDetachHandler(std::function<void()> handler);
    void setGameRunningProvider(std::function<bool()> provider);
    // 把运行中的游戏进程交给系统继续运行；重复调用与无游戏时为空操作。
    void detachGame();
    bool gameRunning() const;

    // ---- 退出兜底 ----
    // 确认后等待超时仍有任务未结束时调用（main 注入：flush 后强制退出，避免无法取消的
    // 旧安装/下载任务让全局线程池析构无限等待）。
    void setForceExitHandler(std::function<void()> handler);
    // 确认退出时、逐个任务取消回调之前调用的全局取消钩子（如中止版本清单取数的网络请求）。
    void setGlobalCancelHandler(std::function<void()> handler);

signals:
    void quitDialogVisibleChanged();
    void busyChanged();
    void quitTextChanged();
    // 只刷新当前界面文案，不代表任务登记/注销或业务状态变化。
    void retranslatedChanged();
    void quittingChanged();
    void hiddenByPolicyChanged();
    void confirmOnCloseChanged();
    // 确认退出流程已启动（对话框隐藏后发出）。
    void closeConfirmed();
    // detach 完成、即将调用 QCoreApplication::quit() 时发出。
    void quitRequested();
    // 页面导航请求（来自 app.navigate("download") 等）；Main.qml 切换当前导航页。
    void navigationRequested(const QString &page);
    void sourceStatusChanged();

private:
    struct Task {
        QString id;
        QString kind;
        i18n::Message label;
        std::function<void()> cancel;
    };

    void loadSettings();
    bool saveSettings(QString *error = nullptr) const;
    void setDialogVisible(bool visible);
    void showMainWindow();

    QVector<Task> m_tasks;
    quint64 m_taskSequence = 0;
    QString m_settingsPath;
    QPointer<QWindow> m_mainWindow;
    std::function<void()> m_detachHandler;
    std::function<bool()> m_gameRunningProvider;
    std::function<void()> m_forceExitHandler;
    std::function<void()> m_globalCancelHandler;
    bool m_confirmOnClose = true;
    bool m_persistConfirmOnClose = true;
    bool m_dialogAvailable = true;
    bool m_dialogVisible = false;
    bool m_quitting = false;
    int m_quitWaitMs = 1500;
    QString m_sourceStatusText;
    // 窗口策略 Hide 是否隐藏了主窗口，Restore 时恢复它。
    bool m_hiddenByPolicy = false;
};
