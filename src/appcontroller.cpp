#include "appcontroller.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThread>
#include <QWidget>
#include <QWindow>

namespace {
constexpr int kQuitWaitMs = 1500;
constexpr int kEventSliceMs = 10;

// 任务 kind → 玩家可读的在途任务名。未知 kind 原样展示。
QString kindDisplayName(const QString &kind)
{
    if (kind == "download" || kind == "install") return QStringLiteral("下载或安装");
    if (kind == "auth") return QStringLiteral("微软登录");
    if (kind == "launch") return QStringLiteral("启动准备");
    if (kind == "catalog") return QStringLiteral("版本清单");
    if (kind == "mods") return QStringLiteral("模组前置库");
    if (kind == "readiness") return QStringLiteral("就绪检查");
    return kind;
}
} // namespace

AppController::AppController(const QString &settingsPath, QObject *parent)
    : QObject(parent)
    , m_settingsPath(settingsPath.isEmpty()
                         ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                               + QStringLiteral("/quit.json")
                         : settingsPath)
    , m_quitWaitMs(kQuitWaitMs)
{
    loadSettings();
}

AppController::~AppController() = default;

QString AppController::settingsPath() const
{
    return m_settingsPath;
}

void AppController::loadSettings()
{
    // 缺失或损坏时回到默认：每次关闭都弹确认。
    m_confirmOnClose = true;
    QFile file(m_settingsPath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject())
        return;
    const QJsonValue value = document.object().value(QStringLiteral("confirmOnClose"));
    if (value.isBool())
        m_confirmOnClose = value.toBool();
}

