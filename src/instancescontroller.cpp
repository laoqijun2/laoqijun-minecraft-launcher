#include "instancescontroller.h"

#include "catalog.h"
#include "diagnostics.h"
#include "java.h"
#include "onboarding.h"
#include "versionmeta.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QGuiApplication>
#include <QStandardPaths>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>
#include <QtConcurrentRun>

namespace {

QString nativePath(const QString &path)
{
    return QDir::toNativeSeparators(path);
}

// 启动失败时的恢复建议：按原因给出可行的下一步，不猜测日志里没有的内容（沿用经典 Home）。
QString recoverySuggestion(const QString &reason)
{
    if (reason.contains(QStringLiteral("提前退出")) || reason.contains(QStringLiteral("异常结束")))
        return QStringLiteral("查看日志里的错误行，确认游戏版本与 Java 运行时匹配后重试。");
    if (reason.contains(QStringLiteral("缺失")) || reason.contains(QStringLiteral("找不到")))
        return QStringLiteral("核对游戏目录和 Java 运行时路径，补齐缺少的文件后重新检查。");
    if (reason.contains(QStringLiteral("无法启动 Java")))
        return QStringLiteral("确认 Java 可执行文件仍然存在并且可以运行，然后重试。");
    if (reason.contains(QStringLiteral("继承版本")))
        return QStringLiteral("改选独立的原版实例后再启动。");
    return QStringLiteral("核对游戏目录、Java 运行时和日志后重试。");
}

// 兼容选择的展示行：说明每个可用运行时的实际版本、架构与路径（沿用经典 Home）。
QStringList javaChoiceLines(const QVector<JavaRuntime> &choices)
{
    if (choices.isEmpty()) {
        return { QStringLiteral("可用选择：没有找到兼容的 Java 运行时。"
                               "请先准备匹配游戏版本与本机架构的运行时，填入「Java 运行时」后"
                               "点「指定此 Java」。") };
    }
    QStringList lines{ QStringLiteral("可用选择（在「Java 运行时」中选择后点「指定此 Java」）：") };
    for (const auto &choice : choices)
        lines << QStringLiteral("· %1 — %2").arg(describeJavaRuntime(choice), nativePath(choice.executable));
    return lines;
}

bool sameIdentity(const LaunchIdentity &a, const LaunchIdentity &b)
{
    return a.online == b.online && a.username == b.username && a.uuid == b.uuid
        && a.accessToken == b.accessToken && a.userType == b.userType && a.xuid == b.xuid
        && a.clientId == b.clientId;
}

// 实例列表里展示的加载器：从版本目录的分层描述读取；无法识别时如实显示。
QString instanceLoaderText(const GameInstance &instance)
{
    mcmeta::LayeredVersion layered;
    QString error;
    if (!mcmeta::resolveVersion(instance.versionDirectory, &layered, &error))
        return QStringLiteral("未知");
    // 加载器标签：有加载器版本才显示「加载器 版本」，原版（无加载器层）显示「原版」。
    if (layered.loaderVersion.isEmpty())
        return QStringLiteral("原版");
    return (layered.loaderName + ' ' + layered.loaderVersion).trimmed();
}

// 实例的 Java 说明：指定的运行时优先，否则跟随本轮检查结果并显示上次使用的运行时。
// 规则与经典 Home::refreshInstanceJava 一致；tip 给出要求、目录与选择依据。
QString describeInstanceJava(const GameInstance &chosen, const EffectiveChecks &checks, QString *tip)
{
    JavaRequirement requirement;
    QString error;
    const bool known = readJavaRequirement(chosen.versionDirectory, &requirement, &error);
    QStringList lines{ QStringLiteral("实例：%1").arg(chosen.name),
                      QStringLiteral("版本目录：%1").arg(nativePath(chosen.versionDirectory)) };
    if (known)
        lines << QStringLiteral("游戏要求 Java %1；本机架构 %2").arg(requirement.major).arg(requirement.architecture);
    else
        lines << error;
    QString text;
    if (chosen.hasJavaChoice()) {
        lines << QStringLiteral("指定的运行时：%1").arg(nativePath(chosen.javaChoice));
        if (known) {
            auto verification = verifyJavaRuntime(chosen.javaChoice, requirement);
            // 关闭 Java 版本兼容性验证时只跳过版本不符，架构与可执行文件仍必须有效。
            const bool versionSkipped = !checks.verifyJava
                && verification.problem == JavaProblem::VersionMismatch;
            if (versionSkipped) {
                verification.ok = true;
                verification.problem = JavaProblem::None;
                lines << QStringLiteral("已按设置跳过 Java 版本兼容性校验");
            }
            text = verification.ok
                ? QStringLiteral("实例 Java：%1 · 已指定").arg(describeJavaRuntime(verification.runtime))
                : QStringLiteral("实例 Java：指定的运行时不可用——%1").arg(verification.message);
        } else {
            text = QStringLiteral("实例 Java：已指定 %1（无法核对游戏要求）").arg(nativePath(chosen.javaChoice));
        }
    } else {
        if (!chosen.javaExecutable.isEmpty())
            lines << QStringLiteral("上次使用的运行时：%1").arg(nativePath(chosen.javaExecutable));
        const auto effective = QFileInfo(chosen.javaExecutable).isFile()
            ? inspectJava(chosen.javaExecutable)
            : JavaRuntime{};
        text = effective.isValid()
            ? QStringLiteral("实例 Java：跟随检查结果 · 上次使用 %1").arg(describeJavaRuntime(effective))
            : QStringLiteral("实例 Java：跟随检查结果");
    }
    if (tip) *tip = lines.join('\n');
    return text;
}

bool samePath(const QString &a, const QString &b)
{
    const auto left = QDir::fromNativeSeparators(a.trimmed());
    const auto right = QDir::fromNativeSeparators(b.trimmed());
    if (left.size() == 0 || right.size() == 0) return left == right;
    const QFileInfo leftInfo(left), rightInfo(right);
    const auto leftCanonical = leftInfo.canonicalFilePath();
    const auto rightCanonical = rightInfo.canonicalFilePath();
    if (leftCanonical.size() > 0 && rightCanonical.size() > 0) return leftCanonical == rightCanonical;
    return leftInfo.absoluteFilePath() == rightInfo.absoluteFilePath();
}

// 把「Java 目录」与「java 可执行文件」统一成可执行文件路径再比较：
// check 报告的 javaExecutable 是可执行文件，而设置里的 Java 路径可能是运行时目录。
QString normalizeJavaPath(const QString &path)
{
    const auto raw = QDir::fromNativeSeparators(path.trimmed());
    if (raw.size() == 0) return {};
    const QFileInfo info(raw);
    if (info.isDir()) {
        QString executable = info.absoluteFilePath() + QStringLiteral("/bin/java");
#ifdef Q_OS_WIN
        executable += QStringLiteral(".exe");
#endif
        return executable;
    }
    return info.absoluteFilePath();
}

bool sameJavaPath(const QString &a, const QString &b)
{
    return samePath(normalizeJavaPath(a), normalizeJavaPath(b));
}

bool boolFromVariant(const QVariant &value, bool fallback)
{
    if (!value.isValid()) return fallback;
    if (value.typeId() == QMetaType::Bool) return value.toBool();
    if (value.typeId() == QMetaType::Int || value.typeId() == QMetaType::LongLong
        || value.typeId() == QMetaType::UInt || value.typeId() == QMetaType::Double)
        return value.toInt() != 0;
    if (value.typeId() == QMetaType::QString) {
        const auto text = value.toString().trimmed().toLower();
        if (text == QStringLiteral("false") || text == QStringLiteral("0")
            || text == QStringLiteral("no") || text == QStringLiteral("off"))
            return false;
        if (text == QStringLiteral("true") || text == QStringLiteral("1")
            || text == QStringLiteral("yes") || text == QStringLiteral("on"))
            return true;
        return fallback;
    }
    return value.toBool();
}

QString defaultInstanceName(const Readiness &report)
{
    if (report.loaderVersion.isEmpty()) return report.version;
    return QStringLiteral("%1 %2 %3").arg(report.version, report.loaderName, report.loaderVersion);
}

} // namespace

// ---- InstancesModel ----

InstancesModel::InstancesModel(QObject *parent) : QAbstractListModel(parent) {}

int InstancesModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(m_rows.size());
}

QVariant InstancesModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size()) return {};
    const auto &row = m_rows.at(index.row());
    switch (role) {
    case IdRole: return row.instance.id;
    case NameRole: return row.instance.name;
    case GameVersionRole: return row.instance.gameVersion;
    case LoaderTextRole: return row.loaderText;
    case JavaTextRole: return row.javaText;
    case JavaTipRole: return row.javaTip;
    case ReadyStateRole: return row.readyState;
    case ReadyTextRole: return row.readyText;
    case ProblemCountRole: return row.problemCount;
    case SelectedRole: return row.selected;
    case DirectoryRole: return row.instance.directory;
    case VersionDirectoryRole: return row.instance.versionDirectory;
    case HasJavaChoiceRole: return row.instance.hasJavaChoice();
    case GroupNameRole: return row.instance.group;
    case InstanceIconRole: return row.instance.icon;
    default: return {};
    }
}

QHash<int, QByteArray> InstancesModel::roleNames() const
{
    return { {IdRole, "instanceId"}, {NameRole, "name"}, {GameVersionRole, "gameVersion"},
             {LoaderTextRole, "loaderText"}, {JavaTextRole, "javaText"},
             {JavaTipRole, "javaTip"}, {ReadyStateRole, "readyState"},
             {ReadyTextRole, "readyText"}, {ProblemCountRole, "problemCount"},
             {SelectedRole, "selected"}, {DirectoryRole, "directory"},
             {VersionDirectoryRole, "versionDirectory"}, {HasJavaChoiceRole, "hasJavaChoice"},
             {GroupNameRole, "groupName"}, {InstanceIconRole, "instanceIcon"} };
}

void InstancesModel::setRows(const QList<InstanceView> &rows)
{
    // 只有实例集合或 ID 顺序真正变化（新建、删除、重排）时才重置模型；
    // 同一 ID 序列只更新变化的行与角色，避免点击后 delegate 及点击对象被销毁。
    bool sameIdSequence = rows.size() == m_rows.size();
    for (int row = 0; sameIdSequence && row < rows.size(); ++row)
        sameIdSequence = rows.at(row).instance.id == m_rows.at(row).instance.id;
    if (!sameIdSequence) {
        beginResetModel();
        m_rows = rows;
        endResetModel();
        return;
    }
    QVector<QVector<int>> roleChanges(rows.size());
    for (int row = 0; row < rows.size(); ++row) {
        const auto &before = m_rows.at(row);
        const auto &after = rows.at(row);
        auto &roles = roleChanges[row];
        if (before.instance.name != after.instance.name) roles << NameRole;
        if (before.instance.gameVersion != after.instance.gameVersion) roles << GameVersionRole;
        if (before.loaderText != after.loaderText) roles << LoaderTextRole;
        if (before.javaText != after.javaText) roles << JavaTextRole;
        if (before.javaTip != after.javaTip) roles << JavaTipRole;
        if (before.readyState != after.readyState) roles << ReadyStateRole;
        if (before.readyText != after.readyText) roles << ReadyTextRole;
        if (before.problemCount != after.problemCount) roles << ProblemCountRole;
        if (before.selected != after.selected) roles << SelectedRole;
        if (before.instance.directory != after.instance.directory) roles << DirectoryRole;
        if (before.instance.versionDirectory != after.instance.versionDirectory) roles << VersionDirectoryRole;
        if (before.instance.hasJavaChoice() != after.instance.hasJavaChoice()) roles << HasJavaChoiceRole;
        if (before.instance.group != after.instance.group) roles << GroupNameRole;
        if (before.instance.icon != after.instance.icon) roles << InstanceIconRole;
    }
    m_rows = rows;
    for (int row = 0; row < rows.size(); ++row) {
        if (!roleChanges.at(row).isEmpty())
            emit dataChanged(index(row), index(row), roleChanges.at(row));
    }
}

// 两次启动使用的版本组件是否等价（不含 javaExecutable：实例 Java 由现有检查与
// 启动路径单独核对）。准备完成时用它复核启动开始时的方案是否仍成立。
bool sameRuntimePlan(const components::Plan &a, const components::Plan &b)
{
    if (a.versionDirectory != b.versionDirectory || a.minecraft != b.minecraft
        || a.loader != b.loader || a.loaderVersion != b.loaderVersion
        || a.optiFine != b.optiFine || a.lwjgl != b.lwjgl
        || a.replacement != b.replacement || a.replacementName != b.replacementName
        || a.replacementEnabled != b.replacementEnabled
        || a.disabledLoader != b.disabledLoader
        || a.disabledLoaderVersion != b.disabledLoaderVersion
        || a.disabledOptiFine != b.disabledOptiFine
        || a.optiFineMod != b.optiFineMod || a.optiFineHash != b.optiFineHash)
        return false;
    return a.patches == b.patches;
}

// ---- InstancesController ----

