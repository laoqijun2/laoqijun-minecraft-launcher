#include "instancescontroller.h"

#include "catalog.h"
#include "diagnostics.h"
#include "i18n.h"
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

// 多行文案：每行在读取时按当前语言渲染，再用本地化分隔键（或换行）拼接。
InstancesText joinedText(const QVector<InstancesText> &lines, const char *separatorKey = nullptr)
{
    return InstancesText::fromBuilder([lines, separatorKey] {
        QStringList rendered;
        rendered.reserve(lines.size());
        for (const auto &line : lines) rendered << line.render();
        return rendered.join(separatorKey ? i18n::text(separatorKey) : QStringLiteral("\n"));
    });
}

// 稳定键前缀 + 复合正文：前缀随语言切换重译，正文按自身来源渲染（外部原因原样直通）。
InstancesText prefixedText(const char *prefixKey, const InstancesText &text)
{
    return InstancesText::fromBuilder([prefixKey, text] { return i18n::text(prefixKey) + text.render(); });
}

// 外部原文逐条直通：检查结果、启动准备、实例存储与 Java 模块给出的原因不查表。
QVector<InstancesText> rawTexts(const QStringList &texts)
{
    QVector<InstancesText> lines;
    lines.reserve(texts.size());
    for (const QString &text : texts) lines << InstancesText::raw(text);
    return lines;
}

QStringList renderTexts(const QVector<InstancesText> &texts)
{
    QStringList rendered;
    rendered.reserve(texts.size());
    for (const auto &text : texts) rendered << text.render();
    return rendered;
}

QString firstLine(const QString &text)
{
    return text.section('\n', 0, 0);
}

// 启动失败时的恢复建议：按原因给出可行的下一步，不猜测日志里没有的内容（沿用经典 Home）。
// 优先使用 GameLauncher 判定的稳定失败类别：原因文案随界面语言变化，且日志可能含
// 误导性关键字，不能只靠文本匹配；类别为 None 时（就绪检查、外部准备错误等）沿用旧兜底。
InstancesText recoverySuggestion(const QString &reason, LaunchFailureKind kind = LaunchFailureKind::None)
{
    switch (kind) {
    case LaunchFailureKind::ExitedEarly:
    case LaunchFailureKind::Crashed:
        return i18n::message("instance.recovery.suggestion.exited_early");
    case LaunchFailureKind::JavaStartFailed:
        return i18n::message("instance.recovery.suggestion.java_start_failed");
    case LaunchFailureKind::None:
        break;
    }
    // 原因文本来自启动、检查与导入等模块，会随界面语言翻译：
    // 同时匹配固定的简中原值与当前语言的片段，避免本地化改变分类结果。
    const auto mentions = [&reason](const QString &source, const QString &localized) {
        return reason.contains(source) || reason.contains(localized);
    };
    if (mentions(i18n::source("instance.recovery.reason.exited_early"),
                 i18n::text("instance.recovery.reason.exited_early"))
        || mentions(i18n::source("instance.recovery.reason.abnormal_exit"),
                    i18n::text("instance.recovery.reason.abnormal_exit")))
        return i18n::message("instance.recovery.suggestion.exited_early");
    if (mentions(i18n::source("instance.recovery.reason.missing"),
                 i18n::text("instance.recovery.reason.missing"))
        || mentions(i18n::source("instance.recovery.reason.not_found"),
                    i18n::text("instance.recovery.reason.not_found")))
        return i18n::message("instance.recovery.suggestion.missing");
    if (mentions(i18n::source("instance.recovery.reason.java_start_failed"),
                 i18n::text("instance.recovery.reason.java_start_failed")))
        return i18n::message("instance.recovery.suggestion.java_start_failed");
    if (mentions(i18n::source("instance.recovery.reason.inherited_version"),
                 i18n::text("instance.recovery.reason.inherited_version")))
        return i18n::message("instance.recovery.suggestion.inherited_version");
    return i18n::message("instance.recovery.suggestion.generic");
}

// 兼容选择的展示行：说明每个可用运行时的实际版本、架构与路径（沿用经典 Home）。
QVector<InstancesText> javaChoiceLines(const QVector<JavaRuntime> &choices)
{
    if (choices.isEmpty()) {
        return { InstancesText(i18n::message("instance.java.choices_none")) };
    }
    QVector<InstancesText> lines{ InstancesText(i18n::message("instance.java.choices_header")) };
    for (const auto &choice : choices) {
        lines << InstancesText::raw(QStringLiteral("· %1 — %2").arg(describeJavaRuntime(choice),
                                                                    nativePath(choice.executable)));
    }
    return lines;
}

bool sameIdentity(const LaunchIdentity &a, const LaunchIdentity &b)
{
    return a.online == b.online && a.username == b.username && a.uuid == b.uuid
        && a.accessToken == b.accessToken && a.userType == b.userType && a.xuid == b.xuid
        && a.clientId == b.clientId;
}

// 实例列表里展示的加载器：从版本目录的分层描述读取；无法识别时如实显示。
InstancesText instanceLoaderText(const GameInstance &instance)
{
    mcmeta::LayeredVersion layered;
    QString error;
    if (!mcmeta::resolveVersion(instance.versionDirectory, &layered, &error))
        return i18n::message("instance.loader.unknown");
    // 加载器标签：有加载器版本才显示「加载器 版本」，原版（无加载器层）显示「原版」。
    if (layered.loaderVersion.isEmpty())
        return i18n::message("instance.loader.vanilla");
    return InstancesText::raw((layered.loaderName + ' ' + layered.loaderVersion).trimmed());
}