bool AppController::saveSettings(QString *error) const
{
    const QFileInfo info(m_settingsPath);
    if (!QDir().mkpath(info.absolutePath())) {
        if (error)
            *error = QStringLiteral("无法创建设置目录：%1").arg(info.absolutePath());
        return false;
    }
    QJsonObject object;
    object.insert(QStringLiteral("schema"), 1);
    object.insert(QStringLiteral("confirmOnClose"), m_confirmOnClose);
    QSaveFile file(m_settingsPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    file.write(QJsonDocument(object).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (error)
            *error = file.errorString();
        return false;
    }
    return true;
}

void AppController::setConfirmOnClose(bool enabled)
{
    if (m_confirmOnClose == enabled)
        return;
    m_confirmOnClose = enabled;
    if (m_persistConfirmOnClose) {
        QString error;
        if (!saveSettings(&error))
            qWarning("无法保存关闭确认设置 %s：%s", qPrintable(m_settingsPath), qPrintable(error));
    }
    emit confirmOnCloseChanged();
}

void AppController::setQuitDialogAvailable(bool available)
{
    if (m_dialogAvailable == available)
        return;
    m_dialogAvailable = available;
    if (!available && m_dialogVisible)
        setDialogVisible(false);
}

QString AppController::busySummary() const
{
    QStringList parts;
    parts.reserve(m_tasks.size());
    for (const auto &task : m_tasks) {
        QString name = kindDisplayName(task.kind);
        const QString label = task.label.trimmed();
        // label 为空或与任务名重复时不追加括号说明。
        if (!label.isEmpty() && label != name)
            name += QStringLiteral("（%1）").arg(label);
        parts << name;
    }
    return parts.join(QStringLiteral("、"));
}

QString AppController::quitDescription() const
{
    QStringList lines;
    lines << QStringLiteral("确定要退出启动器吗？");
    if (hasActiveTasks()) {
        lines << QStringLiteral("以下任务正在进行：%1。确认退出会取消这些任务；已下载的部分会保留，下次可以继续。")
                     .arg(busySummary());
    }
    if (gameRunning()) {
        lines << QStringLiteral("游戏正在运行：退出启动器后游戏会继续运行。");
    }
    return lines.join(QLatin1Char('\n'));
}

void AppController::setDialogVisible(bool visible)
{
    if (m_dialogVisible == visible)
        return;
    m_dialogVisible = visible;
    emit quitDialogVisibleChanged();
}

void AppController::requestClose()
{
    if (m_quitting)
        return;
    // 关闭确认开关关闭，或当前没有可显示的确认对话框（QML 外壳不可用/测量入口）：
    // 直接走确认退出流程（取消在途任务、detach 游戏、退出），不再等待一个无法显示的弹窗。
    if (!m_confirmOnClose || !m_dialogAvailable) {
        confirmClose();
        return;
    }
    if (m_dialogVisible)
        return;
    setDialogVisible(true);
    // 说明文案取决于当前在途任务与游戏运行状态，打开时刷新一次。
    emit busyChanged();
}

void AppController::cancelClose()
{
    // 退出已经开始后不再接受取消：任务已被取消，退出流程不可回退。
    if (m_quitting)
        return;
    setDialogVisible(false);
}

void AppController::confirmClose()
{
    // 幂等：关闭确认、窗口策略 Quit 或重复点击都可能再次进入；只执行一次取消/detach/退出。
    if (m_quitting)
        return;
    m_quitting = true;
    setDialogVisible(false);
    emit quittingChanged();
    emit busyChanged();
    emit closeConfirmed();

    // 先取消：全局钩子（如中止版本清单取数）→ 所有已登记任务的取消回调。
    if (m_globalCancelHandler)
        m_globalCancelHandler();
    const QVector<Task> tasks = m_tasks;
    for (const auto &task : tasks) {
        if (task.cancel)
            task.cancel();
    }

    // 有界等待：任务在取消后自行结束并注销；期间分片处理事件，让完成信号、排队回调与
    // 界面重绘得以执行，不冻结界面。总等待不超过 quitWaitTimeoutMs()（默认 1500 ms）。
    QElapsedTimer elapsed;
    elapsed.start();
    while (!m_tasks.isEmpty() && elapsed.elapsed() < m_quitWaitMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, kEventSliceMs);
        if (m_tasks.isEmpty())
            break;
        const qint64 remaining = m_quitWaitMs - elapsed.elapsed();
        if (remaining <= 0)
            break;
        QThread::msleep(static_cast<unsigned long>(qMin<qint64>(kEventSliceMs, remaining)));
    }
    const bool stillBusy = !m_tasks.isEmpty();

    // 游戏已启动（运行中或刚创建进程）则交给系统继续运行，绝不随启动器退出而结束。
    detachGame();

    if (stillBusy) {
        // 兜底：确认后 1.5 s 仍有任务未结束（例如旧安装任务无法取消、停留在全局线程池）。
        // main 注入的处理器会 flush 后强制退出，避免 QThreadPool 析构无限等待；
        // 测试环境未注入时继续正常退出，保持可断言。
        if (m_forceExitHandler)
            m_forceExitHandler();
    }

    emit quitRequested();
    QCoreApplication::quit();
}

QString AppController::registerCancelable(const QString &kind, const QString &label,
                                          std::function<void()> cancel)
{
    const QString id = QStringLiteral("task-%1").arg(++m_taskSequence);
    m_tasks.append(Task{id, kind, label, std::move(cancel)});
    emit busyChanged();
    // 退出过程中才登记的任务立即取消，避免新工作拖长退出等待。
    if (m_quitting && m_tasks.last().cancel) {
        const auto callback = m_tasks.last().cancel;
        callback();
    }
    return id;
}

void AppController::removeCancelable(const QString &id)
{
    for (int index = 0; index < m_tasks.size(); ++index) {
        if (m_tasks.at(index).id != id)
            continue;
        m_tasks.removeAt(index);
        emit busyChanged();
        return;
    }
}

void AppController::setMainWindow(QWindow *window)
{
    m_mainWindow = window;
    emit windowVisibilityChanged();
}

void AppController::setClassicWindow(QWidget *widget)
{
    m_classicWindow = widget;
    emit windowVisibilityChanged();
}

bool AppController::classicWindowVisible() const
{
    return m_classicWindow && m_classicWindow->isVisible();
}