InstancesController::InstancesController(const InstancesControllerOptions &options, QObject *parent)
    : QObject(parent)
    , m_store(options.instancesFile, options.instancesRoot)
    , m_windowSettings(options.windowSettingsFile)
    , m_launcher(std::make_unique<GameLauncher>())
{
    m_javaRoot = options.javaRoot;
    m_autoCheckOnRestore = options.autoCheckOnRestore;
    m_javaPath = options.javaPath;
    m_windowSettingsPath = m_windowSettings.filePath();
    m_windowPolicy.setPreference(m_windowSettings.preference());
    // 窗口意图接缝：完全退出前先把运行中的游戏交给系统，再交给应用执行窗口动作。
    m_windowPolicy.setIntentHandler([this](WindowIntent intent) {
        if (intent == WindowIntent::Quit) detachGame();
        if (m_windowIntentHandler) m_windowIntentHandler(intent);
    });
    m_pool = new QThreadPool(this);
    m_pool->setMaxThreadCount(1);

    m_identity = LaunchIdentity{};
    m_identity.username = QStringLiteral("Player");
    m_identity.online = false;

    if (options.readOnboardingJava) {
        const auto setup = loadOnboardingSettings();
        m_onboardingJavaPath = setup.javaPath;
        if (m_javaPath.trimmed().isEmpty()) {
            if (!m_onboardingJavaPath.trimmed().isEmpty())
                m_javaPath = m_onboardingJavaPath;
            else {
                const auto systemJava = QStandardPaths::findExecutable(QStringLiteral("java"));
                if (!systemJava.isEmpty()) m_javaPath = systemJava;
            }
        }
    }

    connect(&m_watcher, &QFutureWatcher<Readiness>::finished, this, &InstancesController::showReport);
    connect(&m_launchWatcher, &QFutureWatcher<LaunchPreparation>::finished, this,
            &InstancesController::launchPreparationFinished);
    connect(&m_versionWatcher, &QFutureWatcher<Catalog>::finished, this,
            &InstancesController::versionRefreshFinished);
    connect(m_launcher.get(), &GameLauncher::phaseChanged, this, &InstancesController::showPhase);

    // 全局检查开关（checks.json）变化时立即重新核对：无需依赖首页手动检查入口。
    m_globalChecks = loadGlobalChecks();
    m_checksWatcher = new QFileSystemWatcher(this);
    connect(m_checksWatcher, &QFileSystemWatcher::fileChanged, this, [this] {
        watchChecksFile();
        revalidateCheckSettings();
    });
    connect(m_checksWatcher, &QFileSystemWatcher::directoryChanged, this, [this] {
        watchChecksFile();
        revalidateCheckSettings();
    });
    watchChecksFile();

    refresh();
}

InstancesController::~InstancesController()
{
    m_destroying = true;
    // 析构期间不再接收启动阶段或后台准备的回调；先断开再取消，避免写入正在销毁的成员。
    if (m_checksWatcher) m_checksWatcher->disconnect(this);
    disconnect(m_launcher.get(), nullptr, this, nullptr);
    disconnect(&m_watcher, nullptr, this, nullptr);
    disconnect(&m_launchWatcher, nullptr, this, nullptr);
    disconnect(&m_versionWatcher, nullptr, this, nullptr);
    if (m_launchCancel) m_launchCancel->cancel();
    m_watcher.cancel();
    m_versionWatcher.cancel();
    if (m_pool) {
        m_pool->clear();
        m_pool->waitForDone(5000);
    }
}

// ---- 接缝 ----

void InstancesController::setReadinessCheck(ReadinessCheck check)
{
    m_readinessCheck = std::move(check);
}

void InstancesController::setOptionsReadinessCheck(OptionsReadinessCheck check)
{
    m_optionsReadinessCheck = std::move(check);
}

void InstancesController::setReportHandler(std::function<void(const Readiness &)> handler)
{
    m_reportHandler = std::move(handler);
}

void InstancesController::setLaunchPreparation(LaunchPrepare prepare)
{
    m_launchPrepare = std::move(prepare);
}

void InstancesController::setIdentityProvider(std::function<LaunchIdentity()> provider)
{
    m_identityProvider = std::move(provider);
    refreshIdentity();
}

void InstancesController::setComponentBusyCheck(std::function<bool(const QString &)> check)
{
    m_componentBusyCheck = std::move(check);
    emit launchAvailabilityChanged();
}

bool InstancesController::componentBusyFor(const QString &id) const
{
    if (id.size() == 0 || !m_componentBusyCheck) return false;
    return m_componentBusyCheck(id);
}

void InstancesController::setWindowIntentHandler(std::function<void(WindowIntent)> handler)
{
    m_windowIntentHandler = std::move(handler);
}

void InstancesController::setClipboardHandler(std::function<void(const QString &text)> handler)
{
    m_clipboardHandler = std::move(handler);
}

void InstancesController::setOpenFolderHandler(std::function<bool(const QString &directory)> handler)
{
    m_openFolderHandler = std::move(handler);
}

void InstancesController::setCatalogSetup(const CatalogSetup &setup)
{
    m_catalogSetup = setup;
}

void InstancesController::setCancelableRegistry(CancelableRegistrar registrar, CancelableRemover remover)
{
    m_cancelableRegistrar = std::move(registrar);
    m_cancelableRemover = std::move(remover);
}

void InstancesController::registerTask(const QString &slot, const QString &kind, const QString &label,
                                       std::function<void()> cancel)
{
    if (!m_cancelableRegistrar) return;
    if (!m_taskIds.value(slot).isEmpty()) unregisterTask(slot);
    m_taskIds.insert(slot, m_cancelableRegistrar(kind, label, std::move(cancel)));
}

void InstancesController::unregisterTask(const QString &slot)
{
    const QString id = m_taskIds.take(slot);
    if (!id.isEmpty() && m_cancelableRemover) m_cancelableRemover(id);
}

// ---- 属性读取 ----

int InstancesController::currentInstanceIndex() const
{
    const auto rows = m_model.rows();
    for (int index = 0; index < rows.size(); ++index) {
        if (rows.at(index).selected) return index;
    }
    return -1;
}

QString InstancesController::instanceIdAt(int row) const
{
    const auto rows = m_model.rows();
    return row >= 0 && row < rows.size() ? rows.at(row).instance.id : QString();
}

QString InstancesController::versionChoiceAt(int row) const
{
    return row >= 0 && row < m_versionChoices.size() ? m_versionChoices.at(row) : QString();
}

QString InstancesController::currentInstanceId() const
{
    return m_store.selected().id;
}

QString InstancesController::currentInstanceName() const
{
    return m_store.selected().name;
}

QString InstancesController::currentInstanceGameVersion() const
{
    return m_store.selected().gameVersion;
}

QString InstancesController::currentInstanceLoaderText() const
{
    const auto chosen = m_store.selected();
    if (!chosen.isValid()) return {};
    if (!m_report.versionDirectory.isEmpty() && chosen.versionDirectory == m_report.versionDirectory)
        return reportLoaderText();
    return instanceLoaderText(chosen);
}

QString InstancesController::currentInstanceDirectory() const
{
    return m_store.selected().directory;
}

QString InstancesController::currentInstanceVersionDirectory() const
{
    return m_store.selected().versionDirectory;
}

QString InstancesController::effectiveJavaPath() const
{
    const auto typed = m_javaPath.trimmed();
    if (!typed.isEmpty()) return QDir::fromNativeSeparators(typed);
    if (!m_onboardingJavaPath.trimmed().isEmpty())
        return QDir::fromNativeSeparators(m_onboardingJavaPath.trimmed());
    return QStandardPaths::findExecutable(QStringLiteral("java"));
}

QString InstancesController::effectiveJavaExecutable() const
{
    // 检查通过时用核对过的可执行文件；否则按当前 Java 字段（或自动检测结果）解析。
    if (!m_report.javaExecutable.isEmpty()) return m_report.javaExecutable;
    const auto path = m_javaPath.trimmed().isEmpty() ? m_javaPath.trimmed() : effectiveJavaPath();
    if (path.isEmpty()) return {};
    const QFileInfo selection(QDir::fromNativeSeparators(path));
    if (selection.isDir()) {
        QString executable = selection.absoluteFilePath() + QStringLiteral("/bin/java");
#ifdef Q_OS_WIN
        executable += QStringLiteral(".exe");
#endif
        return executable;
    }
    return selection.absoluteFilePath();
}

QString InstancesController::reportSummary() const
{
    QStringList info;
    if (!m_report.version.isEmpty()) info << QStringLiteral("Minecraft ") + m_report.version;
    if (!m_report.loaderVersion.isEmpty())
        info << m_report.loaderName + ' ' + m_report.loaderVersion;
    if (!m_report.javaVersion.isEmpty()) info << reportJavaText();
    return info.join(QStringLiteral("   ·   "));
}

QString InstancesController::reportLoaderText() const
{
    if (m_report.version.isEmpty()) return {};
    if (!m_report.loaderVersion.isEmpty()) return m_report.loaderName + ' ' + m_report.loaderVersion;
    return QStringLiteral("原版");
}

QString InstancesController::reportJavaText() const
{
    if (m_report.javaVersion.isEmpty()) return {};
    if (m_report.javaArchitecture.isEmpty())
        return QStringLiteral("Java %1（架构未核验）").arg(m_report.javaVersion);
    return QStringLiteral("Java %1（%2）").arg(m_report.javaVersion, m_report.javaArchitecture);
}

bool InstancesController::running() const
{
    return m_launcher && m_launcher->running();
}

bool InstancesController::gameRunning() const
{
    return running();
}

bool InstancesController::canLaunch() const
{
    if (!ready() || m_launchSuppressed || m_launchPreparing || m_checking) return false;
    if (running()) return false;
    if (componentBusyFor(currentInstanceId())) return false;
    return m_launchState == QStringLiteral("idle") || m_launchState == QStringLiteral("failed");
}

bool InstancesController::canCheck() const
{
    if (m_checking || m_launchPreparing || running()) return false;
    return m_launchState != QStringLiteral("preparing") && m_launchState != QStringLiteral("running");
}

QString InstancesController::identitySummary() const
{
    if (m_identity.online) {
        return m_identity.username.trimmed().isEmpty()
            ? QStringLiteral("微软账号（未登录）")
            : QStringLiteral("微软账号 %1").arg(m_identity.username);
    }
    return m_identity.username.trimmed().isEmpty()
        ? QStringLiteral("未选择账号")
        : QStringLiteral("离线玩家 %1").arg(m_identity.username);
}

int InstancesController::windowPreference() const
{
    return int(m_windowPolicy.preference());
}

QString InstancesController::windowPreferenceText() const
{
    switch (m_windowPolicy.preference()) {
    case WindowPreference::Keep: return QStringLiteral("保持原样");
    case WindowPreference::HideUntilExit: return QStringLiteral("启动成功后隐藏，游戏结束后恢复");
    case WindowPreference::QuitOnSuccess: return QStringLiteral("启动成功后完全退出启动器");
    }
    return {};
}

QString InstancesController::windowPreferenceHint() const
{
    switch (m_windowPolicy.preference()) {
    case WindowPreference::Keep: return QStringLiteral("窗口保持原样；关闭游戏后可再次启动。");
    case WindowPreference::HideUntilExit: return QStringLiteral("启动器窗口将隐藏，游戏结束或崩溃后恢复。");
    case WindowPreference::QuitOnSuccess: return QStringLiteral("启动器将完全退出，游戏独立继续运行。");
    }
    return {};
}

QString InstancesController::diagnosticsText() const
{
    // 显示与复制使用同一份文本，并且都经过脱敏。
    // 启动失败报告优先；检查问题（经典 Home 的检查详情）在没有启动失败报告时也进入诊断，
    // 这样首页的「问题与诊断」只有一份可复制的脱敏文本。
    const auto stageLog = diagnostics::recentText();
    const auto report = m_failureReport.isEmpty() ? m_issues : m_failureReport;
    const auto base = redactSecrets(report.join('\n'));
    if (stageLog.isEmpty()) return base;
    return base.isEmpty() ? stageLog : base + QStringLiteral("\n\n阶段诊断：\n") + stageLog;
}

QString InstancesController::managedJavaRoot() const
{
    return m_javaRoot.isEmpty() ? defaultJavaRoot() : m_javaRoot;
}

QVector<JavaRuntime> InstancesController::compatibleChoicesFor(const GameInstance &chosen,
                                                               const JavaRequirement &requirement) const
{
    // 只从本轮或上次检查通过的 Java 与启动器管理的运行时里找兼容项（沿用经典 Home）。
    return compatibleJavaRuntimes(managedJavaRoot(),
                                  {m_report.javaExecutable, m_lastCheckedJava, chosen.javaExecutable},
                                  requirement);
}

QVariantList InstancesController::choiceList(const QVector<JavaRuntime> &choices) const
{
    QVariantList list;
    for (const auto &choice : choices) {
        QVariantMap item;
        item.insert(QStringLiteral("title"), describeJavaRuntime(choice));
        item.insert(QStringLiteral("executable"), choice.executable);
        item.insert(QStringLiteral("path"), nativePath(choice.executable));
        item.insert(QStringLiteral("architecture"), choice.architecture);
        list << item;
    }
    return list;
}

// ---- 状态与模型维护 ----

void InstancesController::setStatus(const QString &text)
{
    if (m_statusText == text) return;
    m_statusText = text;
    emit statusChanged();
}

void InstancesController::setBadge(const QString &text, int level)
{
    m_badgeText = text;
    m_badgeLevel = level;
    emit statusChanged();
}

void InstancesController::setActionError(const QString &text)
{
    if (m_actionError == text) return;
    m_actionError = text;
    emit actionErrorChanged();
}

void InstancesController::failAction(const QString &message)
{
    setActionError(message);
    setStatus(message);
}

void InstancesController::restoreBadge()
{
    if (m_checking) { m_badgeText = QStringLiteral("检查中"); m_badgeLevel = 0; }
    else if (m_report.ready()) { m_badgeText = QStringLiteral("文件检查通过"); m_badgeLevel = 1; }
    else if (!m_report.versionDirectory.isEmpty() || !m_report.issues.isEmpty()) {
        m_badgeText = QStringLiteral("需要处理"); m_badgeLevel = 2;
    } else { m_badgeText = QStringLiteral("等待检查"); m_badgeLevel = 0; }
    emit statusChanged();
}

void InstancesController::refreshModel()
{
    m_model.setRows(buildRows());
}

