#include "appcontroller.h"
#include "i18n.h"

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
#include <QWindow>

namespace {
constexpr int kQuitWaitMs = 1500;
constexpr int kEventSliceMs = 10;

// 任务 kind → 玩家可读的在途任务名。未知 kind 原样展示。
// 这里启动、就绪检查、微软登录、模组前置库的短语与相应控制器登记的任务标签保持一致
// （InstancesController 的 instance.task.launch / instance.task.readiness，
// AccountsController 的 accounts.controller.task.label，ModsController 的 mods.controller.task.label），
// 避免同一条任务在关闭确认里重复显示括号说明。
QString kindDisplayName(const QString &kind)
{
    if (kind == "download" || kind == "install") return i18n::text("app.task_kind.download_install");
    if (kind == "auth") return i18n::text("app.task_kind.microsoft_sign_in");
    if (kind == "launch") return i18n::text("app.task_kind.launch_prepare");
    if (kind == "catalog") return i18n::text("app.task_kind.catalog");
    if (kind == "mods") return i18n::text("app.task_kind.mods_prerequisites");
    if (kind == "readiness") return i18n::text("app.task_kind.readiness_check");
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
    connect(this, &AppController::busyChanged, this, &AppController::quitTextChanged);
    // 关闭确认文案在读取时按当前界面语言渲染。
    if (I18n *context = I18n::instance())
        connect(context, &I18n::languageChanged, this, &AppController::retranslate);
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
            *error = i18n::text("app.error.create_data_dir").arg(info.absolutePath());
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
            qWarning("%s", qUtf8Printable(i18n::text("app.warning.save_quit_setting_failed").arg(m_settingsPath, error)));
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
        // 消息在读取时渲染：语言热切换后已打开关闭确认里的在途任务说明随新语言重译。
        const QString label = task.label.render().trimmed();
        // label 为空或与任务名重复时不追加括号说明。
        if (!label.isEmpty() && label != name)
            name = i18n::text("app.task_with_label").arg(name, label);
        parts << name;
    }
    return parts.join(i18n::text("app.separator.list"));
}

QString AppController::quitDescription() const
{
    QStringList lines;
    lines << i18n::text("app.quit.title");
    if (hasActiveTasks()) {
        lines << i18n::text("app.quit.tasks_running")
                     .arg(busySummary());
    }
    if (gameRunning()) {
        lines << i18n::text("app.quit.game_running");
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
    // 兼容旧调用：label 是调用方给的展示文本/原始数据，按原样保存，不查表、不翻译。
    return registerCancelableMessage(kind, i18n::Message::raw(label), std::move(cancel));
}

QString AppController::registerCancelableMessage(const QString &kind, const i18n::Message &message,
                                                 std::function<void()> cancel)
{
    const QString id = QStringLiteral("task-%1").arg(++m_taskSequence);
    m_tasks.append(Task{id, kind, message, std::move(cancel)});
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
}

void AppController::showMainWindow()
{
    if (!m_mainWindow)
        return;
    if (m_hiddenByPolicy) {
        m_hiddenByPolicy = false;
        emit hiddenByPolicyChanged();
    }
    m_mainWindow->show();
    m_mainWindow->raise();
    m_mainWindow->requestActivate();
}

void AppController::hideAll()
{
    if (!m_mainWindow || !m_mainWindow->isVisible())
        return;
    // 记住主窗口因策略被隐藏，恢复模式（Restore）时还原它。
    m_hiddenByPolicy = true;
    m_mainWindow->hide();
    emit hiddenByPolicyChanged();
}

void AppController::restoreActive()
{
    // 退出中忽略 Restore：游戏结束/崩溃的迟到信号不得重新显示正在退出的窗口。
    if (m_quitting)
        return;
    if (!m_hiddenByPolicy)
        return;
    showMainWindow();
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

void AppController::retranslate()
{
    // 界面语言切换只刷新文案。
    emit quitTextChanged();
    emit retranslatedChanged();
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