void AppController::showMainWindow()
{
    if (!m_mainWindow)
        return;
    if (m_classicWindow && m_classicWindow->isVisible())
        m_classicWindow->hide();
    m_mainWindow->show();
    m_mainWindow->raise();
    m_mainWindow->requestActivate();
    m_hiddenTarget = HiddenTarget::None;
    emit windowVisibilityChanged();
}

void AppController::showClassicWindow()
{
    if (!m_classicWindow)
        return;
    // 仅允许一个可见顶层窗口：显示经典 Home 前先隐藏 QML 主窗口。
    if (m_mainWindow && m_mainWindow->isVisible())
        m_mainWindow->hide();
    m_classicWindow->show();
    m_classicWindow->raise();
    m_classicWindow->activateWindow();
    m_hiddenTarget = HiddenTarget::None;
    emit windowVisibilityChanged();
}

void AppController::hideAll()
{
    const bool mainVisible = m_mainWindow && m_mainWindow->isVisible();
    const bool classicVisible = m_classicWindow && m_classicWindow->isVisible();
    if (!mainVisible && !classicVisible)
        return;
    // 记住当前可见的窗口，恢复模式（Restore）时还原它。
    m_hiddenTarget = classicVisible ? HiddenTarget::Classic : HiddenTarget::Main;
    if (m_classicWindow)
        m_classicWindow->hide();
    if (m_mainWindow)
        m_mainWindow->hide();
    emit windowVisibilityChanged();
}

void AppController::restoreActive()
{
    // 退出中忽略 Restore：游戏结束/崩溃的迟到信号不得重新显示正在退出的窗口。
    if (m_quitting)
        return;
    const HiddenTarget target = m_hiddenTarget;
    if (target == HiddenTarget::None)
        return;
    m_hiddenTarget = HiddenTarget::None;
    if (target == HiddenTarget::Classic)
        showClassicWindow();
    else
        showMainWindow();
}

void AppController::hideClassic()
{
    if (m_quitting)
        return;
    if (m_classicWindow && m_classicWindow->isVisible())
        m_classicWindow->hide();
    if (m_mainWindow)
        showMainWindow();
    else
        emit windowVisibilityChanged();
}

void AppController::showClassic()
{
    if (m_quitting)
        return;
    showClassicWindow();
}

void AppController::navigate(const QString &page)
{
    // 退出中不再响应页面跳转；空页面名忽略，避免误触发。
    if (m_quitting)
        return;
    const QString target = page.trimmed();
    if (target.isEmpty())
        return;
    emit navigationRequested(target);
}

void AppController::setSourceStatusText(const QString &text)
{
    if (m_sourceStatusText == text)
        return;
    m_sourceStatusText = text;
    emit sourceStatusChanged();
}

void AppController::handleWindowIntent(WindowIntent intent)
{
    switch (intent) {
    case WindowIntent::Keep:
        break;
    case WindowIntent::Hide:
        hideAll();
        break;
    case WindowIntent::Restore:
        restoreActive();
        break;
    case WindowIntent::Quit:
        // 完全退出模式：先取消在途任务、detach 运行中的游戏，再退出启动器；
        // 玩家已在设置里选择「完全退出」，不再弹关闭确认。
        confirmClose();
        break;
    }
}

void AppController::setDetachHandler(std::function<void()> handler)
{
    m_detachHandler = std::move(handler);
}

void AppController::setGameRunningProvider(std::function<bool()> provider)
{
    m_gameRunningProvider = std::move(provider);
}

void AppController::detachGame()
{
    if (m_detachHandler)
        m_detachHandler();
}

bool AppController::gameRunning() const
{
    return m_gameRunningProvider ? m_gameRunningProvider() : false;
}

void AppController::setForceExitHandler(std::function<void()> handler)
{
    m_forceExitHandler = std::move(handler);
}

void AppController::setGlobalCancelHandler(std::function<void()> handler)
{
    m_globalCancelHandler = std::move(handler);
}