void InstancesController::publishInstances()
{
    refreshModel();
    emit instancesChanged();
    emit currentInstanceChanged();
}

QList<InstanceView> InstancesController::buildRows() const
{
    QList<InstanceView> rows;
    const auto selectedId = m_store.selected().id;
    const auto gameAbs = m_gamePath.trimmed().isEmpty()
        ? QString()
        : QFileInfo(QDir::fromNativeSeparators(m_gamePath.trimmed())).absoluteFilePath();
    for (const auto &item : m_store.instances()) {
        InstanceView view;
        view.instance = item;
        view.selected = !selectedId.isEmpty() && item.id == selectedId;
        view.loaderText = instanceLoaderText(item);
        const auto checks = effectiveChecksFor(item);
        view.javaText = describeInstanceJava(item, checks, &view.javaTip);
        // 报告按「版本 + 有效检查开关 + 启动用 Java」对应实例：同版多实例不会互相串用就绪状态。
        const bool matchReport = reportMatchesInstance(item);
        const bool checkingThis = m_checking
            && (m_checkInstanceId.size() > 0 ? item.id == m_checkInstanceId
                : (m_checkVersionDirectory.size() > 0 ? item.versionDirectory == m_checkVersionDirectory
                   : (!gameAbs.isEmpty() && gameAbs == item.versionDirectory)));
        view.problemCount = matchReport ? m_report.issues.size() : 0;
        if (checkingThis) {
            view.readyState = QStringLiteral("checking");
            view.readyText = QStringLiteral("检查中");
        } else if (matchReport) {
            const bool ready = m_report.issues.isEmpty() && m_report.version.size() > 0;
            view.readyState = ready ? QStringLiteral("ready") : QStringLiteral("problem");
            view.readyText = ready ? QStringLiteral("就绪") : QStringLiteral("需处理");
        } else {
            view.readyState = QStringLiteral("unchecked");
            view.readyText = QStringLiteral("待检查");
        }
        rows << view;
    }
    return rows;
}

void InstancesController::refreshInstanceJava(bool clearChoices)
{
    if (clearChoices) m_javaChoices.clear();
    const auto chosen = m_store.selected();
    if (!chosen.isValid()) {
        m_currentJavaText = QStringLiteral("实例 Java：尚未选择游戏实例");
        m_currentJavaTip.clear();
        m_currentHasJavaChoice = false;
        m_canAssignJava = false;
        m_canFollowJava = false;
        emit currentInstanceChanged();
        return;
    }
    QString tip;
    m_currentJavaText = describeInstanceJava(chosen, effectiveChecksFor(chosen), &tip);
    m_currentJavaTip = tip;
    m_currentHasJavaChoice = chosen.hasJavaChoice();
    m_canFollowJava = chosen.hasJavaChoice();
    m_canAssignJava = !m_javaPath.trimmed().isEmpty();
    emit currentInstanceChanged();
}

// ---- 有效检查设置与报告适用性 ----

EffectiveChecks InstancesController::effectiveChecksFor(const GameInstance &item) const
{
    return effectiveChecks(item.useGlobalChecks, item.verifyGame, item.verifyJava, m_globalChecks);
}

EffectiveChecks InstancesController::globalChecksEffective() const
{
    return EffectiveChecks{m_globalChecks.verifyGame, m_globalChecks.verifyJava};
}

QString InstancesController::launchJavaFor(const GameInstance &item) const
{
    // 与启动一致：实例指定的运行时优先；否则用实例上次可用运行时；否则当前 Java 字段/自动检测。
    if (item.hasJavaChoice()) return QDir::fromNativeSeparators(item.javaChoice);
    if (QFileInfo(item.javaExecutable).isFile()) return QDir::fromNativeSeparators(item.javaExecutable);
    return effectiveJavaPath();
}

bool InstancesController::reportMatchesInstance(const GameInstance &item) const
{
    if (m_report.versionDirectory.size() == 0) return false;
    const QFileInfo itemVersion(item.versionDirectory), reportVersion(m_report.versionDirectory);
    if (itemVersion.absoluteFilePath() != reportVersion.absoluteFilePath()) return false;
    // 同版多实例不能串：只有有效检查开关与启动用 Java 都与报告一致时，结果才算这个实例的。
    if (effectiveChecksFor(item) != m_reportOptions) return false;
    return sameJavaPath(launchJavaFor(item), m_reportJavaPath);
}

bool InstancesController::reportMatchesUnbound() const
{
    if (m_report.versionDirectory.size() == 0) return false;
    const auto game = m_gamePath.trimmed();
    if (game.size() == 0) return false;
    const QFileInfo gameInfo(QDir::fromNativeSeparators(game)), reportVersion(m_report.versionDirectory);
    if (gameInfo.absoluteFilePath() != reportVersion.absoluteFilePath()) return false;
    if (globalChecksEffective() != m_reportOptions) return false;
    return sameJavaPath(effectiveJavaPath(), m_reportJavaPath);
}

bool InstancesController::reportFresh() const
{
    if (m_report.versionDirectory.size() == 0) return false;
    const auto selected = m_store.selected();
    if (selected.isValid()) return reportMatchesInstance(selected);
    return reportMatchesUnbound();
}

bool InstancesController::launchTargetIsCurrent(const GameInstance &item) const
{
    const auto selected = m_store.selected();
    if (selected.isValid()) return selected.id == item.id;
    const auto game = m_gamePath.trimmed();
    if (game.size() == 0) return false;
    return QFileInfo(QDir::fromNativeSeparators(game)).absoluteFilePath()
        == QFileInfo(item.versionDirectory).absoluteFilePath();
}

void InstancesController::reloadGlobalChecks()
{
    m_globalChecks = loadGlobalChecks();
    watchChecksFile();
}

void InstancesController::watchChecksFile()
{
    if (!m_checksWatcher || m_destroying) return;
    const auto file = globalChecksPath();
    const QFileInfo info(file);
    const auto dir = info.absolutePath();
    if (QFileInfo::exists(file) && !m_checksWatcher->files().contains(file))
        m_checksWatcher->addPath(file);
    if (QDir(dir).exists() && !m_checksWatcher->directories().contains(dir))
        m_checksWatcher->addPath(dir);
}

void InstancesController::invalidateStaleReport()
{
    if (m_report.versionDirectory.size() == 0 && m_report.version.size() == 0
        && m_report.issues.size() == 0)
        return;
    m_store.load();
    if (reportFresh()) return;
    resetReport();
    m_badgeText = QStringLiteral("等待检查");
    m_badgeLevel = 0;
    m_statusText = QStringLiteral("检查设置或实例 Java 已变化，原检查结果已失效；"
                                  "请重新检查，或直接启动实例（启动时会按新设置检查）。");
    emit statusChanged();
    emit launchAvailabilityChanged();
}

void InstancesController::revalidateCheckSettings()
{
    if (m_destroying) return;
    reloadGlobalChecks();
    // 旧 launch() 依赖当时检查报告：检查设置变化使报告失效时同样取消准备。
    if (m_launchPreparing && !m_launchDirect && m_runningInstanceId.size() > 0) {
        m_store.load();
        const auto target = m_store.instance(m_runningInstanceId);
        if (!target.isValid() || !reportMatchesInstance(target))
            cancelPendingLaunch(QStringLiteral("检查设置已变化，已取消刚才的启动准备。"));
    }
    // 正在进行的直接启动准备：目标设置或 Java 变化时取消，绝不用失效的检查/准备结果启动。
    if (m_launchPreparing && m_launchDirect && m_runningInstanceId.size() > 0) {
        m_store.load();
        const auto target = m_store.instance(m_runningInstanceId);
        bool changed = !target.isValid();
        if (!changed) {
            changed = effectiveChecksFor(target) != m_launchCheckOptions
                || !sameJavaPath(launchJavaFor(target), m_launchCheckJava);
        }
        if (changed)
            cancelPendingLaunch(QStringLiteral("检查设置或实例 Java 已变化，已取消刚才的启动准备。"));
    }
    // 正在进行的检查：上下文或开关变化时取消；迟到结果同样会被 showReport 丢弃。
    if (m_checking) {
        m_store.load();
        bool changed = false;
        if (m_checkInstanceId.size() > 0) {
            const auto target = m_store.instance(m_checkInstanceId);
            changed = !target.isValid() || effectiveChecksFor(target) != m_checkOptions
                || !sameJavaPath(launchJavaFor(target), m_checkJavaPath);
        } else {
            changed = globalChecksEffective() != m_checkOptions
                || !sameJavaPath(effectiveJavaPath(), m_checkJavaPath);
        }
        if (changed) cancelCheck();
    }
    invalidateStaleReport();
}

// ---- 刷新与检查 ----

void InstancesController::refresh()
{
    reloadGlobalChecks();
    watchChecksFile();
    m_store.load();
    reloadWindowPreference();
    refreshIdentity();

    // 上次选择恢复：与经典 Home 一样，只在本地有效时自动使用；失效时说明原因并交给玩家重新选择。
    if (m_gamePath.trimmed().isEmpty()) {
        const auto restored = m_store.selected();
        if (restored.isValid()) {
            m_restorePending = false;
            if (!QFileInfo(restored.versionDirectory).isDir()) {
                m_badgeText = QStringLiteral("需要处理");
                m_badgeLevel = 2;
                m_statusText = QStringLiteral("上次选择的实例「%1」对应的游戏版本目录已不存在（%2）。"
                                              "请重新选择游戏目录，或重新检查后为它建立实例。")
                                   .arg(restored.name, nativePath(restored.versionDirectory));
                emit statusChanged();
            } else {
                m_gamePath = restored.versionDirectory;
                emit gamePathChanged();
                if (QFileInfo(restored.javaExecutable).isFile()) {
                    m_javaPath = restored.javaExecutable;
                    emit javaPathChanged();
                }
                m_badgeText = QStringLiteral("恢复上次实例");
                m_badgeLevel = 0;
                m_statusText = QStringLiteral("已恢复上次的实例「%1」，正在核对本地文件；"
                                              "可直接改选其他实例或账号。")
                                   .arg(restored.name);
                emit statusChanged();
                if (m_autoCheckOnRestore) {
                    m_restorePending = true;
                    QTimer::singleShot(0, this, [this] {
                        if (!m_restorePending || m_destroying) return;
                        m_restorePending = false;
                        beginCheck(true);
                    });
                }
            }
        }
    }
    publishInstances();
    refreshInstanceJava();
    emit launchAvailabilityChanged();
}

void InstancesController::selectInstanceForVersion(const QString &versionDirectory)
{
    const auto current = m_store.selected();
    if (current.isValid() && current.versionDirectory == versionDirectory) return;
    for (const auto &saved : m_store.instances()) {
        if (saved.versionDirectory != versionDirectory) continue;
        if (!m_store.select(saved.id)) return;
        refreshModel();
        refreshInstanceJava();
        emit instancesChanged();
        emit currentInstanceChanged();
        return;
    }
}

void InstancesController::noteSelectionChange(const QString &launchCancelReason)
{
    // 旧 launch() 依赖当前选择，选择变化必须取消准备；launchInstance(id) 以 id 固定目标，
    // 改选其他实例不能取消它，也不能把它的结果算到新选择的实例上（由 id 与设置复核保证）。
    if (!m_launchDirect) {
        cancelPendingLaunch(launchCancelReason.isEmpty()
                                ? launchCancelReason
                                : QStringLiteral("选择或身份已变化，已取消刚才的启动准备。"));
    }
    ++m_selectionEpoch;
    m_restorePending = false;
    resetReport();
    if (m_launchState == QStringLiteral("failed")) {
        m_launchState = QStringLiteral("idle");
        m_launchPhaseText.clear();
        m_launchDetail.clear();
        m_launchFailureReason.clear();
        m_launchSuggestion.clear();
        m_launchLogExcerpt.clear();
        emit launchChanged();
    }
    emit launchAvailabilityChanged();
}

void InstancesController::resetReport()
{
    m_report = Readiness{};
    m_reportOptions = EffectiveChecks{};
    m_reportJavaPath.clear();
    m_issues.clear();
    m_failureReport.clear();
    m_versionChoices.clear();
    m_reportNotes.clear();
    m_badgeText = QStringLiteral("等待检查");
    m_badgeLevel = 0;
    m_statusText = QStringLiteral("检查不会修改文件，也不会启动游戏。");
    refreshModel();
    emit reportChanged();
    emit statusChanged();
    emit diagnosticsChanged();
    emit instancesChanged();
    emit currentInstanceChanged();
}

void InstancesController::setGamePath(const QString &path)
{
    if (path == m_gamePath) return;
    m_gamePath = path;
    noteSelectionChange();
    emit gamePathChanged();
    emit launchAvailabilityChanged();
}

void InstancesController::setJavaPath(const QString &path)
{
    if (path == m_javaPath) return;
    m_javaPath = path;
    noteSelectionChange();
    emit javaPathChanged();
    refreshInstanceJava();
    emit launchAvailabilityChanged();
}

void InstancesController::chooseVersion(const QString &versionDirectory)
{
    if (versionDirectory.isEmpty()) return;
    setGamePath(QDir::fromNativeSeparators(versionDirectory));
    startCheck();
}