// 实例的 Java 说明：指定的运行时优先，否则跟随本轮检查结果并显示上次使用的运行时。
// 规则与经典 Home::refreshInstanceJava 一致；tip 给出要求、目录与选择依据。
InstancesText describeInstanceJava(const GameInstance &chosen, const EffectiveChecks &checks,
                                     InstancesText *tip)
{
    JavaRequirement requirement;
    QString error;
    const bool known = readJavaRequirement(chosen.versionDirectory, &requirement, &error);
    QVector<InstancesText> lines{ InstancesText(i18n::message("instance.java.tip.instance", {chosen.name})),
                                 InstancesText(i18n::message("instance.java.tip.version_directory",
                                                             {nativePath(chosen.versionDirectory)})) };
    if (known) {
        lines << InstancesText(i18n::message("instance.java.requirement",
                                             {requirement.major, requirement.architecture}));
    } else {
        // 版本描述不可读的原因来自 Java/版本模块：原文直通，不查表。
        lines << InstancesText::raw(error);
    }
    InstancesText text;
    if (chosen.hasJavaChoice()) {
        lines << InstancesText(i18n::message("instance.java.tip.designated_runtime",
                                             {nativePath(chosen.javaChoice)}));
        if (known) {
            auto verification = verifyJavaRuntime(chosen.javaChoice, requirement);
            // 关闭 Java 版本兼容性验证时只跳过版本不符，架构与可执行文件仍必须有效。
            const bool versionSkipped = !checks.verifyJava
                && verification.problem == JavaProblem::VersionMismatch;
            if (versionSkipped) {
                verification.ok = true;
                verification.problem = JavaProblem::None;
                lines << InstancesText(i18n::message("instance.java.tip.version_check_skipped"));
            }
            // 运行时描述由 Java 模块按当前语言生成：保存运行时数据，读取时才拼进文案，
            // 语言切换后不必重启或重扫就能显示新语言的版本/架构说明。
            text = verification.ok
                ? InstancesText::fromBuilder([runtime = verification.runtime] {
                      return i18n::text("instance.java.summary.designated_ok")
                          .arg(describeJavaRuntime(runtime));
                  })
                : InstancesText(i18n::message("instance.java.summary.designated_unavailable",
                                              {verification.message}));
        } else {
            text = i18n::message("instance.java.summary.designated_unverified",
                                 {nativePath(chosen.javaChoice)});
        }
    } else {
        if (!chosen.javaExecutable.isEmpty())
            lines << InstancesText(i18n::message("instance.java.tip.last_runtime",
                                                 {nativePath(chosen.javaExecutable)}));
        const auto effective = QFileInfo(chosen.javaExecutable).isFile()
            ? inspectJava(chosen.javaExecutable)
            : JavaRuntime{};
        text = effective.isValid()
            ? InstancesText::fromBuilder([runtime = effective] {
                  return i18n::text("instance.java.summary.follow_last_used")
                      .arg(describeJavaRuntime(runtime));
              })
            : InstancesText(i18n::message("instance.java.summary.follow"));
    }
    if (tip) *tip = joinedText(lines);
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
    case LoaderTextRole: return row.loaderText.render();
    case JavaTextRole: return row.javaText.render();
    case JavaTipRole: return row.javaTip.render();
    case ReadyStateRole: return row.readyState;
    case ReadyTextRole: return row.readyText.render();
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

void InstancesModel::retranslate()
{
    if (m_rows.isEmpty()) return;
    emit dataChanged(index(0), index(int(m_rows.size()) - 1),
                     {LoaderTextRole, JavaTextRole, JavaTipRole, ReadyTextRole});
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
    // 语言热切换：只按当前语言重算已保存的文案并广播只读通知；不读盘、不重查、不重启动，
    // 列表选择、检查报告、启动阶段、窗口策略与候选流程都保持原状。
    if (I18n *context = I18n::instance())
        connect(context, &I18n::languageChanged, this, &InstancesController::retranslate);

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

void InstancesController::setCancelableMessageRegistry(CancelableMessageRegistrar registrar)
{
    m_cancelableMessageRegistrar = std::move(registrar);
}

void InstancesController::registerTask(const QString &slot, const QString &kind,
                                       const i18n::Message &label, std::function<void()> cancel)
{
    // 优先用 message 版本：任务说明按稳定键保存，退出确认等已打开界面随语言切换重译。
    if (m_cancelableMessageRegistrar) {
        if (!m_taskIds.value(slot).isEmpty()) unregisterTask(slot);
        m_taskIds.insert(slot, m_cancelableMessageRegistrar(kind, label, std::move(cancel)));
        return;
    }
    if (!m_cancelableRegistrar) return;
    if (!m_taskIds.value(slot).isEmpty()) unregisterTask(slot);
    m_taskIds.insert(slot, m_cancelableRegistrar(kind, label.render(), std::move(cancel)));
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
    return instanceLoaderText(chosen).render();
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
    return i18n::text("instance.loader.vanilla");
}

QString InstancesController::reportJavaText() const
{
    if (m_report.javaVersion.isEmpty()) return {};
    if (m_report.javaArchitecture.isEmpty())
        return i18n::text("instance.java.version_without_arch").arg(m_report.javaVersion);
    return i18n::text("instance.java.version_with_arch").arg(m_report.javaVersion, m_report.javaArchitecture);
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
            ? i18n::text("instance.identity.microsoft_signed_out")
            : i18n::text("instance.identity.microsoft_account").arg(m_identity.username);
    }
    return m_identity.username.trimmed().isEmpty()
        ? i18n::text("instance.identity.no_account")
        : i18n::text("instance.identity.offline_player").arg(m_identity.username);
}

int InstancesController::windowPreference() const
{
    return int(m_windowPolicy.preference());
}

QString InstancesController::windowPreferenceText() const
{
    switch (m_windowPolicy.preference()) {
    case WindowPreference::Keep: return i18n::text("instance.window.preference.keep");
    case WindowPreference::HideUntilExit: return i18n::text("instance.window.preference.hide_until_exit");
    case WindowPreference::QuitOnSuccess: return i18n::text("instance.window.preference.quit_on_success");
    }
    return {};
}

QString InstancesController::windowPreferenceHint() const
{
    switch (m_windowPolicy.preference()) {
    case WindowPreference::Keep: return i18n::text("instance.window.hint.keep");
    case WindowPreference::HideUntilExit: return i18n::text("instance.window.hint.hide_until_exit");
    case WindowPreference::QuitOnSuccess: return i18n::text("instance.window.hint.quit_on_success");
    }
    return {};
}

QStringList InstancesController::issues() const
{
    // 逐条按当前语言渲染：稳定键行重译，外部原因与日志原文直通。
    return renderTexts(m_issues);
}

QString InstancesController::diagnosticsText() const
{
    // 显示与复制使用同一份文本，并且都经过脱敏。
    // 启动失败报告优先；检查问题（经典 Home 的检查详情）在没有启动失败报告时也进入诊断，
    // 这样首页的「问题与诊断」只有一份可复制的脱敏文本。
    const auto stageLog = diagnostics::recentText();
    const auto &report = m_failureReport.isEmpty() ? m_issues : m_failureReport;
    const auto base = redactSecrets(renderTexts(report).join('\n'));
    if (stageLog.isEmpty()) return base;
    return base.isEmpty() ? stageLog : base + i18n::text("instance.diagnostics.stage_log_header") + stageLog;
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

QVariantList InstancesController::compatibleJavaChoices() const
{
    // 兼容运行时保存的是原始数据；展示行在读取时按当前语言生成，语言切换后重新取即可。
    return choiceList(m_javaChoiceRuntimes);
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

void InstancesController::setStatus(const InstancesText &text)
{
    const bool changed = !(m_statusText == text);
    m_statusText = text;
    if (changed) emit statusChanged();
}

void InstancesController::setBadge(const InstancesText &text, int level)
{
    m_badgeText = text;
    m_badgeLevel = level;
    emit statusChanged();
}

void InstancesController::setActionError(const InstancesText &text)
{
    const bool changed = !(m_actionError == text);
    m_actionError = text;
    if (changed) emit actionErrorChanged();
}

void InstancesController::failAction(const InstancesText &message)
{
    setActionError(message);
    setStatus(message);
}

void InstancesController::restoreBadge()
{
    if (m_checking) { m_badgeText = i18n::message("instance.state.checking"); m_badgeLevel = 0; }
    else if (m_report.ready()) { m_badgeText = i18n::message("instance.badge.passed"); m_badgeLevel = 1; }
    else if (!m_report.versionDirectory.isEmpty() || !m_report.issues.isEmpty()) {
        m_badgeText = i18n::message("instance.badge.needs_action"); m_badgeLevel = 2;
    } else { m_badgeText = i18n::message("instance.badge.waiting"); m_badgeLevel = 0; }
    emit statusChanged();
}

void InstancesController::retranslate()
{
    if (m_destroying) return;
    // 语言热切换：只重算已保存的文案并发出只读通知。不读盘、不重查、不重启动、不清除报告，
    // 也不改变实例选择、检查报告、启动阶段、运行中的进程或窗口策略。
    m_model.retranslate();
    emit statusChanged();
    emit reportChanged();
    emit diagnosticsChanged();
    emit launchChanged();
    emit actionErrorChanged();
    emit currentInstanceChanged();
    emit identityChanged();
    emit windowPreferenceChanged();
    emit versionsChanged();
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
            view.readyText = i18n::message("instance.state.checking");
        } else if (matchReport) {
            const bool ready = m_report.issues.isEmpty() && m_report.version.size() > 0;
            view.readyState = ready ? QStringLiteral("ready") : QStringLiteral("problem");
            view.readyText = i18n::message(ready ? "instance.state.ready" : "instance.state.problem");
        } else {
            view.readyState = QStringLiteral("unchecked");
            view.readyText = i18n::message("instance.state.unchecked");
        }
        rows << view;
    }
    return rows;
}

void InstancesController::refreshInstanceJava(bool clearChoices)
{
    if (clearChoices) m_javaChoiceRuntimes.clear();
    const auto chosen = m_store.selected();
    if (!chosen.isValid()) {
        m_currentJavaText = i18n::message("instance.java.summary.no_instance");
        m_currentJavaTip.clear();
        m_currentHasJavaChoice = false;
        m_canAssignJava = false;
        m_canFollowJava = false;
        emit currentInstanceChanged();
        return;
    }
    InstancesText tip;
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
    m_badgeText = i18n::message("instance.badge.waiting");
    m_badgeLevel = 0;
    m_statusText = i18n::message("instance.status.report_invalidated");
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
            cancelPendingLaunch(i18n::message("instance.launch.cancel.check_settings_changed"));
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
            cancelPendingLaunch(i18n::message("instance.launch.cancel.check_settings_or_java_changed"));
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
                m_badgeText = i18n::message("instance.badge.needs_action");
                m_badgeLevel = 2;
                m_statusText = i18n::message("instance.status.restored_version_missing",
                                             {restored.name, nativePath(restored.versionDirectory)});
                emit statusChanged();
            } else {
                m_gamePath = restored.versionDirectory;
                emit gamePathChanged();
                if (QFileInfo(restored.javaExecutable).isFile()) {
                    m_javaPath = restored.javaExecutable;
                    emit javaPathChanged();
                }
                m_badgeText = i18n::message("instance.badge.restoring");
                m_badgeLevel = 0;
                m_statusText = i18n::message("instance.status.restored_instance", {restored.name});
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

void InstancesController::noteSelectionChange(const InstancesText &launchCancelReason)
{
    // 旧 launch() 依赖当前选择，选择变化必须取消准备；launchInstance(id) 以 id 固定目标，
    // 改选其他实例不能取消它，也不能把它的结果算到新选择的实例上（由 id 与设置复核保证）。
    if (!m_launchDirect) {
        cancelPendingLaunch(launchCancelReason.isEmpty()
                                ? launchCancelReason
                                : InstancesText(i18n::message(
                                      "instance.launch.cancel.selection_or_identity_changed")));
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
    m_badgeText = i18n::message("instance.badge.waiting");
    m_badgeLevel = 0;
    m_statusText = i18n::message("instance.status.check_no_change");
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
    cancelPendingLaunch(i18n::message("instance.launch.cancel.before_check"));
    reloadGlobalChecks();
    m_store.load();
    const auto gamePath = m_gamePath.trimmed();
    if (gamePath.isEmpty()) {
        setStatus(i18n::message("instance.check.choose_game_directory"));
        return;
    }
    const auto selected = m_store.selected();
    const bool bound = selected.isValid()
        && QFileInfo(selected.versionDirectory).absoluteFilePath()
            == QFileInfo(QDir::fromNativeSeparators(gamePath)).absoluteFilePath();
    const auto checkJava = bound ? launchJavaFor(selected) : effectiveJavaPath();
    if (checkJava.isEmpty()) {
        setStatus(i18n::message("instance.check.choose_java"));
        return;
    }
    resetReport();
    m_checking = true;
    m_checkCancelled = false;
    m_badgeText = i18n::message("instance.state.checking");
    m_badgeLevel = 0;
    m_statusText = i18n::message("instance.status.checking_files");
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
        if (automatic) setStatus(i18n::message("instance.check.choose_game_and_java"));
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
        m_badgeText = i18n::message("instance.state.checking");
        m_badgeLevel = 0;
        emit statusChanged();
    }
    refreshModel();
    emit checkChanged();
    emit instancesChanged();
    emit currentInstanceChanged();
    emit launchAvailabilityChanged();
    registerTask(QStringLiteral("readiness"), QStringLiteral("readiness"),
                 i18n::message("instance.task.readiness"), [this] {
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
        m_statusText = i18n::message("instance.status.check_cancelled");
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
            m_statusText = i18n::message("instance.status.check_result_discarded");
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
        m_issues = rawTexts(result.issues);
        m_badgeText = i18n::message("instance.badge.choose_version");
        m_badgeLevel = 2;
        m_statusText = i18n::message("instance.status.multiple_versions");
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
        m_badgeText = i18n::message("instance.badge.passed");
        m_badgeLevel = 1;
        // 检查备注来自检查模块（原文直通）；分隔符与后缀按当前语言重译。
        m_statusText = InstancesText::fromBuilder([notes = result.notes] {
            if (notes.isEmpty()) return i18n::text("instance.status.compat_pending");
            return notes.join(i18n::text("instance.report.note_separator"))
                + i18n::text("instance.report.compat_pending_suffix");
        });
    } else {
        m_issues = rawTexts(result.issues);
        m_badgeText = i18n::message("instance.badge.needs_action");
        m_badgeLevel = 2;
        m_statusText = result.issues.isEmpty()
            ? InstancesText(i18n::message("instance.status.check_issues"))
            : InstancesText::raw(result.issues.first());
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
        m_badgeText = i18n::message("instance.badge.needs_action");
        m_badgeLevel = 2;
        m_statusText = i18n::message("instance.status.version_directory_missing",
                                     {item.name, nativePath(item.versionDirectory)});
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
    m_statusText = i18n::message("instance.status.instance_selected", {item.name});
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
        failAction(i18n::message("instance.error.select_valid_instance"));
        return false;
    }
    if (!m_store.select(id)) {
        failAction(i18n::message("instance.error.select_instance_failed"));
        return false;
    }
    setActionError({});
    m_launchSuppressed = false;
    // 旧 launch() 依赖当前选择：切换实例必须取消；直接按 id 启动不受选择切换影响。
    if (!m_launchDirect)
        cancelPendingLaunch(i18n::message("instance.launch.cancel.instance_switched"));
    const auto gameAbs = m_gamePath.trimmed().isEmpty()
        ? QString()
        : QFileInfo(QDir::fromNativeSeparators(m_gamePath.trimmed())).absoluteFilePath();
    if (gameAbs != QFileInfo(item.versionDirectory).absoluteFilePath()) {
        applyInstanceSelection(item);
        return true;
    }
    refreshModel();
    refreshInstanceJava();
    m_statusText = i18n::message("instance.status.instance_selected_plain", {item.name});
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
    cancelPendingLaunch(i18n::message("instance.launch.cancel.before_create"));
    if (!m_report.ready()) {
        failAction(i18n::message("instance.error.check_before_create"));
        return false;
    }
    const auto chosenName = name.trimmed().isEmpty() ? instanceNameForReport() : name.trimmed();
    m_store.load();
    QString error;
    const auto created = m_store.create({m_report.versionDirectory, chosenName, m_report.javaExecutable}, &error);
    if (!created.isValid()) {
        failAction(error.isEmpty() ? InstancesText(i18n::message("instance.error.create_instance_failed"))
                                  : InstancesText::raw(error));
        return false;
    }
    setActionError({});
    m_launchSuppressed = false;
    refreshModel();
    refreshInstanceJava();
    m_statusText = i18n::message("instance.status.instance_created", {created.name});
    emit statusChanged();
    emit instancesChanged();
    emit currentInstanceChanged();
    emit launchAvailabilityChanged();
    return true;
}

bool InstancesController::deleteInstance(const QString &id)
{
    cancelPendingLaunch(i18n::message("instance.launch.cancel.before_delete"));
    m_store.load();
    const auto target = m_store.instance(id);
    if (!target.isValid()) {
        failAction(i18n::message("instance.error.instance_not_saved"));
        return false;
    }
    if (id == m_runningInstanceId && (m_launchPreparing || running())) {
        // 运行或启动准备中的实例不能删除：避免删掉正在使用的目录导致存档/进程异常。
        failAction(i18n::message("instance.error.delete_running_instance"));
        return false;
    }
    if (componentBusyFor(id)) {
        // 组件、安装或目录切换任务正在占用该实例：不能删除它正在使用的目录。
        failAction(i18n::message("instance.error.delete_busy_instance"));
        return false;
    }
    QString error;
    if (!m_store.remove(id, &error)) {
        failAction(error.isEmpty() ? InstancesText(i18n::message("instance.error.delete_instance_failed"))
                                  : InstancesText::raw(error));
        return false;
    }
    setActionError({});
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
    m_statusText = i18n::message("instance.status.instance_deleted", {target.name});
    emit statusChanged();
    emit instancesChanged();
    emit currentInstanceChanged();
    emit launchAvailabilityChanged();
    return true;
}

bool InstancesController::assignJava(const QString &path)
{
    cancelPendingLaunch(i18n::message("instance.launch.cancel.before_assign_java"));
    m_store.load();
    const auto chosen = m_store.selected();
    m_javaChoiceRuntimes.clear();
    if (!chosen.isValid()) {
        failAction(i18n::message("instance.error.assign_java_select_instance"));
        refreshInstanceJava();
        return false;
    }
    const auto target = path.trimmed().isEmpty() ? m_javaPath.trimmed() : path.trimmed();
    if (target.isEmpty()) {
        failAction(i18n::message("instance.error.assign_java_enter_runtime"));
        refreshInstanceJava();
        return false;
    }
    JavaRequirement requirement;
    QString error;
    if (!readJavaRequirement(chosen.versionDirectory, &requirement, &error)) {
        m_issues = QVector<InstancesText>{
            InstancesText(i18n::message("instance.error.instance_cannot_use_java", {chosen.name})),
            InstancesText::raw(error),
            InstancesText(i18n::message("instance.error.instance_settings_kept_java_hint")),
        };
        m_failureReport.clear();
        m_badgeText = i18n::message("instance.badge.needs_action");
        m_badgeLevel = 2;
        // Java/版本模块给出的原因原文直通。
        failAction(InstancesText::raw(error));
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
        m_javaChoiceRuntimes = choices;
        m_issues = QVector<InstancesText>{
            InstancesText(i18n::message("instance.error.instance_cannot_use_java_with_version",
                                        {chosen.name, chosen.gameVersion})),
            InstancesText::raw(verification.message),
            InstancesText(i18n::message("instance.java.tip.designated_runtime", {nativePath(target)})),
            InstancesText(i18n::message("instance.java.requirement",
                                        {requirement.major, requirement.architecture})),
            joinedText(javaChoiceLines(choices)),
            InstancesText(i18n::message("instance.java.hint.follow_or_keep_others")),
        };
        m_failureReport.clear();
        m_badgeText = i18n::message("instance.badge.needs_action");
        m_badgeLevel = 2;
        // Java 模块给出的具体问题原文直通；后缀按当前语言重译。
        setActionError(InstancesText::raw(verification.message));
        setStatus(InstancesText::fromBuilder([message = verification.message] {
            return message + i18n::text("instance.report.available_choices_suffix");
        }));
        emit reportChanged();
        emit diagnosticsChanged();
        refreshInstanceJava(false);
        return false;
    }
    if (!m_store.designateJava(chosen.id, verification.runtime.executable, &error)) {
        failAction(error.isEmpty() ? InstancesText(i18n::message("instance.error.designate_java_failed"))
                                   : InstancesText::raw(error));
        refreshInstanceJava();
        return false;
    }
    setActionError({});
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
    const auto designated = i18n::message("instance.status.java_designated",
                                          {chosen.name, describeJavaRuntime(verification.runtime)});
    setStatus(verification.architectureVerified
                  ? InstancesText(designated)
                  : InstancesText::fromBuilder([designated] {
                        return designated.render()
                            + i18n::text("instance.status.java_arch_unverified_note");
                    }));
    emit instancesChanged();
    emit currentInstanceChanged();
    emit launchAvailabilityChanged();
    return true;
}

bool InstancesController::followCheckedJava()
{
    cancelPendingLaunch(i18n::message("instance.launch.cancel.before_follow_java"));
    m_store.load();
    const auto chosen = m_store.selected();
    if (!chosen.isValid()) {
        failAction(i18n::message("instance.error.select_instance_first"));
        return false;
    }
    QString error;
    if (!m_store.clearJavaDesignation(chosen.id, &error)) {
        failAction(error.isEmpty()
                       ? InstancesText(i18n::message("instance.error.clear_java_designation_failed"))
                       : InstancesText::raw(error));
        return false;
    }
    m_javaChoiceRuntimes.clear();
    setActionError({});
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
    setStatus(i18n::message("instance.status.java_follow_restored", {chosen.name}));
    emit instancesChanged();
    emit currentInstanceChanged();
    emit launchAvailabilityChanged();
    return true;
}

bool InstancesController::openInstanceFolder(const QString &id)
{
    const auto target = id.isEmpty() ? m_store.selected() : m_store.instance(id);
    if (!target.isValid()) {
        failAction(i18n::message("instance.error.choose_instance_first"));
        return false;
    }
    if (!QFileInfo(target.directory).isDir()) {
        failAction(i18n::message("instance.error.instance_directory_missing_arg",
                                 {nativePath(target.directory)}));
        return false;
    }
    const bool ok = m_openFolderHandler ? m_openFolderHandler(target.directory)
                                        : QDesktopServices::openUrl(QUrl::fromLocalFile(target.directory));
    if (!ok) {
        failAction(i18n::message("instance.error.open_instance_directory_failed",
                                 {nativePath(target.directory)}));
    }
    return ok;
}

// ---- 启动 ----

bool InstancesController::ensureInstance(InstancesText *error)
{
    m_store.load();
    QString storageError;
    if (!m_store.storageAvailable(&storageError)) {
        // 实例存储给出的原因原文直通。
        if (error) *error = InstancesText::raw(storageError);
        return false;
    }
    const auto current = m_store.selected();
    if (current.isValid()) {
        // 选中的实例属于另一个游戏版本：说明原因，由玩家重新选择或新建实例，不静默替换。
        // 记录的游戏版本目录已被删除时，这个实例无法再启动，改按当前检查的版本建立实例。
        if (current.versionDirectory != m_report.versionDirectory
            && QFileInfo(current.versionDirectory).isDir()) {
            if (error)
                *error = i18n::message("instance.error.selected_instance_version_mismatch",
                                       {current.name, current.gameVersion, m_report.version});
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
            *error = createError.isEmpty()
                ? InstancesText(i18n::message("instance.error.prepare_instance_failed"))
                : InstancesText::raw(createError);
        return false;
    }
    refreshModel();
    refreshInstanceJava();
    emit instancesChanged();
    emit currentInstanceChanged();
    return true;
}

void InstancesController::failLaunchBeforeStart(const InstancesText &title,
                                                const InstancesText &reason,
                                                const InstancesText &suggestion,
                                                const QVector<InstancesText> &report,
                                                const i18n::Message &badge, int badgeLevel,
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
        // 状态栏只取原因首行；原因本身保存为可重译文案，语言切换后重新取首行。
        m_statusText = InstancesText::fromBuilder([reason] { return firstLine(reason.render()); });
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
        const QVector<InstancesText> report{
            InstancesText(i18n::message("instance.error.designated_java_unverifiable",
                                        {chosen.name})),
            InstancesText::raw(error),
            InstancesText(i18n::message("instance.java.tip.designated_runtime",
                                        {nativePath(chosen.javaChoice)})),
            InstancesText(i18n::message("instance.java.hint.follow_or_check_first")),
        };
        failLaunchBeforeStart(i18n::message("instance.launch.title.java_unverifiable"),
                              prefixedText("instance.report.blocked_prefix", InstancesText::raw(error)),
                              i18n::message("instance.java.hint.follow_or_check_first"),
                              report, i18n::message("instance.badge.needs_action"), 2);
        refreshInstanceJava();
        return true;
    }
    const auto verification = verifyJavaRuntime(chosen.javaChoice, requirement);
    if (verification.ok) return false;
    // 关闭 Java 版本兼容性验证时跳过版本不符（仍保留可执行文件与架构核对，保证进程安全）。
    if (!checks.verifyJava && verification.problem == JavaProblem::VersionMismatch) return false;
    const auto choices = compatibleChoicesFor(chosen, requirement);
    m_javaChoiceRuntimes = choices;
    const QVector<InstancesText> report{
        InstancesText(i18n::message("instance.launch.report.blocked_java_unusable",
                                    {chosen.name, chosen.gameVersion})),
        InstancesText::raw(verification.message),
        InstancesText(i18n::message("instance.java.tip.designated_runtime",
                                    {nativePath(chosen.javaChoice)})),
        InstancesText(i18n::message("instance.java.requirement",
                                    {requirement.major, requirement.architecture})),
        joinedText(javaChoiceLines(choices)),
        InstancesText(i18n::message("instance.java.hint.follow_or_keep_others")),
    };
    failLaunchBeforeStart(i18n::message("instance.launch.title.java_problem"),
                          prefixedText("instance.report.blocked_prefix",
                                       InstancesText::raw(verification.message)),
                          i18n::message("instance.java.hint.follow_or_choose_compatible"),
                          report, i18n::message("instance.badge.needs_action"), 2);
    refreshInstanceJava(false);
    return true;
}

bool InstancesController::launch()
{
    if (m_destroying) return false;
    if (m_launchPreparing || running()) return false;
    if (m_checking) {
        const auto reason = InstancesText(i18n::message("instance.launch.reason.checking"));
        failLaunchBeforeStart(i18n::message("instance.launch.title.cannot_start"), reason,
                              i18n::message("instance.launch.suggestion.wait_check"),
                              { prefixedText("instance.report.reason_prefix", reason),
                                InstancesText(i18n::message("instance.report.suggestion_wait_check")) },
                              i18n::message("instance.badge.needs_action"), 2);
        return false;
    }
    reloadGlobalChecks();
    m_store.load();
    // 组件、安装或目录切换等任务占用当前实例时不能启动；先说明原因。
    const auto busyTarget = m_store.selected();
    if (busyTarget.isValid() && componentBusyFor(busyTarget.id)) {
        const auto reason = InstancesText(i18n::message("instance.launch.reason.instance_busy",
                                                       {busyTarget.name}));
        failLaunchBeforeStart(i18n::message("instance.launch.title.temporarily_cannot_start"), reason,
                              i18n::message("instance.launch.suggestion.wait_task"),
                              { prefixedText("instance.report.reason_prefix", reason),
                                InstancesText(i18n::message("instance.report.suggestion_wait_task")) },
                              i18n::message("instance.badge.needs_action"), 2);
        return false;
    }
    if (!m_report.ready()) {
        failAction(i18n::message("instance.error.check_before_launch"));
        return false;
    }
    if (!reportFresh()) {
        // 检查设置或实例 Java 在检查后已变化：旧报告不能作为启动依据。
        failAction(i18n::message("instance.error.report_stale_before_launch"));
        return false;
    }
    if (m_launchSuppressed) {
        // 刚删除实例后不能靠「启动游戏」静默重建；需玩家明确新建、改选或重新检查。
        failAction(i18n::message("instance.error.launch_after_delete"));
        return false;
    }
    LaunchIdentity identity;
    QString playerName;
    if (!resolveIdentity(&identity, &playerName)) return false;
    m_store.load();
    InstancesText error;
    if (!ensureInstance(&error)) {
        const auto suggestion = InstancesText(i18n::message("instance.launch.suggestion.reselect_or_create"));
        failLaunchBeforeStart(i18n::message("instance.error.prepare_instance_failed"), error, suggestion,
                              { prefixedText("instance.report.reason_prefix", error),
                                prefixedText("instance.report.suggestion_prefix", suggestion) },
                              i18n::message("instance.badge.needs_action"), 2);
        return false;
    }
    const auto chosen = m_store.selected();
    if (!chosen.isValid()) {
        const auto reason = InstancesText(i18n::message("instance.error.select_instance_first"));
        failLaunchBeforeStart(i18n::message("instance.error.prepare_instance_failed"), reason,
                              i18n::message("instance.launch.suggestion.create_or_select"),
                              { prefixedText("instance.report.reason_prefix", reason) },
                              i18n::message("instance.badge.needs_action"), 2);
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
            setStatus(InstancesText::raw(rememberError));
        }
    } else if (javaRuntime.isEmpty() || !QFileInfo(javaRuntime).isFile()) {
        javaRuntime = m_report.javaExecutable;
        QString rememberError;
        if (!m_store.rememberJava(chosen.id, javaRuntime, &rememberError)
            && !rememberError.isEmpty()) {
            setStatus(InstancesText::raw(rememberError));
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
    m_launchPhaseText = i18n::message("instance.launch.phase.preparing");
    m_launchDetail = i18n::message("instance.status.preparing_params");
    m_launchFailureReason.clear();
    m_launchSuggestion.clear();
    m_launchLogExcerpt.clear();
    m_failureReport.clear();
    m_issues.clear();
    m_diagnosticsCopyStatus.clear();
    ++m_launchCount;
    m_badgeText = i18n::message("instance.badge.preparing");
    m_badgeLevel = 0;
    m_statusText = i18n::message("instance.status.preparing_params");
    auto token = std::make_shared<LaunchCancellation>();
    m_launchCancel = token;
    const auto prepare = m_launchPrepare;
    m_launcher->beginPreparation();
    m_launchWatcher.setFuture(QtConcurrent::run(m_pool, [request, token, prepare]() -> LaunchPreparation {
        if (prepare) return prepare(request, token);
        return prepareLaunch(request, RuntimeEnvironment::detected(), token);
    }));
    registerTask(QStringLiteral("launch"), QStringLiteral("launch"),
                 i18n::message("instance.task.launch"), [this] {
        cancelPendingLaunch(i18n::message("instance.launch.cancel.launcher_exit"));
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
    const auto fail = [this](const InstancesText &reason, const InstancesText &suggestion) {
        failLaunchBeforeStart(i18n::message("instance.launch.title.identity_unavailable"), reason,
                              suggestion,
                              { prefixedText("instance.report.reason_prefix", reason),
                                prefixedText("instance.report.suggestion_prefix", suggestion) });
        return false;
    };
    if (identityNow.online) {
        if (name.isEmpty() || identityNow.uuid.trimmed().isEmpty()
            || identityNow.accessToken.isEmpty()) {
            return fail(i18n::message("instance.launch.reason.microsoft_unavailable"),
                        i18n::message("instance.launch.suggestion.microsoft_unavailable"));
        }
    } else if (name.isEmpty()) {
        return fail(i18n::message("instance.launch.reason.offline_name_missing"),
                    i18n::message("instance.launch.suggestion.offline_name_missing"));
    }
    return true;
}

bool InstancesController::launchInstance(const QString &id)
{
    if (m_destroying) return false;
    // 至多运行一个：已有启动准备或运行中的游戏时拒绝，不干扰当前目标。
    if (m_launchPreparing || running()) {
        failAction(i18n::message("instance.error.one_game_at_a_time"));
        return false;
    }
    reloadGlobalChecks();
    m_store.load();
    const auto target = m_store.instance(id);
    if (!target.isValid()) {
        failAction(i18n::message("instance.error.instance_not_found"));
        return false;
    }
    // 组件、安装或目录切换等任务占用该实例时不能启动；先说明原因，不读半成品状态。
    if (componentBusyFor(target.id)) {
        const auto reason = InstancesText(i18n::message("instance.launch.reason.instance_busy",
                                                        {target.name}));
        failLaunchBeforeStart(i18n::message("instance.launch.title.temporarily_cannot_start"), reason,
                              i18n::message("instance.launch.suggestion.wait_task"),
                              { prefixedText("instance.report.reason_prefix", reason),
                                InstancesText(i18n::message("instance.report.suggestion_wait_task")) },
                              i18n::message("instance.badge.needs_action"), 2, launchTargetIsCurrent(target));
        return false;
    }
    if (!QFileInfo(target.versionDirectory).isDir()) {
        const auto reason = InstancesText(i18n::message("instance.launch.reason.version_directory_missing",
                                                        {target.name, nativePath(target.versionDirectory)}));
        const auto suggestion = InstancesText(i18n::message(
            "instance.launch.suggestion.reselect_version_or_create"));
        failLaunchBeforeStart(i18n::message("instance.launch.title.cannot_start_instance"), reason, suggestion,
                              { prefixedText("instance.report.reason_prefix", reason),
                                prefixedText("instance.report.suggestion_prefix", suggestion) },
                              i18n::message("instance.badge.needs_action"), 2, launchTargetIsCurrent(target));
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
        failAction(i18n::message("instance.error.instance_not_found"));
        return false;
    }
    const auto checks = effectiveChecksFor(pinned);
    const auto javaPath = normalizeJavaPath(launchJavaFor(pinned));
    const bool affects = launchTargetIsCurrent(pinned);
    if (javaPath.size() == 0) {
        const auto reason = InstancesText(i18n::message("instance.launch.reason.java_missing"));
        const auto suggestion = InstancesText(i18n::message("instance.launch.suggestion.java_missing"));
        failLaunchBeforeStart(i18n::message("instance.launch.title.java_missing"), reason, suggestion,
                              { prefixedText("instance.report.reason_prefix", reason),
                                prefixedText("instance.report.suggestion_prefix", suggestion) },
                              i18n::message("instance.badge.needs_action"), 2, affects);
        return false;
    }
    // 实例指定的 Java 先在启动前核对：版本不符仅在开启 Java 版本验证时阻止；
    // 缺失、不可识别或架构不符始终阻止（路径与进程安全）。
    if (pinned.hasJavaChoice()) {
        JavaRequirement requirement;
        QString requirementError;
        if (!readJavaRequirement(pinned.versionDirectory, &requirement, &requirementError)) {
            const auto suggestion = InstancesText(i18n::message("instance.java.hint.follow_or_check_first"));
            const QVector<InstancesText> report{
                InstancesText(i18n::message("instance.error.designated_java_unverifiable",
                                            {pinned.name})),
                InstancesText::raw(requirementError),
                InstancesText(i18n::message("instance.java.tip.designated_runtime",
                                            {nativePath(pinned.javaChoice)})),
                suggestion,
            };
            failLaunchBeforeStart(i18n::message("instance.launch.title.java_unverifiable"),
                                  prefixedText("instance.report.blocked_prefix",
                                               InstancesText::raw(requirementError)),
                                  suggestion, report, i18n::message("instance.badge.needs_action"),
                                  2, affects);
            refreshInstanceJava();
            return false;
        }
        const auto verification = verifyJavaRuntime(pinned.javaChoice, requirement);
        const bool versionAllowed = !checks.verifyJava
            && verification.problem == JavaProblem::VersionMismatch;
        if (!verification.ok && !versionAllowed) {
            const auto choices = compatibleChoicesFor(pinned, requirement);
            m_javaChoiceRuntimes = choices;
            const auto suggestion = InstancesText(i18n::message(
                "instance.java.hint.follow_or_choose_compatible"));
            const QVector<InstancesText> report{
                InstancesText(i18n::message("instance.launch.report.blocked_java_unusable",
                                            {pinned.name, pinned.gameVersion})),
                InstancesText::raw(verification.message),
                InstancesText(i18n::message("instance.java.tip.designated_runtime",
                                            {nativePath(pinned.javaChoice)})),
                InstancesText(i18n::message("instance.java.requirement",
                                            {requirement.major, requirement.architecture})),
                joinedText(javaChoiceLines(choices)),
                suggestion,
            };
            failLaunchBeforeStart(i18n::message("instance.launch.title.java_problem"),
                                  prefixedText("instance.report.blocked_prefix",
                                               InstancesText::raw(verification.message)),
                                  suggestion, report, i18n::message("instance.badge.needs_action"),
                                  2, affects);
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
    m_launchPhaseText = i18n::message("instance.launch.phase.preparing");
    m_launchDetail = i18n::message("instance.launch.phase.checking_and_preparing");
    m_launchFailureReason.clear();
    m_launchSuggestion.clear();
    m_launchLogExcerpt.clear();
    m_failureReport.clear();
    m_diagnosticsCopyStatus.clear();
    ++m_launchCount;
    if (affects) {
        m_issues.clear();
        m_badgeText = i18n::message("instance.badge.preparing");
        m_badgeLevel = 0;
        m_statusText = i18n::message("instance.status.preparing_instance", {pinned.name});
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
            failed.error = readiness.issues.isEmpty() ? i18n::text("instance.error.precheck_failed")
                                                     : readiness.issues.join('\n');
            return failed;
        }
        if (prepare) return prepare(request, token);
        return prepareLaunch(request, RuntimeEnvironment::detected(), token);
    }));
    registerTask(QStringLiteral("launch"), QStringLiteral("launch"),
                 i18n::message("instance.task.launch"), [this] {
        cancelPendingLaunch(i18n::message("instance.launch.cancel.launcher_exit"));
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
        failAction(i18n::message("instance.error.stop_only_running"));
        return false;
    }
    if (m_launchPreparing) {
        cancelPendingLaunch(i18n::message("instance.launch.cancel.stopped"));
        return true;
    }
    if (m_launcher && m_launcher->running()) {
        setActionError({});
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
            m_statusText = i18n::message("instance.status.components_updated_stale", {item.name});
            emit statusChanged();
        } else {
            m_statusText = i18n::message("instance.status.components_updated", {item.name});
            emit statusChanged();
            emit reportChanged();
            emit diagnosticsChanged();
        }
        emit currentInstanceChanged();
    } else {
        m_statusText = i18n::message("instance.status.components_updated",
                                     {item.isValid() ? item.name : id});
        emit statusChanged();
    }
    emit launchAvailabilityChanged();
}

QVariantMap InstancesController::instanceDetails(const QString &id) const
{
    const auto item = m_store.instance(id);
    if (!item.isValid()) return {};
    InstancesText tip;
    const auto javaText = describeInstanceJava(item, effectiveChecksFor(item), &tip);
    return QVariantMap{
        {QStringLiteral("id"), item.id},
        {QStringLiteral("name"), item.name},
        {QStringLiteral("group"), item.group},
        {QStringLiteral("icon"), item.icon},
        {QStringLiteral("directory"), item.directory},
        {QStringLiteral("versionDirectory"), item.versionDirectory},
        {QStringLiteral("gameVersion"), item.gameVersion},
        {QStringLiteral("loaderText"), instanceLoaderText(item).render()},
        {QStringLiteral("javaChoice"), item.javaChoice},
        {QStringLiteral("javaText"), javaText.render()},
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
        failAction(i18n::message("instance.error.instance_not_found"));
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
                               ? InstancesText(i18n::message("instance.error.java_requirement_failed"))
                               : InstancesText::raw(requirementError));
                return false;
            }
            const auto checks = effectiveChecks(next.useGlobalChecks, next.verifyGame,
                                                next.verifyJava, m_globalChecks);
            const auto verification = verifyJavaRuntime(normalized, requirement);
            const bool versionAllowed = !checks.verifyJava
                && verification.problem == JavaProblem::VersionMismatch;
            if (!verification.ok && !versionAllowed) {
                failAction(InstancesText::raw(verification.message));
                return false;
            }
            next.javaChoice = verification.runtime.isValid() ? verification.runtime.executable
                                                             : normalized;
        }
    }
    QString error;
    if (!m_store.update(id, next, &error)) {
        failAction(error.isEmpty()
                       ? InstancesText(i18n::message("instance.error.save_instance_settings_failed"))
                       : InstancesText::raw(error));
        return false;
    }
    setActionError({});
    const auto saved = m_store.instance(id);
    // 正在准备的这个实例：Java 指定或有效开关变化会改变启动依据，立即取消准备。
    if (m_launchPreparing && m_launchDirect && m_runningInstanceId == id) {
        const auto updatedChecks = effectiveChecksFor(saved);
        if (updatedChecks != m_launchCheckOptions
            || !samePath(launchJavaFor(saved), m_launchCheckJava)) {
            cancelPendingLaunch(i18n::message("instance.launch.cancel.instance_settings_changed"));
        }
    } else if (javaChanged && m_launchPreparing && m_launchDirect && m_runningInstanceId == id) {
        cancelPendingLaunch(i18n::message("instance.launch.cancel.java_designation_changed"));
    }
    invalidateStaleReport();
    refreshModel();
    refreshInstanceJava();
    restoreBadge();
    setStatus(i18n::message("instance.status.instance_settings_saved", {saved.name}));
    emit instancesChanged();
    emit currentInstanceChanged();
    emit launchAvailabilityChanged();
    return true;
}

void InstancesController::cancelPendingLaunch(const InstancesText &reason)
{
    if (!m_launchPreparing) return;
    ++m_launchEpoch;
    if (m_launchCancel) m_launchCancel->cancel();
    if (m_runningInstanceId == m_launchTargetId) m_runningInstanceId.clear();
    m_launchDirect = false;
    m_launchTargetId.clear();
    m_launchCheck.reset();
    m_launchState = QStringLiteral("idle");
    m_launchPhaseText = i18n::message("instance.launch.phase.cancelled");
    m_launchDetail = i18n::message("instance.launch.detail.cancelled");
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
        m_launchPhaseText = i18n::message("instance.launch.phase.cancelled");
        m_launchDetail = i18n::message("instance.launch.detail.cancelled");
        if (affects) {
            if (m_report.ready()) {
                m_badgeText = i18n::message("instance.badge.passed");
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
                ? InstancesText(i18n::message("instance.launch.reason.target_deleted"))
                : (planChanged || javaChanged)
                    ? InstancesText(i18n::message("instance.launch.reason.components_changed"))
                    : InstancesText(i18n::message("instance.launch.reason.instance_settings_changed"));
            failLaunchBeforeStart(i18n::message("instance.launch.title.cancelled"), reason,
                                  i18n::message("instance.launch.suggestion.restart_instance"),
                                  { prefixedText("instance.report.reason_prefix", reason) },
                                  i18n::message("instance.badge.needs_action"), 2, affectsNow);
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
            const auto reason = issues.size() == 0
                ? InstancesText(i18n::message("instance.launch.reason.precheck_failed"))
                : InstancesText::raw(issues.join('\n'));
            const auto suggestion = recoverySuggestion(reason.render());
            QVector<InstancesText> report = rawTexts(issues);
            if (report.size() == 0) report << reason;
            failLaunchBeforeStart(i18n::message("instance.error.precheck_failed"), reason, suggestion,
                                  report, i18n::message("instance.badge.needs_action"), 2, affectsNow);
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
            m_badgeText = i18n::message("instance.badge.passed");
            m_badgeLevel = 1;
            // 检查备注来自检查模块（原文直通）；分隔符与后缀按当前语言重译。
            m_statusText = InstancesText::fromBuilder([notes = checkResult->notes] {
                if (notes.isEmpty()) return i18n::text("instance.status.precheck_passed_preparing");
                return notes.join(i18n::text("instance.report.note_separator"))
                    + i18n::text("instance.report.preparing_suffix");
            });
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
                ? InstancesText(i18n::message("instance.launch.reason.target_deleted"))
                : InstancesText(i18n::message("instance.launch.reason.components_changed"));
            failLaunchBeforeStart(i18n::message("instance.launch.title.cancelled"), reason,
                                  i18n::message("instance.launch.suggestion.restart_instance"),
                                  { prefixedText("instance.report.reason_prefix", reason) },
                                  i18n::message("instance.badge.needs_action"), 2, affects);
            return;
        }
    }
    // 成功：在拥有 QProcess 的线程异步启动；准备失败时通过 phaseChanged(Failed) 进入
    // 与普通启动失败相同的诊断与窗口路径，之后仍可重新发起启动。
    m_launchPhaseText = i18n::message("instance.launch.phase.starting_game");
    m_launcher->startPrepared(preparation);
    emit launchChanged();
    emit launchAvailabilityChanged();
}

void InstancesController::cancelLaunch()
{
    if (m_launchPreparing) {
        cancelPendingLaunch(i18n::message("instance.launch.detail.cancelled_generic"));
        return;
    }
    if (m_launcher->running()) m_launcher->stop();
}

void InstancesController::detachGame()
{
    if (m_launchPreparing) cancelPendingLaunch(i18n::message("instance.launch.detail.cancelled_generic"));
    const bool wasRunning = m_launcher->running();
    m_launcher->detach();
    m_runningInstanceId.clear();
    m_launchDirect = false;
    m_launchTargetId.clear();
    m_launchCheck.reset();
    if (wasRunning || m_launchState == QStringLiteral("running")
        || m_launchState == QStringLiteral("preparing")) {
        m_launchState = QStringLiteral("idle");
        m_launchPhaseText = i18n::message("instance.launch.phase.handed_to_system");
        m_launchDetail = i18n::message("instance.launch.detail.handed_to_system");
        m_badgeText = i18n::message("instance.badge.handed_to_system");
        m_badgeLevel = 0;
        m_statusText = i18n::message("instance.launch.detail.handed_to_system");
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
        m_launchPhaseText = i18n::message("instance.launch.phase.preparing");
        m_launchDetail = InstancesText::raw(detail);
        if (m_launchAffectsSelection) {
            m_badgeText = i18n::message("instance.badge.preparing");
            m_badgeLevel = 0;
            m_statusText = InstancesText::raw(detail);
        }
        break;
    case LaunchPhase::Starting:
        m_launchState = QStringLiteral("preparing");
        m_launchPhaseText = i18n::message("instance.launch.phase.game_starting");
        m_launchDetail = InstancesText::raw(detail);
        if (m_launchAffectsSelection) {
            m_badgeText = i18n::message("instance.badge.launching");
            m_badgeLevel = 0;
            m_statusText = InstancesText::raw(detail);
        }
        // 仅创建了 Java 进程：三种偏好都保留可操作窗口。
        m_windowPolicy.launchStarting();
        break;
    case LaunchPhase::Running:
        m_launchPreparing = false;
        m_launchState = QStringLiteral("running");
        m_launchPhaseText = i18n::message("instance.launch.phase.game_started");
        m_launchDetail = InstancesText::raw(detail);
        if (m_launchTargetId.size() > 0) m_runningInstanceId = m_launchTargetId;
        if (m_launchAffectsSelection) {
            m_badgeText = i18n::message("instance.badge.running");
            m_badgeLevel = 1;
            // 窗口策略偏好不变：状态提示按当前语言从当前偏好重算。
            m_statusText = InstancesText::fromBuilder([this] { return windowPreferenceHint(); });
        }
        // 取得游戏已开始运行的可信信号后才执行窗口动作。
        m_windowPolicy.launchSucceeded();
        break;
    case LaunchPhase::Failed: {
        // 启动成功前失败（含提前退出）：保留可操作窗口，显示原因、恢复建议和脱敏日志。
        m_launchPreparing = false;
        m_launchCancel.reset();
        // 失败原因与日志来自启动模块与游戏进程：原文直通、保持脱敏；说明前缀按当前语言重译。
        const auto reason = InstancesText::raw(redactSecrets(detail));
        const auto suggestion = recoverySuggestion(reason.render(), m_launcher->failureKind());
        const auto excerpt = m_launcher->logExcerpt();
        const auto excerptText = excerpt.isEmpty()
            ? InstancesText(i18n::message("instance.report.no_output"))
            : InstancesText::raw(excerpt);
        QVector<InstancesText> report{
            prefixedText("instance.report.reason_prefix", reason),
            prefixedText("instance.report.suggestion_prefix", suggestion),
            InstancesText::fromBuilder([excerptText] {
                return i18n::text("instance.report.log_prefix") + excerptText.render();
            }),
        };
        if (!m_launcher->logPath().isEmpty()) {
            report << prefixedText("instance.report.log_file_prefix",
                                   InstancesText::raw(m_launcher->logPath()));
        }
        m_launchState = QStringLiteral("failed");
        m_launchPhaseText = i18n::message("instance.badge.launch_failed");
        m_launchDetail = reason;
        m_launchFailureReason = reason;
        m_launchSuggestion = suggestion;
        m_launchLogExcerpt = excerpt;
        m_failureReport = report;
        if (m_runningInstanceId == m_launchTargetId) m_runningInstanceId.clear();
        if (m_launchAffectsSelection) {
            m_issues = report;
            m_badgeText = i18n::message("instance.badge.launch_failed");
            m_badgeLevel = 3;
            m_statusText = InstancesText::fromBuilder([reason] { return firstLine(reason.render()); });
        }
        m_windowPolicy.launchFailed();
        break;
    }
    case LaunchPhase::Exited:
        m_launchPreparing = false;
        m_launchCancel.reset();
        m_launchState = QStringLiteral("idle");
        m_launchPhaseText = i18n::message("instance.launch.phase.exited");
        m_launchDetail = InstancesText::raw(detail);
        if (m_runningInstanceId == m_launchTargetId) m_runningInstanceId.clear();
        if (m_launchAffectsSelection) {
            m_badgeText = i18n::message("instance.badge.exited");
            m_badgeLevel = 0;
            m_statusText = InstancesText::raw(detail);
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
        failAction(i18n::message("instance.diagnostics.clipboard_unavailable"));
        return false;
    }
    m_diagnosticsCopyStatus = i18n::message("instance.diagnostics.copied");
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
    if (m_launchPreparing) {
        cancelPendingLaunch(i18n::message("instance.launch.cancel.selection_or_identity_changed"));
    }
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
        // 版本清单模块已把原因保存为稳定键消息（外部取数错误为原文），读取时按当前语言渲染。
        m_versionsError = !result.errorMessage.isEmpty()
            ? InstancesText(result.errorMessage)
            : (result.error.isEmpty()
                   ? InstancesText(i18n::message("instance.error.version_catalog_unreadable"))
                   : InstancesText::raw(result.error));
    }
    emit versionsChanged();
}

bool InstancesController::cancelBackgroundWorkAndWait(int waitMs)
{
    // 取消自有后台工作：启动准备、就绪检查与版本清单；就绪检查可能运行在全局池（无法强制取消）。
    cancelPendingLaunch(i18n::message("instance.launch.cancel.launcher_exit"));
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
        setStatus(i18n::message("instance.status.version_installed_check_later",
                                {nativePath(versionDirectory)}));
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
        failAction(i18n::message("instance.error.version_installed_instance_failed", {error}));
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
        failAction(i18n::message("instance.error.imported_instance_not_saved"));
        refresh();
        return;
    }
    m_store.select(instanceId);
    setActionError({});
    m_launchSuppressed = false;
    cancelPendingLaunch(i18n::message("instance.launch.cancel.before_import"));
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
    setStatus(i18n::message("instance.status.instance_imported", {created.name}));
}