void InstancesController::startCheck()
{
    if (m_checking) {
        cancelCheck();
        return;
    }
    cancelPendingLaunch(QStringLiteral("开始检查前已取消刚才的启动准备。"));
    reloadGlobalChecks();
    m_store.load();
    const auto gamePath = m_gamePath.trimmed();
    if (gamePath.isEmpty()) {
        setStatus(QStringLiteral("请先选择游戏目录。"));
        return;
    }
    const auto selected = m_store.selected();
    const bool bound = selected.isValid()
        && QFileInfo(selected.versionDirectory).absoluteFilePath()
            == QFileInfo(QDir::fromNativeSeparators(gamePath)).absoluteFilePath();
    const auto checkJava = bound ? launchJavaFor(selected) : effectiveJavaPath();
    if (checkJava.isEmpty()) {
        setStatus(QStringLiteral("请先选择 Java 运行时。"));
        return;
    }
    resetReport();
    m_checking = true;
    m_checkCancelled = false;
    m_badgeText = QStringLiteral("检查中");
    m_badgeLevel = 0;
    m_statusText = QStringLiteral("正在检查本地文件…");
    emit statusChanged();
    emit checkChanged();
    emit launchAvailabilityChanged();
    beginCheck(false);
}

void InstancesController::beginCheck(bool automatic)
{
    reloadGlobalChecks();
    m_store.load();
    const auto gamePath = m_gamePath.trimmed();
    const auto selected = m_store.selected();
    const auto gameAbs = gamePath.size() == 0
        ? QString()
        : QFileInfo(QDir::fromNativeSeparators(gamePath)).absoluteFilePath();
    const bool bound = selected.isValid() && gameAbs.size() > 0
        && QFileInfo(selected.versionDirectory).absoluteFilePath() == gameAbs;
    // 绑定当前实例时使用它的有效检查开关与启动用 Java；否则只看全局开关与当前 Java 字段。
    const auto javaPath = bound ? launchJavaFor(selected) : effectiveJavaPath();
    if (gamePath.size() == 0 || javaPath.size() == 0) {
        if (automatic) setStatus(QStringLiteral("请先选择游戏目录和 Java 运行时。"));
        return;
    }
    m_checkInstanceId = bound ? selected.id : QString();
    m_checkVersionDirectory = gameAbs;
    m_checkOptions = bound ? effectiveChecksFor(selected) : globalChecksEffective();
    m_checkJavaPath = javaPath;
    m_automaticCheck = automatic;
    m_checkEpoch = m_selectionEpoch;
    m_checking = true;
    m_checkCancelled = false;
    if (automatic) {
        m_badgeText = QStringLiteral("检查中");
        m_badgeLevel = 0;
        emit statusChanged();
    }
    refreshModel();
    emit checkChanged();
    emit instancesChanged();
    emit currentInstanceChanged();
    emit launchAvailabilityChanged();
    registerTask(QStringLiteral("readiness"), QStringLiteral("readiness"), QStringLiteral("就绪检查"), [this] {
        cancelCheck();
    });
    const ReadinessOptions readinessOptions{m_checkOptions.verifyGame, m_checkOptions.verifyJava};
    if (m_optionsReadinessCheck)
        m_watcher.setFuture(m_optionsReadinessCheck(gamePath, javaPath, readinessOptions));
    else if (m_readinessCheck)
        m_watcher.setFuture(m_readinessCheck(gamePath, javaPath));
    else
        m_watcher.setFuture(checkLocalGame(gamePath, javaPath, RuntimeEnvironment::detected(), readinessOptions));
}

void InstancesController::cancelCheck()
{
    if (!m_checking && !m_watcher.isRunning()) return;
    m_checkCancelled = true;
    m_watcher.cancel();
    const bool wasChecking = m_checking;
    m_checking = false;
    m_automaticCheck = false;
    if (wasChecking) {
        resetReport();
        m_statusText = QStringLiteral("检查已取消，本地文件保持原样。");
        emit statusChanged();
    }
    emit checkChanged();
    emit launchAvailabilityChanged();
}

void InstancesController::showReport()
{
    unregisterTask(QStringLiteral("readiness"));
    if (m_destroying) return;
    const bool cancelled = m_checkCancelled;
    const bool stale = m_selectionEpoch != m_checkEpoch;
    m_checkCancelled = false;
    m_checking = false;
    m_automaticCheck = false;
    emit checkChanged();
    emit launchAvailabilityChanged();
    if (cancelled) return;
    if (stale) {
        // 玩家已改选：迟到结果不覆盖当前选择，也不改写提示与启动状态。
        refreshModel();
        emit instancesChanged();
        emit currentInstanceChanged();
        return;
    }
    resetReport();
    const auto result = m_watcher.result();
    // 检查期间有效开关、实例 Java 或上下文变化：结果作废，不覆盖报告，也不允许随后误启动。
    {
        m_store.load();
        bool stillValid = true;
        if (m_checkInstanceId.size() > 0) {
            const auto target = m_store.instance(m_checkInstanceId);
            stillValid = target.isValid() && effectiveChecksFor(target) == m_checkOptions
                && sameJavaPath(launchJavaFor(target), m_checkJavaPath);
        } else {
            stillValid = globalChecksEffective() == m_checkOptions
                && sameJavaPath(effectiveJavaPath(), m_checkJavaPath);
        }
        if (!stillValid) {
            m_statusText = QStringLiteral("检查设置或实例 Java 已变化，本次检查结果未采用；"
                                          "请重新检查或直接启动实例。");
            emit statusChanged();
            emit reportChanged();
            emit diagnosticsChanged();
            emit launchAvailabilityChanged();
            return;
        }
    }
    m_reportNotes = result.notes;
    if (!result.versionChoices.isEmpty()) {
        // 目录里有多个版本：不擅自选一个，交给玩家明确选择后重新检查。
        m_versionChoices = result.versionChoices;
        m_issues = result.issues;
        m_badgeText = QStringLiteral("需要选择版本");
        m_badgeLevel = 2;
        m_statusText = QStringLiteral("此目录中有多个版本，请选择一个版本文件夹后重新检查。");
        emit reportChanged();
        emit statusChanged();
        emit diagnosticsChanged();
        emit instancesChanged();
        emit currentInstanceChanged();
        emit launchAvailabilityChanged();
        return;
    }
    m_report = result;
    m_reportOptions = m_checkOptions;
    m_reportJavaPath = result.javaExecutable.size() > 0 ? result.javaExecutable
                                                        : normalizeJavaPath(m_checkJavaPath);
    if (result.ready() && !result.javaExecutable.isEmpty()) m_lastCheckedJava = result.javaExecutable;
    m_launchSuppressed = false;
    if (result.ready()) selectInstanceForVersion(result.versionDirectory);
    if (result.ready()) {
        m_issues.clear();
        m_badgeText = QStringLiteral("文件检查通过");
        m_badgeLevel = 1;
        const auto note = result.notes.join(QStringLiteral("；"));
        m_statusText = note.isEmpty()
            ? QStringLiteral("尚未启动游戏，兼容性待实际验证。")
            : note + QStringLiteral("；兼容性待实际验证。");
    } else {
        m_issues = result.issues;
        m_badgeText = QStringLiteral("需要处理");
        m_badgeLevel = 2;
        m_statusText = result.issues.isEmpty()
            ? QStringLiteral("请核对所选目录和文件后重试。")
            : result.issues.first();
    }
    refreshModel();
    emit reportChanged();
    emit statusChanged();
    emit diagnosticsChanged();
    emit instancesChanged();
    emit currentInstanceChanged();
    emit launchAvailabilityChanged();
    refreshInstanceJava();
    if (m_reportHandler) m_reportHandler(m_report);
}

// ---- 实例切换、新建、删除、Java 指派 ----

void InstancesController::applyInstanceSelection(const GameInstance &item)
{
    if (!item.isValid()) return;
    if (!QFileInfo(item.versionDirectory).isDir()) {
        noteSelectionChange();
        m_badgeText = QStringLiteral("需要处理");
        m_badgeLevel = 2;
        m_statusText = QStringLiteral("实例「%1」对应的游戏版本目录已不存在（%2）。"
                                      "请重新选择游戏目录，或重新检查后为它建立实例。")
                           .arg(item.name, nativePath(item.versionDirectory));
        emit statusChanged();
        refreshModel();
        refreshInstanceJava();
        emit instancesChanged();
        emit currentInstanceChanged();
        emit launchAvailabilityChanged();
        return;
    }
    noteSelectionChange();
    m_gamePath = item.versionDirectory;
    emit gamePathChanged();
    if (QFileInfo(item.javaExecutable).isFile()) {
        m_javaPath = item.javaExecutable;
        emit javaPathChanged();
    }
    m_statusText = QStringLiteral("已选择实例「%1」；启动时使用它自己的存档、模组和配置。").arg(item.name);
    emit statusChanged();
    refreshModel();
    refreshInstanceJava();
    emit instancesChanged();
    emit currentInstanceChanged();
    emit launchAvailabilityChanged();
    beginCheck(true);
}

bool InstancesController::selectInstance(const QString &id)
{
    m_store.load();
    const auto item = m_store.instance(id);
    if (!item.isValid()) {
        failAction(QStringLiteral("请先选择一个有效的游戏实例。"));
        return false;
    }
    if (!m_store.select(id)) {
        failAction(QStringLiteral("无法选择游戏实例。"));
        return false;
    }
    setActionError(QString());
    m_launchSuppressed = false;
    // 旧 launch() 依赖当前选择：切换实例必须取消；直接按 id 启动不受选择切换影响。
    if (!m_launchDirect)
        cancelPendingLaunch(QStringLiteral("已切换实例，已取消刚才的启动准备。"));
    const auto gameAbs = m_gamePath.trimmed().isEmpty()
        ? QString()
        : QFileInfo(QDir::fromNativeSeparators(m_gamePath.trimmed())).absoluteFilePath();
    if (gameAbs != QFileInfo(item.versionDirectory).absoluteFilePath()) {
        applyInstanceSelection(item);
        return true;
    }
    refreshModel();
    refreshInstanceJava();
    m_statusText = QStringLiteral("已选择实例 %1；启动时使用它自己的存档、模组和配置。").arg(item.name);
    emit statusChanged();
    emit instancesChanged();
    emit currentInstanceChanged();
    emit launchAvailabilityChanged();
    return true;
}

QString InstancesController::instanceNameForReport() const
{
    return defaultInstanceName(m_report);
}

bool InstancesController::createInstance(const QString &name)
{
    cancelPendingLaunch(QStringLiteral("新建实例前已取消刚才的启动准备。"));
    if (!m_report.ready()) {
        failAction(QStringLiteral("请先完成文件检查，再为当前游戏版本新建实例。"));
        return false;
    }
    const auto chosenName = name.trimmed().isEmpty() ? instanceNameForReport() : name.trimmed();
    m_store.load();
    QString error;
    const auto created = m_store.create({m_report.versionDirectory, chosenName, m_report.javaExecutable}, &error);
    if (!created.isValid()) {
        failAction(error.isEmpty() ? QStringLiteral("无法创建游戏实例") : error);
        return false;
    }
    setActionError(QString());
    m_launchSuppressed = false;
    refreshModel();
    refreshInstanceJava();
    m_statusText = QStringLiteral("已创建实例 %1；存档、模组和配置保存在它自己的目录。").arg(created.name);
    emit statusChanged();
    emit instancesChanged();
    emit currentInstanceChanged();
    emit launchAvailabilityChanged();
    return true;
}

bool InstancesController::deleteInstance(const QString &id)
{
    cancelPendingLaunch(QStringLiteral("删除实例前已取消刚才的启动准备。"));
    m_store.load();
    const auto target = m_store.instance(id);
    if (!target.isValid()) {
        failAction(QStringLiteral("没有保存过这个游戏实例"));
        return false;
    }
    if (id == m_runningInstanceId && (m_launchPreparing || running())) {
        // 运行或启动准备中的实例不能删除：避免删掉正在使用的目录导致存档/进程异常。
        failAction(QStringLiteral("实例正在启动或运行，请先停止它后再删除。"));
        return false;
    }
    if (componentBusyFor(id)) {
        // 组件、安装或目录切换任务正在占用该实例：不能删除它正在使用的目录。
        failAction(QStringLiteral("实例正在执行组件、安装或目录切换任务，请等待任务完成后再删除。"));
        return false;
    }
    QString error;
    if (!m_store.remove(id, &error)) {
        failAction(error.isEmpty() ? QStringLiteral("无法删除游戏实例") : error);
        return false;
    }
    setActionError(QString());
    // 刚删除的实例不能靠「启动游戏」被静默重建：先禁用启动，等玩家明确新建、改选或重新检查。
    m_launchSuppressed = true;
    if (m_launchState == QStringLiteral("failed")) {
        m_launchState = QStringLiteral("idle");
        m_launchPhaseText.clear();
        m_launchDetail.clear();
        m_launchFailureReason.clear();
        m_launchSuggestion.clear();
        m_launchLogExcerpt.clear();
        emit launchChanged();
    }
    refreshModel();
    refreshInstanceJava();
    m_statusText = QStringLiteral("已删除实例 %1；共享的游戏资源与其他实例保持原样。"
                                  "要重新开始，请新建实例或重新检查当前游戏版本。")
                       .arg(target.name);
    emit statusChanged();
    emit instancesChanged();
    emit currentInstanceChanged();
    emit launchAvailabilityChanged();
    return true;
}

bool InstancesController::assignJava(const QString &path)
{
    cancelPendingLaunch(QStringLiteral("指定 Java 前已取消刚才的启动准备。"));
    m_store.load();
    const auto chosen = m_store.selected();
    m_javaChoices.clear();
    if (!chosen.isValid()) {
        failAction(QStringLiteral("请先选择一个游戏实例，再为它指定 Java 运行时。"));
        refreshInstanceJava();
        return false;
    }
    const auto target = path.trimmed().isEmpty() ? m_javaPath.trimmed() : path.trimmed();
    if (target.isEmpty()) {
        failAction(QStringLiteral("请先在「Java 运行时」中选择或填写一个运行时。"));
        refreshInstanceJava();
        return false;
    }
    JavaRequirement requirement;
    QString error;
    if (!readJavaRequirement(chosen.versionDirectory, &requirement, &error)) {
        m_issues = {
            QStringLiteral("实例「%1」不能使用这个 Java 运行时").arg(chosen.name),
            error,
            QStringLiteral("实例设置保持不变；可以先完成一次文件检查，"
                           "或在「Java 运行时」中选择匹配的运行时后重试。"),
        };
        m_failureReport.clear();
        m_badgeText = QStringLiteral("需要处理");
        m_badgeLevel = 2;
        failAction(error);
        emit reportChanged();
        emit diagnosticsChanged();
        refreshInstanceJava();
        return false;
    }
    auto verification = verifyJavaRuntime(target, requirement);
    // 关闭 Java 版本兼容性验证时跳过版本不符；架构/可执行文件问题仍阻止指定。
    if (!effectiveChecksFor(chosen).verifyJava
        && verification.problem == JavaProblem::VersionMismatch) {
        verification.ok = true;
        verification.problem = JavaProblem::None;
    }
    if (!verification.ok) {
        const auto choices = compatibleChoicesFor(chosen, requirement);
        m_javaChoices = choiceList(choices);
        m_issues = {
            QStringLiteral("实例「%1」（Minecraft %2）不能使用这个 Java 运行时")
                .arg(chosen.name, chosen.gameVersion),
            verification.message,
            QStringLiteral("指定的运行时：%1").arg(nativePath(target)),
            QStringLiteral("游戏要求 Java %1；本机架构 %2").arg(requirement.major).arg(requirement.architecture),
            javaChoiceLines(choices).join('\n'),
            QStringLiteral("也可以点「跟随检查」改用本轮检查的 Java；"
                           "其他实例与系统默认 Java 保持不变。"),
        };
        m_failureReport.clear();
        m_badgeText = QStringLiteral("需要处理");
        m_badgeLevel = 2;
        setActionError(verification.message);
        setStatus(verification.message + QStringLiteral("；可用选择见详情。"));
        emit reportChanged();
        emit diagnosticsChanged();
        refreshInstanceJava(false);
        return false;
    }
    if (!m_store.designateJava(chosen.id, verification.runtime.executable, &error)) {
        failAction(error.isEmpty() ? QStringLiteral("无法为实例指定 Java 运行时") : error);
        refreshInstanceJava();
        return false;
    }
    setActionError(QString());
    if (m_report.ready()) {
        m_issues.clear();
        m_failureReport.clear();
        emit reportChanged();
        emit diagnosticsChanged();
    }
    restoreBadge();
    refreshModel();
    refreshInstanceJava();
    // Java 指定变化后，旧检查报告若不再适用于这个实例就立即失效（直接启动会按新设置重查）。
    invalidateStaleReport();
    QString message = QStringLiteral("已为实例 %1 指定 %2；只影响该实例，"
                                  "其他实例与系统默认 Java 保持不变。")
                          .arg(chosen.name, describeJavaRuntime(verification.runtime));
    if (!verification.architectureVerified)
        message += QStringLiteral(" 该运行时架构未核验：release 与可执行文件都无法识别架构，"
                                   "启动前只核对了 Java 版本。");
    setStatus(message);
    emit instancesChanged();
    emit currentInstanceChanged();
    emit launchAvailabilityChanged();
    return true;
}

bool InstancesController::followCheckedJava()
{
    cancelPendingLaunch(QStringLiteral("改回跟随检查结果前已取消刚才的启动准备。"));
    m_store.load();
    const auto chosen = m_store.selected();
    if (!chosen.isValid()) {
        failAction(QStringLiteral("请先选择一个游戏实例。"));
        return false;
    }
    QString error;
    if (!m_store.clearJavaDesignation(chosen.id, &error)) {
        failAction(error.isEmpty() ? QStringLiteral("无法取消实例的 Java 指定") : error);
        return false;
    }
    m_javaChoices.clear();
    setActionError(QString());
    if (m_report.ready()) {
        m_issues.clear();
        m_failureReport.clear();
        emit reportChanged();
        emit diagnosticsChanged();
    }
    restoreBadge();
    refreshModel();
    refreshInstanceJava();
    invalidateStaleReport();
    setStatus(QStringLiteral("实例 %1 已改回跟随检查结果；其他实例与系统默认 Java 保持不变。").arg(chosen.name));
    emit instancesChanged();
    emit currentInstanceChanged();
    emit launchAvailabilityChanged();
    return true;
}

bool InstancesController::openInstanceFolder(const QString &id)
{
    const auto target = id.isEmpty() ? m_store.selected() : m_store.instance(id);
    if (!target.isValid()) {
        failAction(QStringLiteral("请先选择游戏实例。"));
        return false;
    }
    if (!QFileInfo(target.directory).isDir()) {
        failAction(QStringLiteral("实例目录不存在：%1").arg(nativePath(target.directory)));
        return false;
    }
    const bool ok = m_openFolderHandler ? m_openFolderHandler(target.directory)
                                        : QDesktopServices::openUrl(QUrl::fromLocalFile(target.directory));
    if (!ok) failAction(QStringLiteral("无法打开实例目录 %1").arg(nativePath(target.directory)));
    return ok;
}

// ---- 启动 ----

bool InstancesController::ensureInstance(QString *error)
{
    m_store.load();
    if (!m_store.storageAvailable(error)) return false;
    const auto current = m_store.selected();
    if (current.isValid()) {
        // 选中的实例属于另一个游戏版本：说明原因，由玩家重新选择或新建实例，不静默替换。
        // 记录的游戏版本目录已被删除时，这个实例无法再启动，改按当前检查的版本建立实例。
        if (current.versionDirectory != m_report.versionDirectory
            && QFileInfo(current.versionDirectory).isDir()) {
            if (error)
                *error = QStringLiteral("所选实例「%1」属于游戏版本 %2，与当前检查的 %3 不同；"
                                       "请重新选择实例，或为当前版本新建实例。")
                             .arg(current.name, current.gameVersion, m_report.version);
            return false;
        }
        if (current.versionDirectory == m_report.versionDirectory) {
            if (!m_store.hasSelection() || m_store.selected().id != current.id)
                m_store.select(current.id);
            return true;
        }
    }
    // 当前游戏版本还没有实例：沿用工单 02 的行为，用检查结果自动建立默认实例。
    QString createError;
    const auto created = m_store.create(
        {m_report.versionDirectory, instanceNameForReport(), m_report.javaExecutable, {}, {}}, &createError);
    if (!created.isValid()) {
        if (error)
            *error = createError.isEmpty() ? QStringLiteral("无法准备游戏实例") : createError;
        return false;
    }
    refreshModel();
    refreshInstanceJava();
    emit instancesChanged();
    emit currentInstanceChanged();
    return true;
}

void InstancesController::failLaunchBeforeStart(const QString &title, const QString &reason,
                                                const QString &suggestion, const QStringList &report,
                                                const QString &badge, int badgeLevel,
                                                bool affectsSelection)
{
    m_launchPreparing = false;
    m_launchCancel.reset();
    m_launchState = QStringLiteral("failed");
    m_launchPhaseText = title;
    m_launchDetail = reason;
    m_launchFailureReason = reason;
    m_launchSuggestion = suggestion;
    m_launchLogExcerpt.clear();
    m_failureReport = report;
    // 直接启动非当前选中的实例时，不把它的失败报告写进当前实例的检查状态（避免串台）。
    if (affectsSelection) {
        m_issues = report;
        m_badgeText = badge;
        m_badgeLevel = badgeLevel;
        m_statusText = reason.section('\n', 0, 0);
    }
    // 启动成功前失败：保留可操作窗口（窗口策略发出 Keep）。
    m_windowPolicy.launchFailed();
    emit launchChanged();
    if (affectsSelection) {
        emit reportChanged();
        emit statusChanged();
        emit diagnosticsChanged();
    }
    emit launchAvailabilityChanged();
    emit currentInstanceChanged();
}

bool InstancesController::blockLaunchForInstanceJava(const GameInstance &chosen,
                                                       const EffectiveChecks &checks)
{
    // 玩家明确指定的 Java 优先：不可用时阻止启动并说明具体原因，不静默改用其他运行时。
    JavaRequirement requirement;
    QString error;
    if (!readJavaRequirement(chosen.versionDirectory, &requirement, &error)) {
        const QStringList report{
            QStringLiteral("实例「%1」指定的 Java 运行时无法核对").arg(chosen.name),
            error,
            QStringLiteral("指定的运行时：%1").arg(nativePath(chosen.javaChoice)),
            QStringLiteral("可以点「跟随检查」改用本轮检查的 Java，"
                           "或先完成一次文件检查后再指定。"),
        };
        failLaunchBeforeStart(QStringLiteral("启动前无法核对 Java 运行时"),
                              QStringLiteral("已阻止启动：") + error,
                              QStringLiteral("可以点「跟随检查」改用本轮检查的 Java，"
                                             "或先完成一次文件检查后再指定。"),
                              report, QStringLiteral("需要处理"), 2);
        refreshInstanceJava();
        return true;
    }
    const auto verification = verifyJavaRuntime(chosen.javaChoice, requirement);
    if (verification.ok) return false;
    // 关闭 Java 版本兼容性验证时跳过版本不符（仍保留可执行文件与架构核对，保证进程安全）。
    if (!checks.verifyJava && verification.problem == JavaProblem::VersionMismatch) return false;
    const auto choices = compatibleChoicesFor(chosen, requirement);
    m_javaChoices = choiceList(choices);
    const QStringList report{
        QStringLiteral("已阻止启动：实例「%1」（Minecraft %2）指定的 Java 运行时不能使用")
            .arg(chosen.name, chosen.gameVersion),
        verification.message,
        QStringLiteral("指定的运行时：%1").arg(nativePath(chosen.javaChoice)),
        QStringLiteral("游戏要求 Java %1；本机架构 %2").arg(requirement.major).arg(requirement.architecture),
        javaChoiceLines(choices).join('\n'),
        QStringLiteral("也可以点「跟随检查」改用本轮检查的 Java；"
                       "其他实例与系统默认 Java 保持不变。"),
    };
    failLaunchBeforeStart(QStringLiteral("启动前发现 Java 运行时问题"),
                          QStringLiteral("已阻止启动：") + verification.message,
                          QStringLiteral("可以点「跟随检查」改用本轮检查的 Java，或在兼容运行时中选择一个；"
                                         "其他实例与系统默认 Java 保持不变。"),
                          report, QStringLiteral("需要处理"), 2);
    refreshInstanceJava(false);
    return true;
}

bool InstancesController::launch()
{
    if (m_destroying) return false;
    if (m_launchPreparing || running()) return false;
    if (m_checking) {
        const auto reason = QStringLiteral("正在检查本地文件，请等待检查完成后再启动。");
        failLaunchBeforeStart(QStringLiteral("无法启动"), reason,
                              QStringLiteral("等待检查完成后再启动游戏。"),
                              { QStringLiteral("原因：") + reason,
                                QStringLiteral("恢复建议：等待检查完成后再启动游戏。") },
                              QStringLiteral("需要处理"), 2);
        return false;
    }
    reloadGlobalChecks();
    m_store.load();
    // 组件、安装或目录切换等任务占用当前实例时不能启动；先说明原因。
    const auto busyTarget = m_store.selected();
    if (busyTarget.isValid() && componentBusyFor(busyTarget.id)) {
        const auto reason = QStringLiteral("实例「%1」正在执行组件、安装或目录切换任务，暂不能启动；"
                                           "请等待任务完成后再试。")
                                .arg(busyTarget.name);
        failLaunchBeforeStart(QStringLiteral("暂不能启动"), reason,
                              QStringLiteral("等待相关任务完成后再启动游戏。"),
                              { QStringLiteral("原因：") + reason,
                                QStringLiteral("恢复建议：等待相关任务完成后再启动游戏。") },
                              QStringLiteral("需要处理"), 2);
        return false;
    }
    if (!m_report.ready()) {
        failAction(QStringLiteral("请先完成文件检查，再启动游戏。"));
        return false;
    }
    if (!reportFresh()) {
        // 检查设置或实例 Java 在检查后已变化：旧报告不能作为启动依据。
        failAction(QStringLiteral("检查设置或实例 Java 已变化，请重新检查后再启动游戏；"
                                  "也可以直接启动实例，启动时会自动按新设置检查。"));
        return false;
    }
    if (m_launchSuppressed) {
        // 刚删除实例后不能靠「启动游戏」静默重建；需玩家明确新建、改选或重新检查。
        failAction(QStringLiteral("已删除实例；请先新建实例、改选其他实例或重新检查后再启动。"));
        return false;
    }
    LaunchIdentity identity;
    QString playerName;
    if (!resolveIdentity(&identity, &playerName)) return false;
    m_store.load();
    QString error;
    if (!ensureInstance(&error)) {
        const auto suggestion = QStringLiteral("请重新选择实例，或为当前版本新建实例后再启动。");
        failLaunchBeforeStart(QStringLiteral("无法准备游戏实例"), error, suggestion,
                              { QStringLiteral("原因：") + error,
                                QStringLiteral("恢复建议：") + suggestion },
                              QStringLiteral("需要处理"), 2);
        return false;
    }
    const auto chosen = m_store.selected();
    if (!chosen.isValid()) {
        const auto reason = QStringLiteral("请先选择一个游戏实例。");
        failLaunchBeforeStart(QStringLiteral("无法准备游戏实例"), reason,
                              QStringLiteral("在实例页新建或选择一个实例后再启动。"),
                              { QStringLiteral("原因：") + reason },
                              QStringLiteral("需要处理"), 2);
        return false;
    }
    // 玩家为该实例指定的运行时优先；缺失、版本不符或架构不符时在启动前说明并阻止启动。
    if (chosen.hasJavaChoice()
        && blockLaunchForInstanceJava(chosen, effectiveChecksFor(chosen)))
        return false;
    // 使用所选实例的 Java；没有指定或指定可用时沿用它的记录，实例没有可用记录时
    // 回落到本轮检查的 Java 并写回实例。
    auto javaRuntime = chosen.hasJavaChoice() ? chosen.javaChoice : chosen.javaExecutable;
    if (chosen.hasJavaChoice()) {
        QString rememberError;
        if (chosen.javaExecutable != javaRuntime
            && !m_store.rememberJava(chosen.id, javaRuntime, &rememberError)
            && !rememberError.isEmpty()) {
            setStatus(rememberError);
        }
    } else if (javaRuntime.isEmpty() || !QFileInfo(javaRuntime).isFile()) {
        javaRuntime = m_report.javaExecutable;
        QString rememberError;
        if (!m_store.rememberJava(chosen.id, javaRuntime, &rememberError)
            && !rememberError.isEmpty()) {
            setStatus(rememberError);
        }
    }
    // 版本组件方案随启动请求交给准备线程：补丁/替换合并、LWJGL 与受管 OptiFine 模组
    // 只作用于本实例；版本目录以应用组件后的方案为准。
    auto componentPlan = components::current(chosen);
    componentPlan.javaExecutable = javaRuntime;
    LaunchRequest request;
    request.versionDirectory = componentPlan.versionDirectory.size() > 0
        ? componentPlan.versionDirectory
        : m_report.versionDirectory;
    request.javaExecutable = javaRuntime;
    request.username = playerName;
    request.instanceDirectory = chosen.directory;
    request.components = componentPlan;
    m_launchPlan = componentPlan;
    if (identity.online) {
        request.uuid = identity.uuid;
        request.accessToken = identity.accessToken;
        request.userType = identity.userType.isEmpty() ? QStringLiteral("msa") : identity.userType;
        request.xuid = identity.xuid;
        request.clientId = identity.clientId;
    }
    // 启动准备只把值快照交给后台线程：工作线程不访问控制器、控件或 GameLauncher。
    const auto epoch = ++m_launchEpoch;
    m_launchRequestEpoch = epoch;
    m_launchPreparing = true;
    m_launchDirect = false;
    m_launchTargetId = chosen.id;
    m_launchAffectsSelection = true;
    m_runningInstanceId = chosen.id;
    m_launchCheck.reset();
    m_launchState = QStringLiteral("preparing");
    m_launchPhaseText = QStringLiteral("正在准备启动");
    m_launchDetail = QStringLiteral("正在准备启动参数");
    m_launchFailureReason.clear();
    m_launchSuggestion.clear();
    m_launchLogExcerpt.clear();
    m_failureReport.clear();
    m_issues.clear();
    m_diagnosticsCopyStatus.clear();
    ++m_launchCount;
    m_badgeText = QStringLiteral("准备启动");
    m_badgeLevel = 0;
    m_statusText = QStringLiteral("正在准备启动参数");
    auto token = std::make_shared<LaunchCancellation>();
    m_launchCancel = token;
    const auto prepare = m_launchPrepare;
    m_launcher->beginPreparation();
    m_launchWatcher.setFuture(QtConcurrent::run(m_pool, [request, token, prepare]() -> LaunchPreparation {
        if (prepare) return prepare(request, token);
        return prepareLaunch(request, RuntimeEnvironment::detected(), token);
    }));
    registerTask(QStringLiteral("launch"), QStringLiteral("launch"), QStringLiteral("启动准备"), [this] {
        cancelPendingLaunch(QStringLiteral("启动器退出，已取消启动准备。"));
    });
    refreshModel();
    emit launchChanged();
    emit reportChanged();
    emit statusChanged();
    emit diagnosticsChanged();
    emit launchAvailabilityChanged();
    emit currentInstanceChanged();
    return true;
}

bool InstancesController::resolveIdentity(LaunchIdentity *identity, QString *playerName)
{
    if (m_identityProvider) refreshIdentity();
    const auto identityNow = m_identity;
    const auto name = identityNow.username.trimmed();
    if (identity) *identity = identityNow;
    if (playerName) *playerName = name;
    const auto fail = [this](const QString &reason, const QString &suggestion) {
        failLaunchBeforeStart(QStringLiteral("启动前身份不可用"), reason, suggestion,
                              { QStringLiteral("原因：") + reason,
                                QStringLiteral("恢复建议：") + suggestion });
        return false;
    };
    if (identityNow.online) {
        if (name.isEmpty() || identityNow.uuid.trimmed().isEmpty()
            || identityNow.accessToken.isEmpty()) {
            return fail(QStringLiteral("当前选中的微软身份不可用；请重新登录或改选离线账号。"),
                        QStringLiteral("重新登录微软账号，或改选已保存的离线账号后再启动。"));
        }
    } else if (name.isEmpty()) {
        return fail(QStringLiteral("请先填写或选择离线玩家名。"),
                    QStringLiteral("在账号页选择或保存离线账号后再启动。"));
    }
    return true;
}

bool InstancesController::launchInstance(const QString &id)
{
    if (m_destroying) return false;
    // 至多运行一个：已有启动准备或运行中的游戏时拒绝，不干扰当前目标。
    if (m_launchPreparing || running()) {
        failAction(QStringLiteral("已有游戏正在启动或运行，一次只能运行一个实例；请先停止它。"));
        return false;
    }
    reloadGlobalChecks();
    m_store.load();
    const auto target = m_store.instance(id);
    if (!target.isValid()) {
        failAction(QStringLiteral("没有找到这个游戏实例。"));
        return false;
    }
    // 组件、安装或目录切换等任务占用该实例时不能启动；先说明原因，不读半成品状态。
    if (componentBusyFor(target.id)) {
        const auto reason = QStringLiteral("实例「%1」正在执行组件、安装或目录切换任务，暂不能启动；"
                                           "请等待任务完成后再试。")
                                .arg(target.name);
        failLaunchBeforeStart(QStringLiteral("暂不能启动"), reason,
                              QStringLiteral("等待相关任务完成后再启动游戏。"),
                              { QStringLiteral("原因：") + reason,
                                QStringLiteral("恢复建议：等待相关任务完成后再启动游戏。") },
                              QStringLiteral("需要处理"), 2, launchTargetIsCurrent(target));
        return false;
    }
    if (!QFileInfo(target.versionDirectory).isDir()) {
        const auto reason = QStringLiteral("实例「%1」对应的游戏版本目录已不存在（%2）。")
                                .arg(target.name, nativePath(target.versionDirectory));
        const auto suggestion = QStringLiteral("请重新选择游戏目录，或重新检查后为该版本建立实例。");
        failLaunchBeforeStart(QStringLiteral("无法启动实例"), reason, suggestion,
                              { QStringLiteral("原因：") + reason,
                                QStringLiteral("恢复建议：") + suggestion },
                              QStringLiteral("需要处理"), 2, launchTargetIsCurrent(target));
        return false;
    }
    // 手动检查在进行时直接启动：取消它，避免两路结果互相覆盖。
    if (m_checking) cancelCheck();
    LaunchIdentity identity;
    QString playerName;
    if (!resolveIdentity(&identity, &playerName)) return false;
    // 身份刷新可能改选/更新状态：重新读取并把目标固定为值快照，后续只按 id 与快照校验。
    reloadGlobalChecks();
    m_store.load();
    const auto pinned = m_store.instance(id);
    if (!pinned.isValid()) {
        failAction(QStringLiteral("没有找到这个游戏实例。"));
        return false;
    }
    const auto checks = effectiveChecksFor(pinned);
    const auto javaPath = normalizeJavaPath(launchJavaFor(pinned));
    const bool affects = launchTargetIsCurrent(pinned);
    if (javaPath.size() == 0) {
        const auto reason = QStringLiteral("找不到可用的 Java 运行时：实例没有指定 Java，"
                                           "当前 Java 路径为空且未检测到系统 Java。");
        const auto suggestion = QStringLiteral("在设置中填写 Java 路径，或为该实例指定兼容的 Java 运行时后再启动。");
        failLaunchBeforeStart(QStringLiteral("启动前缺少 Java 运行时"), reason, suggestion,
                              { QStringLiteral("原因：") + reason,
                                QStringLiteral("恢复建议：") + suggestion },
                              QStringLiteral("需要处理"), 2, affects);
        return false;
    }
    // 实例指定的 Java 先在启动前核对：版本不符仅在开启 Java 版本验证时阻止；
    // 缺失、不可识别或架构不符始终阻止（路径与进程安全）。
    if (pinned.hasJavaChoice()) {
        JavaRequirement requirement;
        QString requirementError;
        if (!readJavaRequirement(pinned.versionDirectory, &requirement, &requirementError)) {
            const auto suggestion = QStringLiteral("可以点「跟随检查」改用本轮检查的 Java，"
                                                   "或先完成一次文件检查后再指定。");
            const QStringList report{
                QStringLiteral("实例「%1」指定的 Java 运行时无法核对").arg(pinned.name),
                requirementError,
                QStringLiteral("指定的运行时：%1").arg(nativePath(pinned.javaChoice)),
                suggestion,
            };
            failLaunchBeforeStart(QStringLiteral("启动前无法核对 Java 运行时"),
                                  QStringLiteral("已阻止启动：") + requirementError,
                                  suggestion, report, QStringLiteral("需要处理"), 2, affects);
            refreshInstanceJava();
            return false;
        }
        const auto verification = verifyJavaRuntime(pinned.javaChoice, requirement);
        const bool versionAllowed = !checks.verifyJava
            && verification.problem == JavaProblem::VersionMismatch;
        if (!verification.ok && !versionAllowed) {
            const auto choices = compatibleChoicesFor(pinned, requirement);
            m_javaChoices = choiceList(choices);
            const auto suggestion = QStringLiteral("可以点「跟随检查」改用本轮检查的 Java，"
                                                   "或在兼容运行时中选择一个；其他实例与系统默认 Java 保持不变。");
            const QStringList report{
                QStringLiteral("已阻止启动：实例「%1」（Minecraft %2）指定的 Java 运行时不能使用")
                    .arg(pinned.name, pinned.gameVersion),
                verification.message,
                QStringLiteral("指定的运行时：%1").arg(nativePath(pinned.javaChoice)),
                QStringLiteral("游戏要求 Java %1；本机架构 %2").arg(requirement.major).arg(requirement.architecture),
                javaChoiceLines(choices).join('\n'),
                suggestion,
            };
            failLaunchBeforeStart(QStringLiteral("启动前发现 Java 运行时问题"),
                                  QStringLiteral("已阻止启动：") + verification.message,
                                  suggestion, report, QStringLiteral("需要处理"), 2, affects);
            refreshInstanceJava(false);
            return false;
        }
    }
    // 版本组件方案随启动请求交给准备线程：只作用于本实例；版本目录以方案为准。
    auto componentPlan = components::current(pinned);
    componentPlan.javaExecutable = javaPath;
    LaunchRequest request;
    request.versionDirectory = componentPlan.versionDirectory.size() > 0
        ? componentPlan.versionDirectory
        : pinned.versionDirectory;
    request.javaExecutable = javaPath;
    request.username = playerName;
    request.instanceDirectory = pinned.directory;
    request.components = componentPlan;
    m_launchPlan = componentPlan;
    if (identity.online) {
        request.uuid = identity.uuid;
        request.accessToken = identity.accessToken;
        request.userType = identity.userType.isEmpty() ? QStringLiteral("msa") : identity.userType;
        request.xuid = identity.xuid;
        request.clientId = identity.clientId;
    }
    // 启动准备前把目标与有效设置固定为快照；工作线程只读快照与磁盘。
    const auto epoch = ++m_launchEpoch;
    m_launchRequestEpoch = epoch;
    m_launchPreparing = true;
    m_launchDirect = true;
    m_launchTargetId = pinned.id;
    m_launchAffectsSelection = affects;
    m_runningInstanceId = pinned.id;
    m_launchCheckDirectory = pinned.directory;
    m_launchCheckVersionDirectory = pinned.versionDirectory;
    m_launchCheckOptions = checks;
    m_launchCheckJava = javaPath;
    m_launchCheck = std::make_shared<Readiness>();
    m_launchState = QStringLiteral("preparing");
    m_launchPhaseText = QStringLiteral("正在准备启动");
    m_launchDetail = QStringLiteral("正在检查并准备启动参数");
    m_launchFailureReason.clear();
    m_launchSuggestion.clear();
    m_launchLogExcerpt.clear();
    m_failureReport.clear();
    m_diagnosticsCopyStatus.clear();
    ++m_launchCount;
    if (affects) {
        m_issues.clear();
        m_badgeText = QStringLiteral("准备启动");
        m_badgeLevel = 0;
        m_statusText = QStringLiteral("正在准备启动实例「%1」").arg(pinned.name);
    }
    auto token = std::make_shared<LaunchCancellation>();
    m_launchCancel = token;
    const auto prepare = m_launchPrepare;
    const auto optionsCheck = m_optionsReadinessCheck;
    const auto legacyCheck = m_readinessCheck;
    const ReadinessOptions readinessOptions{checks.verifyGame, checks.verifyJava};
    auto checkResult = m_launchCheck;
    m_launcher->beginPreparation();
    m_launchWatcher.setFuture(QtConcurrent::run(m_pool, [request, token, prepare, optionsCheck, legacyCheck,
                                                readinessOptions, checkResult]() -> LaunchPreparation {
        const auto cancelled = [] {
            LaunchPreparation result;
            result.cancelled = true;
            return result;
        };
        if (token && token->isCancelled()) return cancelled();
        // 启动时按有效设置执行检查：不依赖首页手动检查入口。
        QFuture<Readiness> future;
        if (optionsCheck)
            future = optionsCheck(request.versionDirectory, request.javaExecutable, readinessOptions);
        else if (legacyCheck)
            future = legacyCheck(request.versionDirectory, request.javaExecutable);
        else
            future = checkLocalGame(request.versionDirectory, request.javaExecutable,
                                    RuntimeEnvironment::detected(), readinessOptions);
        future.waitForFinished();
        const auto readiness = future.result();
        if (checkResult) *checkResult = readiness;
        if (token && token->isCancelled()) return cancelled();
        if (!readiness.ready()) {
            LaunchPreparation failed;
            failed.ready = false;
            failed.error = readiness.issues.isEmpty() ? QStringLiteral("启动前检查未通过")
                                                     : readiness.issues.join('\n');
            return failed;
        }
        if (prepare) return prepare(request, token);
        return prepareLaunch(request, RuntimeEnvironment::detected(), token);
    }));
    registerTask(QStringLiteral("launch"), QStringLiteral("launch"), QStringLiteral("启动准备"), [this] {
        cancelPendingLaunch(QStringLiteral("启动器退出，已取消启动准备。"));
    });
    refreshModel();
    emit launchChanged();
    if (affects) {
        emit reportChanged();
        emit statusChanged();
        emit diagnosticsChanged();
    }
    emit launchAvailabilityChanged();
    emit currentInstanceChanged();
    return true;
}

bool InstancesController::stopInstance(const QString &id)
{
    if (id.size() == 0 || id != m_runningInstanceId || id != m_launchTargetId) {
        failAction(QStringLiteral("只能停止正在启动或运行的实例。"));
        return false;
    }
    if (m_launchPreparing) {
        cancelPendingLaunch(QStringLiteral("已停止该实例的启动准备；游戏没有启动。"));
        return true;
    }
    if (m_launcher && m_launcher->running()) {
        setActionError(QString());
        m_launcher->stop();
        return true;
    }
    return false;
}

void InstancesController::componentsChanged(const QString &id)
{
    if (m_destroying) return;
    // 版本组件变更只影响所属实例：重新读取索引并原位发布，不调用 selectInstance 或
    // noteSelectionChange，保持当前已选实例（以及已打开管理窗口绑定的实例 id）。
    m_store.load();
    const auto selected = m_store.selected();
    const auto item = id.size() > 0 ? m_store.instance(id) : selected;
    const bool affectsSelection = item.isValid() && selected.isValid() && item.id == selected.id;
    if (affectsSelection) {
        // 首页上下文里的版本目录与 Java 字段跟随实例索引（与组件方案保持同步）。
        if (m_gamePath != item.versionDirectory) {
            m_gamePath = item.versionDirectory;
            emit gamePathChanged();
        }
        if (QFileInfo(item.javaExecutable).isFile() && m_javaPath != item.javaExecutable) {
            m_javaPath = item.javaExecutable;
            emit javaPathChanged();
        }
    }
    refreshModel();
    refreshInstanceJava();
    emit instancesChanged();
    if (affectsSelection) {
        // 组件可能换了生效版本目录、Java 或检查开关：旧检查报告不再适用于新组件时清除，
        // 提示重新检查或直接启动（直接启动会按新组件重新核对与准备）。
        if (m_report.versionDirectory.size() > 0 && !reportMatchesInstance(item)) {
            resetReport();
            m_statusText = QStringLiteral("实例「%1」的版本组件已更新；原检查结果已失效，"
                                          "请重新检查或直接启动实例。")
                               .arg(item.name);
            emit statusChanged();
        } else {
            m_statusText = QStringLiteral("实例「%1」的版本组件已更新；其他实例与共享原版文件保持原样。")
                               .arg(item.name);
            emit statusChanged();
            emit reportChanged();
            emit diagnosticsChanged();
        }
        emit currentInstanceChanged();
    } else {
        m_statusText = QStringLiteral("实例「%1」的版本组件已更新；其他实例与共享原版文件保持原样。")
                           .arg(item.isValid() ? item.name : id);
        emit statusChanged();
    }
    emit launchAvailabilityChanged();
}

QVariantMap InstancesController::instanceDetails(const QString &id) const
{
    const auto item = m_store.instance(id);
    if (!item.isValid()) return {};
    QString tip;
    const auto javaText = describeInstanceJava(item, effectiveChecksFor(item), &tip);
    return QVariantMap{
        {QStringLiteral("id"), item.id},
        {QStringLiteral("name"), item.name},
        {QStringLiteral("group"), item.group},
        {QStringLiteral("icon"), item.icon},
        {QStringLiteral("directory"), item.directory},
        {QStringLiteral("versionDirectory"), item.versionDirectory},
        {QStringLiteral("gameVersion"), item.gameVersion},
        {QStringLiteral("loaderText"), instanceLoaderText(item)},
        {QStringLiteral("javaChoice"), item.javaChoice},
        {QStringLiteral("javaText"), javaText},
        {QStringLiteral("notes"), item.notes},
        {QStringLiteral("useGlobalChecks"), item.useGlobalChecks},
        {QStringLiteral("verifyGame"), item.verifyGame},
        {QStringLiteral("verifyJava"), item.verifyJava},
    };
}

bool InstancesController::updateInstance(const QString &id, const QVariantMap &values)
{
    reloadGlobalChecks();
    m_store.load();
    const auto current = m_store.instance(id);
    if (!current.isValid()) {
        failAction(QStringLiteral("没有找到这个游戏实例。"));
        return false;
    }
    GameInstance next = current;
    if (values.contains(QStringLiteral("name")))
        next.name = values.value(QStringLiteral("name")).toString().trimmed();
    if (values.contains(QStringLiteral("group")))
        next.group = values.value(QStringLiteral("group")).toString();
    if (values.contains(QStringLiteral("icon")))
        next.icon = values.value(QStringLiteral("icon")).toString();
    if (values.contains(QStringLiteral("notes")))
        next.notes = values.value(QStringLiteral("notes")).toString();
    if (values.contains(QStringLiteral("useGlobalChecks")))
        next.useGlobalChecks = boolFromVariant(values.value(QStringLiteral("useGlobalChecks")),
                                               next.useGlobalChecks);
    if (values.contains(QStringLiteral("verifyGame")))
        next.verifyGame = boolFromVariant(values.value(QStringLiteral("verifyGame")), next.verifyGame);
    if (values.contains(QStringLiteral("verifyJava")))
        next.verifyJava = boolFromVariant(values.value(QStringLiteral("verifyJava")), next.verifyJava);
    bool javaChanged = false;
    if (values.contains(QStringLiteral("javaChoice"))) {
        // 空串表示取消实例的 Java 指定，回到跟随检查结果；保留最后生效的运行时记录。
        const auto requested = values.value(QStringLiteral("javaChoice")).toString().trimmed();
        const auto normalized = requested.isEmpty() ? QString() : QFileInfo(requested).absoluteFilePath();
        javaChanged = normalized != current.javaChoice;
        if (normalized.isEmpty()) {
            next.javaChoice.clear();
        } else {
            JavaRequirement requirement;
            QString requirementError;
            if (!readJavaRequirement(next.versionDirectory, &requirement, &requirementError)) {
                failAction(requirementError.isEmpty()
                               ? QStringLiteral("无法核对这个实例的 Java 要求")
                               : requirementError);
                return false;
            }
            const auto checks = effectiveChecks(next.useGlobalChecks, next.verifyGame,
                                                next.verifyJava, m_globalChecks);
            const auto verification = verifyJavaRuntime(normalized, requirement);
            const bool versionAllowed = !checks.verifyJava
                && verification.problem == JavaProblem::VersionMismatch;
            if (!verification.ok && !versionAllowed) {
                failAction(verification.message);
                return false;
            }
            next.javaChoice = verification.runtime.isValid() ? verification.runtime.executable
                                                             : normalized;
        }
    }
    QString error;
    if (!m_store.update(id, next, &error)) {
        failAction(error.isEmpty() ? QStringLiteral("无法保存实例设置") : error);
        return false;
    }
    setActionError(QString());
    const auto saved = m_store.instance(id);
    // 正在准备的这个实例：Java 指定或有效开关变化会改变启动依据，立即取消准备。
    if (m_launchPreparing && m_launchDirect && m_runningInstanceId == id) {
        const auto updatedChecks = effectiveChecksFor(saved);
        if (updatedChecks != m_launchCheckOptions
            || !samePath(launchJavaFor(saved), m_launchCheckJava)) {
            cancelPendingLaunch(QStringLiteral("实例设置已变化，已取消刚才的启动准备。"));
        }
    } else if (javaChanged && m_launchPreparing && m_launchDirect && m_runningInstanceId == id) {
        cancelPendingLaunch(QStringLiteral("实例 Java 指定已变化，已取消刚才的启动准备。"));
    }
    invalidateStaleReport();
    refreshModel();
    refreshInstanceJava();
    restoreBadge();
    setStatus(QStringLiteral("已保存实例 %1 的设置。").arg(saved.name));
    emit instancesChanged();
    emit currentInstanceChanged();
    emit launchAvailabilityChanged();
    return true;
}

void InstancesController::cancelPendingLaunch(const QString &reason)
{
    if (!m_launchPreparing) return;
    ++m_launchEpoch;
    if (m_launchCancel) m_launchCancel->cancel();
    if (m_runningInstanceId == m_launchTargetId) m_runningInstanceId.clear();
    m_launchDirect = false;
    m_launchTargetId.clear();
    m_launchCheck.reset();
    m_launchState = QStringLiteral("idle");
    m_launchPhaseText = QStringLiteral("已取消启动准备");
    m_launchDetail = QStringLiteral("启动准备已取消；游戏没有启动。");
    if (!reason.isEmpty()) setStatus(reason);
    emit launchChanged();
    emit launchAvailabilityChanged();
}

void InstancesController::launchPreparationFinished()
{
    if (m_destroying) return;
    unregisterTask(QStringLiteral("launch"));
    const auto preparation = m_launchWatcher.result();
    const bool current = m_launchPreparing && m_launchEpoch == m_launchRequestEpoch && m_launchCancel
        && !m_launchCancel->isCancelled() && !preparation.cancelled;
    const bool direct = m_launchDirect;
    const auto targetId = m_launchTargetId;
    const bool affects = m_launchAffectsSelection;
    const auto checkOptions = m_launchCheckOptions;
    const auto checkJava = m_launchCheckJava;
    const auto checkDirectory = m_launchCheckDirectory;
    const auto checkVersion = m_launchCheckVersionDirectory;
    const auto checkResult = m_launchCheck;
    m_launchPreparing = false;
    m_launchCancel.reset();
    m_launchCheck.reset();
    if (!current) {
        // 准备因取消、关闭或作废而结束：不创建进程，目标 id 也一并清除。
        if (m_runningInstanceId == targetId) m_runningInstanceId.clear();
        m_launchDirect = false;
        m_launchTargetId.clear();
        m_launchState = QStringLiteral("idle");
        m_launchPhaseText = QStringLiteral("已取消启动准备");
        m_launchDetail = QStringLiteral("启动准备已取消；游戏没有启动。");
        if (affects) {
            if (m_report.ready()) {
                m_badgeText = QStringLiteral("文件检查通过");
                m_badgeLevel = 1;
            }
            emit statusChanged();
        }
        emit launchChanged();
        emit launchAvailabilityChanged();
        return;
    }
    if (direct) {
        // 目标与有效设置复核：准备期间实例被删除、改 Java、改检查开关或移动目录，
        // 任何导致检查/准备结果不再成立的变化都不得启动进程。
        m_store.load();
        const auto fresh = m_store.instance(targetId);
        // 组件方案在准备期间变化（版本目录、补丁、替换、LWJGL 或 OptiFine 等）时，
        // 旧方案的检查/准备结果不再成立，不得启动进程。
        const bool planChanged = fresh.isValid()
            && !sameRuntimePlan(m_launchPlan, components::current(fresh));
        // 组件变更也可能只改实例的 Java 字段：同样归入组件变化，提示重新启动。
        const bool javaChanged = fresh.isValid()
            && !sameJavaPath(launchJavaFor(fresh), checkJava);
        bool stillValid = fresh.isValid() && fresh.directory == checkDirectory
            && fresh.versionDirectory == checkVersion && !planChanged;
        if (stillValid) {
            stillValid = effectiveChecksFor(fresh) == checkOptions && !javaChanged;
        }
        // 检查/准备期间若玩家已改选其他实例：本次启动仍以 id 为目标，但结果不再改写当前实例的状态（避免串台）。
        const bool affectsNow = affects && launchTargetIsCurrent(fresh);
        m_launchAffectsSelection = affectsNow;
        if (!stillValid) {
            if (m_runningInstanceId == targetId) m_runningInstanceId.clear();
            m_launchDirect = false;
            m_launchTargetId.clear();
            const auto reason = !fresh.isValid()
                ? QStringLiteral("目标实例已被删除，已取消启动；游戏没有启动。")
                : (planChanged || javaChanged)
                    ? QStringLiteral("实例组件在启动准备期间发生变化，已取消启动；请重新启动。")
                    : QStringLiteral("实例设置或检查开关在启动准备期间发生变化，已取消启动；请重新启动。");
            failLaunchBeforeStart(QStringLiteral("已取消启动"), reason,
                                  QStringLiteral("请重新启动该实例。"),
                                  { QStringLiteral("原因：") + reason },
                                  QStringLiteral("需要处理"), 2, affectsNow);
            return;
        }
        if (checkResult && !checkResult->ready()) {
            // 启动时检查未通过：像普通启动失败一样给出原因与恢复建议，不创建进程。
            if (affectsNow) {
                m_report = *checkResult;
                m_reportOptions = checkOptions;
                m_reportJavaPath = checkJava;
                m_reportNotes = checkResult->notes;
            }
            if (m_runningInstanceId == targetId) m_runningInstanceId.clear();
            m_launchDirect = false;
            m_launchTargetId.clear();
            const auto issues = checkResult->issues;
            const auto reason = issues.size() == 0 ? QStringLiteral("启动前检查未通过。")
                                                   : issues.join('\n');
            const auto suggestion = recoverySuggestion(reason);
            QStringList report = issues;
            if (report.size() == 0) report << reason;
            failLaunchBeforeStart(QStringLiteral("启动前检查未通过"), reason, suggestion, report,
                                  QStringLiteral("需要处理"), 2, affectsNow);
            if (affectsNow) {
                refreshModel();
                emit instancesChanged();
                emit reportChanged();
                emit currentInstanceChanged();
            }
            return;
        }
        if (affectsNow && checkResult) {
            // 启动时检查通过：把报告写回当前实例，界面无需手动检查也显示就绪。
            m_report = *checkResult;
            m_reportOptions = checkOptions;
            m_reportJavaPath = checkJava;
            m_reportNotes = checkResult->notes;
            m_issues.clear();
            m_failureReport.clear();
            m_badgeText = QStringLiteral("文件检查通过");
            m_badgeLevel = 1;
            const auto note = checkResult->notes.join(QStringLiteral("；"));
            m_statusText = note.isEmpty()
                ? QStringLiteral("启动前检查通过，正在准备启动。")
                : note + QStringLiteral("；正在准备启动。");
            refreshModel();
            emit reportChanged();
            emit instancesChanged();
            emit currentInstanceChanged();
            emit diagnosticsChanged();
            emit statusChanged();
        }
    }
    if (!direct) {
        // 旧 launch() 以当前选择为目标：准备期间组件变化同样不能沿用旧方案启动。
        m_store.load();
        const auto fresh = m_store.instance(targetId);
        if (!fresh.isValid() || !sameRuntimePlan(m_launchPlan, components::current(fresh))) {
            if (m_runningInstanceId == targetId) m_runningInstanceId.clear();
            m_launchDirect = false;
            m_launchTargetId.clear();
            const auto reason = !fresh.isValid()
                ? QStringLiteral("目标实例已被删除，已取消启动；游戏没有启动。")
                : QStringLiteral("实例组件在启动准备期间发生变化，已取消启动；请重新启动。");
            failLaunchBeforeStart(QStringLiteral("已取消启动"), reason,
                                  QStringLiteral("请重新启动该实例。"),
                                  { QStringLiteral("原因：") + reason },
                                  QStringLiteral("需要处理"), 2, affects);
            return;
        }
    }
    // 成功：在拥有 QProcess 的线程异步启动；准备失败时通过 phaseChanged(Failed) 进入
    // 与普通启动失败相同的诊断与窗口路径，之后仍可重新发起启动。
    m_launchPhaseText = QStringLiteral("正在启动游戏");
    m_launcher->startPrepared(preparation);
    emit launchChanged();
    emit launchAvailabilityChanged();
}

void InstancesController::cancelLaunch()
{
    if (m_launchPreparing) {
        cancelPendingLaunch(QStringLiteral("已取消启动准备；游戏没有启动。"));
        return;
    }
    if (m_launcher->running()) m_launcher->stop();
}

void InstancesController::detachGame()
{
    if (m_launchPreparing) cancelPendingLaunch(QStringLiteral("已取消启动准备；游戏没有启动。"));
    const bool wasRunning = m_launcher->running();
    m_launcher->detach();
    m_runningInstanceId.clear();
    m_launchDirect = false;
    m_launchTargetId.clear();
    m_launchCheck.reset();
    if (wasRunning || m_launchState == QStringLiteral("running")
        || m_launchState == QStringLiteral("preparing")) {
        m_launchState = QStringLiteral("idle");
        m_launchPhaseText = QStringLiteral("游戏已交给系统继续运行");
        m_launchDetail = QStringLiteral("游戏进程已交由系统继续运行。");
        m_badgeText = QStringLiteral("游戏已交给系统");
        m_badgeLevel = 0;
        m_statusText = QStringLiteral("游戏进程已交由系统继续运行。");
        emit launchChanged();
        emit statusChanged();
        emit launchAvailabilityChanged();
    }
}

void InstancesController::showPhase(LaunchPhase phase, const QString &detail)
{
    if (m_destroying) return;
    emit launchPhaseObserved(int(phase), detail);
    switch (phase) {
    case LaunchPhase::Preparing:
        m_launchState = QStringLiteral("preparing");
        m_launchPhaseText = QStringLiteral("正在准备启动");
        m_launchDetail = detail;
        if (m_launchAffectsSelection) {
            m_badgeText = QStringLiteral("准备启动");
            m_badgeLevel = 0;
            m_statusText = detail;
        }
        break;
    case LaunchPhase::Starting:
        m_launchState = QStringLiteral("preparing");
        m_launchPhaseText = QStringLiteral("游戏正在启动");
        m_launchDetail = detail;
        if (m_launchAffectsSelection) {
            m_badgeText = QStringLiteral("启动中");
            m_badgeLevel = 0;
            m_statusText = detail;
        }
        // 仅创建了 Java 进程：三种偏好都保留可操作窗口。
        m_windowPolicy.launchStarting();
        break;
    case LaunchPhase::Running:
        m_launchPreparing = false;
        m_launchState = QStringLiteral("running");
        m_launchPhaseText = QStringLiteral("游戏已启动");
        m_launchDetail = detail;
        if (m_launchTargetId.size() > 0) m_runningInstanceId = m_launchTargetId;
        if (m_launchAffectsSelection) {
            m_badgeText = QStringLiteral("游戏运行中");
            m_badgeLevel = 1;
            m_statusText = windowPreferenceHint();
        }
        // 取得游戏已开始运行的可信信号后才执行窗口动作。
        m_windowPolicy.launchSucceeded();
        break;
    case LaunchPhase::Failed: {
        // 启动成功前失败（含提前退出）：保留可操作窗口，显示原因、恢复建议和脱敏日志。
        m_launchPreparing = false;
        m_launchCancel.reset();
        const auto reason = redactSecrets(detail);
        const auto suggestion = recoverySuggestion(reason);
        const auto excerpt = m_launcher->logExcerpt();
        QStringList report{
            QStringLiteral("原因：") + reason,
            QStringLiteral("恢复建议：") + suggestion,
            QStringLiteral("日志：")
                + (excerpt.isEmpty() ? QStringLiteral("（游戏没有输出）") : excerpt),
        };
        if (!m_launcher->logPath().isEmpty())
            report << QStringLiteral("日志文件：") + m_launcher->logPath();
        m_launchState = QStringLiteral("failed");
        m_launchPhaseText = QStringLiteral("启动失败");
        m_launchDetail = reason;
        m_launchFailureReason = reason;
        m_launchSuggestion = suggestion;
        m_launchLogExcerpt = excerpt;
        m_failureReport = report;
        if (m_runningInstanceId == m_launchTargetId) m_runningInstanceId.clear();
        if (m_launchAffectsSelection) {
            m_issues = report;
            m_badgeText = QStringLiteral("启动失败");
            m_badgeLevel = 3;
            m_statusText = reason.section('\n', 0, 0);
        }
        m_windowPolicy.launchFailed();
        break;
    }
    case LaunchPhase::Exited:
        m_launchPreparing = false;
        m_launchCancel.reset();
        m_launchState = QStringLiteral("idle");
        m_launchPhaseText = QStringLiteral("游戏已退出");
        m_launchDetail = detail;
        if (m_runningInstanceId == m_launchTargetId) m_runningInstanceId.clear();
        if (m_launchAffectsSelection) {
            m_badgeText = QStringLiteral("游戏已退出");
            m_badgeLevel = 0;
            m_statusText = detail;
            m_issues.clear();
        }
        m_launchFailureReason.clear();
        m_launchSuggestion.clear();
        m_launchLogExcerpt.clear();
        m_failureReport.clear();
        m_launchDirect = false;
        m_launchTargetId.clear();
        // 游戏正常结束或崩溃：隐藏模式在这里恢复窗口。
        m_windowPolicy.gameEnded();
        emit gameEnded();
        break;
    }
    emit launchChanged();
    emit statusChanged();
    emit reportChanged();
    emit diagnosticsChanged();
    emit launchAvailabilityChanged();
    emit currentInstanceChanged();
}

// ---- 诊断复制 ----

bool InstancesController::copyDiagnosticsToClipboard()
{
    const auto text = diagnosticsText();
    bool copied = false;
    if (m_clipboardHandler) {
        m_clipboardHandler(text);
        copied = true;
    } else if (auto *gui = qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        gui->clipboard()->setText(text);
        copied = true;
    }
    if (!copied) {
        failAction(QStringLiteral("无法访问剪贴板；请确认在图形界面中运行。"));
        return false;
    }
    m_diagnosticsCopyStatus = QStringLiteral("已复制脱敏后的诊断信息：其中不含访问令牌、刷新令牌或登录凭据。");
    setStatus(m_diagnosticsCopyStatus);
    emit diagnosticsChanged();
    return true;
}

// ---- 身份、窗口偏好、版本清单 ----

void InstancesController::refreshIdentity()
{
    if (!m_identityProvider) return;
    const auto fresh = m_identityProvider();
    if (sameIdentity(fresh, m_identity)) return;
    m_identity = fresh;
    if (m_launchPreparing) cancelPendingLaunch(QStringLiteral("选择或身份已变化，已取消刚才的启动准备。"));
    emit identityChanged();
    emit launchAvailabilityChanged();
}

void InstancesController::reloadWindowPreference()
{
    const auto before = m_windowPolicy.preference();
    WindowSettings fresh(m_windowSettingsPath);
    m_windowPolicy.setPreference(fresh.preference());
    if (fresh.preference() != before) {
        emit windowPreferenceChanged();
        emit statusChanged();
    }
}

void InstancesController::refreshVersions()
{
    if (!m_catalogSetup.fetch || m_versionWatcher.isRunning()) return;
    m_versionsRefreshing = true;
    m_versionsError.clear();
    emit versionsChanged();
    m_versionWatcher.setFuture(loadCatalog(m_catalogSetup.fetch, m_catalogSetup.cache, m_catalogSetup.source));
}

void InstancesController::versionRefreshFinished()
{
    if (m_destroying) return;
    m_versionsRefreshing = false;
    const auto result = m_versionWatcher.result();
    if (result.ok()) {
        m_latestRelease = result.latestRelease;
        m_latestSnapshot = result.latestSnapshot;
        m_versionsError.clear();
    } else {
        m_versionsError = result.error.isEmpty() ? QStringLiteral("无法读取版本清单") : result.error;
    }
    emit versionsChanged();
}

bool InstancesController::cancelBackgroundWorkAndWait(int waitMs)
{
    // 取消自有后台工作：启动准备、就绪检查与版本清单；就绪检查可能运行在全局池（无法强制取消）。
    cancelPendingLaunch(QStringLiteral("启动器退出，已取消启动准备。"));
    cancelCheck();
    m_versionWatcher.cancel();
    m_launchWatcher.cancel();
    if (m_pool) {
        m_pool->clear();
        if (!m_pool->waitForDone(waitMs)) return false;
    }
    return !m_watcher.isRunning();
}

void InstancesController::reloadGameDirectory()
{
    // 归并成功后不能继续沿用检查报告和版本选择中的旧绝对路径。
    noteSelectionChange();
    if (!m_gamePath.isEmpty()) {
        m_gamePath.clear();
        emit gamePathChanged();
    }
    setActionError({});
    refresh();
}

void InstancesController::onVersionInstalled(const QString &versionDirectory, const QString &javaExecutable)
{
    if (versionDirectory.isEmpty() || m_destroying) return;
    if (running() || m_launchPreparing || m_checking) {
        setStatus(QStringLiteral("版本已安装。当前任务结束后可在首页检查新版本：%1").arg(nativePath(versionDirectory)));
        return;
    }
    m_store.load();
    // 同一版本可有多套存档。重装优先保留当前选择，其次复用匹配的实例。
    auto item = m_store.selected();
    if (item.versionDirectory != versionDirectory) {
        item = {};
        for (const auto &saved : m_store.instances()) {
            if (saved.versionDirectory == versionDirectory) {
                item = saved;
                break;
            }
        }
    }
    QString error;
    if (!item.isValid()) {
        item = m_store.create({versionDirectory, {}, javaExecutable, {}, {}}, &error);
    } else if (item.id != m_store.selected().id && !m_store.select(item.id, &error)) {
        item = {};
    }
    if (!item.isValid()) {
        failAction(QStringLiteral("版本已安装，无法准备游戏实例：%1").arg(error));
        return;
    }
    setActionError({});
    m_launchSuppressed = false;
    applyInstanceSelection(item);
}

void InstancesController::onInstanceImported(const QString &instanceId)
{
    m_store.load();
    const auto created = m_store.instance(instanceId);
    if (!created.isValid()) {
        failAction(QStringLiteral("导入的实例没有保存成功。"));
        refresh();
        return;
    }
    m_store.select(instanceId);
    setActionError(QString());
    m_launchSuppressed = false;
    cancelPendingLaunch(QStringLiteral("导入新实例前已取消刚才的启动准备。"));
    // 导入的实例复用来源版本目录：把首页指向它，检查通过后即可从新实例启动。
    noteSelectionChange();
    m_gamePath = created.versionDirectory;
    emit gamePathChanged();
    if (QFileInfo(created.javaExecutable).isFile()) {
        m_javaPath = created.javaExecutable;
        emit javaPathChanged();
    }
    refreshModel();
    refreshInstanceJava();
    emit instancesChanged();
    emit currentInstanceChanged();
    emit launchAvailabilityChanged();
    startCheck();
    setStatus(QStringLiteral("已导入实例 %1：只复制了选定的存档、模组和配置，原件保持原样。").arg(created.name));
}
