#include "modscontroller.h"

#include "appcontroller.h"
#include "downloadsupport.h"
#include "i18n.h"
#include "java.h"
#include "onboarding.h"
#include "versionmeta.h"

#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QUrl>
#include <QtConcurrentRun>

namespace {

QString humanBytes(qint64 bytes)
{
    if (bytes < 0) return i18n::text("mods.size.unknown");
    if (bytes < 1024) return QString("%1 B").arg(bytes);
    if (bytes < 1024 * 1024) return QString("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
    return QString("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
}

QString javaExecutableFor(const GameInstance &instance, const QString &setupJava, QString *versionText,
                          int *majorOut)
{
    QString executable = instance.hasJavaChoice() ? instance.javaChoice : instance.javaExecutable;
    if (executable.isEmpty()) executable = setupJava.trimmed();
    if (majorOut) *majorOut = 0;
    if (versionText) versionText->clear();
    if (executable.isEmpty()) return {};
    const QFileInfo info(executable);
    if (info.isDir()) {
        executable = info.absoluteFilePath() + "/bin/java";
#ifdef Q_OS_WIN
        executable += ".exe";
#endif
    } else {
        executable = info.absoluteFilePath();
    }
    const JavaRuntime runtime = inspectJava(executable);
    if (runtime.major > 0) {
        if (majorOut) *majorOut = runtime.major;
        if (versionText) {
            *versionText = runtime.version.isEmpty() ? QString("Java %1").arg(runtime.major)
                                                     : i18n::text("mods.controller.java.version_label").arg(runtime.major).arg(runtime.version);
        }
    } else if (versionText) {
        *versionText = i18n::text("mods.controller.java.version_unknown");
    }
    return executable;
}

} // namespace

ModsController::ModsController(const ModDependencySetup &setup, AppController *app, QObject *parent)
    : QObject(parent)
    , m_setup(setup)
    , m_app(app)
{
    m_sourcePolicy = setup.sourcePolicy;
    m_pool.setMaxThreadCount(2);
    connect(&m_previewWatcher, &QFutureWatcher<ModDependencyPreview>::finished, this,
            &ModsController::previewFinished);
    connect(&m_installWatcher, &QFutureWatcher<ModDependencyInstallResult>::finished, this,
            &ModsController::installFinished);
    // 语言热切换：状态文案（i18n::Message）在 getter 重新渲染；按稳定状态数据重算摘要/清单，
    // 并通知绑定刷新。只读重算，不重读实例、不改选择。
    if (I18n *context = I18n::instance()) {
        connect(context, &I18n::languageChanged, this, [this] {
            recomputeTarget();
            if (m_preview.ok) {
                m_previewItems = buildPreviewItems(m_preview);
                m_previewNotes = m_preview.notes;
                m_previewSummary = buildPreviewSummary(m_preview);
                m_previewText = modDependencyPreviewText(m_preview);
            }
            emit instancesChanged();
            emit currentInstanceChanged();
            emit stateChanged();
            emit resultChanged();
            emit statusChanged();
        });
    }
    refresh();
}

ModsController::~ModsController()
{
    m_shuttingDown = true;
    if (m_cancelToken) m_cancelToken->cancel();
    clearTask();
    m_previewWatcher.disconnect(this);
    m_installWatcher.disconnect(this);
    m_pool.clear();
    m_pool.waitForDone(1500);
}

void ModsController::setModDependencySetup(const ModDependencySetup &setup)
{
    m_setup = setup;
    if (!setup.sourcePolicy.key().isEmpty()) m_sourcePolicy = setup.sourcePolicy;
}

void ModsController::setSourcePolicy(const DownloadSourcePolicy &policy)
{
    if (m_sourcePolicy.key() == policy.key()) return;
    m_sourcePolicy = policy;
    emit sourcePolicyChanged();
    if (busy()) return;
    // 来源策略变化会改变可下载的内容（例如锁定仅 BMCLAPI 时不会从 Modrinth 下载 Fabric API）：
    // 丢弃旧预览，提示玩家重新查询。
    if (m_state != "idle") {
        resetPreview();
        setStatus(i18n::message("mods.controller.status.source_policy_changed"));
    }
}

void ModsController::setAppController(AppController *app)
{
    m_app = app;
}

// ---- 实例与目标信息 ----

ModsController::InstanceInfo ModsController::describeInstance(const GameInstance &instance) const
{
    InstanceInfo info;
    info.id = instance.id;
    info.name = instance.name;
    info.gameVersion = instance.gameVersion;
    if (!instance.versionDirectory.isEmpty()) {
        mcmeta::LayeredVersion layered;
        QString error;
        if (mcmeta::resolveVersion(instance.versionDirectory, &layered, &error)) {
            info.loaderName = layered.loaderName;
            if (info.loaderName.isEmpty()) info.loaderName = i18n::text("mods.controller.instance.loader_none");
            if (info.gameVersion.isEmpty()) info.gameVersion = layered.baseId;
        } else {
            info.loaderName = i18n::text("mods.controller.instance.loader_unknown");
        }
    } else {
        info.loaderName = i18n::text("mods.controller.instance.loader_unknown");
    }
    const QString setupJava = loadOnboardingSettings().javaPath;
    int major = 0;
    QString javaVersionText;
    javaExecutableFor(instance, setupJava, &javaVersionText, &major);
    info.javaText = major > 0 ? javaVersionText : i18n::text("mods.controller.java.unrecognized");
    return info;
}

QVariantList ModsController::instanceOptions() const
{
    QVariantList options;
    for (const auto &instance : m_instances) {
        const InstanceInfo info = describeInstance(instance);
        QString label = info.name + i18n::text("mods.format.inline_separator") + info.gameVersion;
        if (!info.loaderName.isEmpty()) label += i18n::text("mods.format.inline_separator") + info.loaderName;
        QVariantMap item;
        item.insert("id", info.id);
        item.insert("label", label);
        item.insert("name", info.name);
        item.insert("gameVersion", info.gameVersion);
        item.insert("loaderName", info.loaderName);
        item.insert("javaText", info.javaText);
        item.insert("selected", info.id == m_currentInstanceId);
        options << item;
    }
    return options;
}

const GameInstance *ModsController::currentInstance() const
{
    for (const auto &instance : m_instances) {
        if (instance.id == m_currentInstanceId) return &instance;
    }
    return nullptr;
}

void ModsController::recomputeTarget()
{
    m_currentInstanceName.clear();
    m_modsDirectory.clear();
    m_versionDirectory.clear();
    m_gameVersion.clear();
    m_loaderName.clear();
    m_javaText.clear();
    const GameInstance *chosen = currentInstance();
    if (!chosen) return;
    const InstanceInfo info = describeInstance(*chosen);
    m_currentInstanceName = chosen->name;
    m_modsDirectory = chosen->modsDirectory();
    m_versionDirectory = chosen->versionDirectory;
    m_gameVersion = info.gameVersion.isEmpty() ? chosen->gameVersion : info.gameVersion;
    m_loaderName = info.loaderName;
    m_javaText = info.javaText;
}

void ModsController::refreshInstances()
{
    InstanceStore store;
    store.load();
    m_instances.clear();
    QStringList ids;
    for (const auto &instance : store.instances()) {
        if (!instance.isValid()) continue;
        m_instances << instance;
        ids << instance.id;
    }
    QString next = m_currentInstanceId;
    if (!ids.contains(next)) {
        const GameInstance selected = store.selected();
        if (selected.isValid() && ids.contains(selected.id)) {
            next = selected.id;
        } else if (!ids.isEmpty()) {
            next = ids.first();
        } else {
            next.clear();
        }
    }
    const bool changed = next != m_currentInstanceId;
    m_currentInstanceId = next;
    recomputeTarget();
    if (changed) resetPreview();
    emit instancesChanged();
    emit currentInstanceChanged();
    if (changed) emit stateChanged();
}

void ModsController::refresh()
{
    if (m_shuttingDown) return;
    if (busy()) {
        // 查询/补齐进行中不重载实例，完成后玩家可再次刷新。
        return;
    }
    refreshInstances();
}

bool ModsController::selectInstance(const QString &id)
{
    if (m_shuttingDown || id.isEmpty()) return false;
    if (busy()) {
        setStatus(i18n::message("mods.controller.status.busy_switch_instance"));
        return false;
    }
    const GameInstance *found = nullptr;
    for (const auto &instance : m_instances) {
        if (instance.id == id) {
            found = &instance;
            break;
        }
    }
    if (!found) {
        setStatus(i18n::message("mods.controller.status.instance_not_found"));
        return false;
    }
    if (id == m_currentInstanceId) return true;
    m_currentInstanceId = id;
    // 沿用首页的实例选择：切到哪个实例，下一次启动/首页也记住它（失败不阻止本页操作）。
    InstanceStore store;
    store.select(id);
    recomputeTarget();
    resetPreview();
    emit currentInstanceChanged();
    emit stateChanged();
    setStatus(i18n::message("mods.controller.status.instance_selected", {m_currentInstanceName}));
    return true;
}

ModDependencyTarget ModsController::buildTarget(const GameInstance &chosen) const
{
    ModDependencyTarget target;
    target.modsDirectory = chosen.modsDirectory();
    target.versionDirectory = chosen.versionDirectory;
    target.gameVersion = chosen.gameVersion;
    // 只读实例实际使用的 Java 版本来核对模组的 java 约束；不改变实例的 Java 指定。
    // 没有实例记录时退回设置页保存的 Java 路径（与 Home::addModsToInstance 的回落链一致）。
    const QString setupJava = loadOnboardingSettings().javaPath;
    QStringList candidates;
    if (chosen.hasJavaChoice()) candidates << chosen.javaChoice;
    if (!chosen.javaExecutable.isEmpty()) candidates << chosen.javaExecutable;
    if (!setupJava.trimmed().isEmpty()) candidates << setupJava.trimmed();
    for (const auto &candidate : candidates) {
        QString executable = candidate;
        const QFileInfo info(candidate);
        if (info.isDir()) {
            executable = info.absoluteFilePath() + "/bin/java";
#ifdef Q_OS_WIN
            executable += ".exe";
#endif
        } else {
            executable = info.absoluteFilePath();
        }
        const JavaRuntime runtime = inspectJava(executable);
        if (runtime.major > 0) {
            target.javaMajor = runtime.major;
            target.javaVersion = runtime.version;
            break;
        }
    }
    return target;
}

// ---- 模组文件选择 ----

QVariantList ModsController::modFiles() const
{
    QVariantList list;
    for (const auto &path : m_modFiles) {
        QVariantMap item;
        item.insert("path", path);
        item.insert("fileName", QFileInfo(path).fileName());
        list << item;
    }
    return list;
}

void ModsController::setModFiles(const QStringList &paths)
{
    if (m_shuttingDown || busy()) return;
    QStringList clean;
    for (const auto &raw : paths) {
        const QString path = QFileInfo(raw.trimmed()).absoluteFilePath();
        if (raw.trimmed().isEmpty() || clean.contains(path)) continue;
        clean << path;
    }
    if (clean == m_modFiles) return;
    m_modFiles = clean;
    resetPreview();
    emit modFilesChanged();
    emit stateChanged();
}

void ModsController::addModFile(const QString &path)
{
    if (m_shuttingDown || busy()) return;
    const QString clean = QFileInfo(path.trimmed()).absoluteFilePath();
    if (path.trimmed().isEmpty() || m_modFiles.contains(clean)) return;
    m_modFiles << clean;
    resetPreview();
    emit modFilesChanged();
    emit stateChanged();
}

void ModsController::removeModFile(const QString &path)
{
    if (m_shuttingDown || busy()) return;
    QStringList next;
    bool removed = false;
    for (const auto &existing : m_modFiles) {
        if (existing == path || existing == QFileInfo(path.trimmed()).absoluteFilePath()) {
            removed = true;
            continue;
        }
        next << existing;
    }
    if (!removed) return;
    m_modFiles = next;
    resetPreview();
    emit modFilesChanged();
    emit stateChanged();
}

void ModsController::clearModFiles()
{
    if (m_shuttingDown || busy()) return;
    if (m_modFiles.isEmpty()) return;
    m_modFiles.clear();
    resetPreview();
    emit modFilesChanged();
    emit stateChanged();
}

// ---- 查询与补齐 ----

bool ModsController::busy() const
{
    return m_state == "querying" || m_state == "installing" || m_state == "cancelling";
}

QString ModsController::progressText() const
{
    if (m_state == "querying") return i18n::text("mods.controller.progress.querying");
    if (m_state == "installing") return i18n::text("mods.controller.progress.installing");
    if (m_state == "cancelling") return i18n::text("mods.controller.progress.cancelling");
    return {};
}

bool ModsController::previewInstallable() const
{
    return m_preview.ok && m_preview.installable() && !m_preview.hasBlocking() && m_preview.hasChanges();
}

bool ModsController::canInstall() const
{
    return m_state == "preview" && previewInstallable();
}

QString ModsController::installBlockedReason() const
{
    if (m_state == "querying" || m_state == "installing" || m_state == "cancelling") return {};
    if (m_currentInstanceId.isEmpty() || !currentInstance()) return i18n::text("mods.controller.error.no_instance");
    if (m_currentInstanceId.isEmpty()) return i18n::text("mods.controller.error.no_instance");
    if (m_modFiles.isEmpty()) return i18n::text("mods.controller.error.no_files");
    if (m_state == "idle") return i18n::text("mods.controller.status.idle");
    if (m_state == "error") return m_errorText.render();
    if (m_state == "preview") {
        if (m_preview.hasBlocking()) return i18n::text("mods.controller.error.pending_items");
        if (!m_preview.installable()) return i18n::text("mods.controller.error.nothing_to_install");
        return {};
    }
    if (m_state == "ready") {
        if (m_preview.hasBlocking()) return i18n::text("mods.controller.error.pending_items");
        return i18n::text("mods.controller.error.ready_nothing_to_write");
    }
    if (m_state == "done") return i18n::text("mods.controller.status.done");
    if (m_state == "cancelled") return i18n::text("mods.controller.status.cancelled");
    return {};
}

QVariantList ModsController::buildPreviewItems(const ModDependencyPreview &preview) const
{
    QVariantList items;
    for (const auto &entry : preview.entries) {
        QVariantMap item;
        item.insert("id", entry.id);
        item.insert("name", entry.name.isEmpty() ? entry.id : entry.name);
        item.insert("role", entry.role);
        item.insert("roleLabel", modDependencyRoleLabel(entry.role));
        item.insert("state", entry.state);
        item.insert("stateLabel", modDependencyStateLabel(entry.state));
        item.insert("version", entry.version);
        item.insert("source", entry.source);
        item.insert("constraints", entry.constraints);
        item.insert("constraintsText", entry.constraints.join(i18n::text("mods.format.semicolon_separator")));
        item.insert("requiredBy", entry.requiredBy);
        item.insert("requiredByText", entry.requiredBy.join(i18n::text("mods.format.list_separator")));
        item.insert("fileName", entry.fileName);
        item.insert("size", entry.size);
        item.insert("sizeText", entry.size >= 0 ? humanBytes(entry.size)
                                                : (entry.installable ? i18n::text("mods.size.unknown") : QString()));
        item.insert("note", entry.note);
        item.insert("blocking", entry.blocking);
        item.insert("installable", entry.installable);
        item.insert("verifyAtConfirm", entry.verifyAtConfirm);
        items << item;
    }
    return items;
}

QString ModsController::buildPreviewSummary(const ModDependencyPreview &preview) const
{
    if (!preview.ok) return {};
    const int modsToAdd = preview.modsToAdd();
    const int deps = preview.dependenciesToDownload();
    const qint64 bytes = preview.downloadBytes();
    QStringList parts;
    parts << i18n::text("mods.controller.summary.mods_to_add").arg(modsToAdd);
    parts << i18n::text("mods.controller.summary.dependencies_to_download").arg(deps);
    if (bytes > 0) parts << i18n::text("mods.controller.summary.estimated_download").arg(humanBytes(bytes));
    if (preview.pendingVerificationCount() > 0)
        parts << i18n::text("mods.controller.summary.pending_verification").arg(preview.pendingVerificationCount());
    return parts.join(i18n::text("mods.format.inline_separator"));
}

QVariantMap ModsController::installResult() const
{
    QVariantMap map;
    map.insert("ok", m_installResult.ok);
    map.insert("error", m_installResult.error);
    map.insert("added", m_installResult.added);
    map.insert("reused", m_installResult.reused);
    map.insert("downloaded", m_installResult.downloaded);
    map.insert("bytes", m_installResult.bytes);
    map.insert("addedFiles", m_installResult.addedFiles);
    map.insert("reusedFiles", m_installResult.reusedFiles);
    map.insert("notes", m_installResult.notes);
    return map;
}

ModDependencySetup ModsController::workerSetup(const std::shared_ptr<DownloadCancel> &token) const
{
    ModDependencySetup setup = m_setup;
    setup.sourcePolicy = m_sourcePolicy;
    if (m_setup.fetch) {
        const auto fetch = m_setup.fetch;
        setup.fetch = [fetch, token](const QUrl &url, QByteArray *body, QString *error) {
            if (token && token->isCancelled()) {
                if (error) *error = i18n::text("mods.controller.error.cancelled");
                return false;
            }
            MetadataCancelScope scope(token);
            const bool ok = fetch(url, body, error);
            if (token && token->isCancelled()) {
                if (error) *error = i18n::text("mods.controller.error.cancelled");
                return false;
            }
            return ok;
        };
    }
    if (m_setup.download) {
        const auto download = m_setup.download;
        setup.download = [download, token](const QUrl &url, const DownloadResume &resume,
                                           DownloadResponse *response, QString *error) {
            if (token && token->isCancelled()) {
                if (error) *error = i18n::text("mods.controller.error.cancelled");
                return false;
            }
            DownloadResume scoped = resume;
            scoped.cancel = token;
            const bool ok = download(url, scoped, response, error);
            if (token && token->isCancelled()) {
                if (error) *error = i18n::text("mods.controller.error.cancelled");
                return false;
            }
            return ok;
        };
    }
    return setup;
}

void ModsController::clearTask()
{
    if (m_taskId.isEmpty()) return;
    if (m_app) m_app->removeCancelable(m_taskId);
    m_taskId.clear();
}

void ModsController::setStatus(const i18n::Message &text)
{
    if (m_statusText.render() == text.render()) return;
    m_statusText = text;
    emit statusChanged();
}

void ModsController::clearError()
{
    if (m_errorText.isEmpty() && m_errorSuggestion.isEmpty()) return;
    m_errorText.clear();
    m_errorSuggestion.clear();
    emit stateChanged();
}

void ModsController::setError(const i18n::Message &reason, const i18n::Message &suggestion,
                              const i18n::Message &status)
{
    m_state = "error";
    m_errorText = reason.isEmpty() ? i18n::message("mods.controller.error.generic_failure") : reason;
    m_errorSuggestion = suggestion;
    if (!status.isEmpty()) setStatus(status);
    emit stateChanged();
}

void ModsController::resetPreview()
{
    m_preview = ModDependencyPreview{};
    m_previewItems.clear();
    m_previewNotes.clear();
    m_previewSummary.clear();
    m_previewText.clear();
    m_errorText.clear();
    m_errorSuggestion.clear();
    m_installResult = ModDependencyInstallResult{};
    m_resultText.clear();
    m_addedFiles.clear();
    m_state = "idle";
    emit resultChanged();
}

void ModsController::query()
{
    if (m_shuttingDown) return;
    if (busy()) {
        setStatus(i18n::message("mods.controller.status.busy"));
        return;
    }
    const GameInstance *chosen = currentInstance();
    if (m_currentInstanceId.isEmpty() || !chosen) {
        m_preview = ModDependencyPreview{};
        m_previewItems.clear();
        setError(i18n::message("mods.controller.error.no_instance"), i18n::message("mods.controller.suggestion.create_instance"),
                 i18n::message("mods.controller.error.query_failed_status"));
        return;
    }
    if (m_modFiles.isEmpty()) {
        m_preview = ModDependencyPreview{};
        m_previewItems.clear();
        setError(i18n::message("mods.controller.error.no_files_selected"), i18n::message("mods.controller.suggestion.choose_files"),
                 i18n::message("mods.controller.error.query_failed_status"));
        return;
    }
    const ModDependencyTarget target = buildTarget(*chosen);
    if (target.modsDirectory.isEmpty() || target.versionDirectory.isEmpty()) {
        m_preview = ModDependencyPreview{};
        m_previewItems.clear();
        setError(target.modsDirectory.isEmpty()
                     ? i18n::message("mods.controller.error.instance_mods_dir_missing")
                     : i18n::message("mods.controller.error.instance_version_dir_missing"),
                 i18n::message("mods.controller.suggestion.recreate_instance"),
                 i18n::message("mods.controller.error.query_failed_status"));
        return;
    }
    m_errorText.clear();
    m_errorSuggestion.clear();
    m_preview = ModDependencyPreview{};
    m_previewItems.clear();
    m_previewNotes.clear();
    m_previewSummary.clear();
    m_previewText.clear();
    m_installResult = ModDependencyInstallResult{};
    m_resultText.clear();
    m_addedFiles.clear();
    m_cancelRequested = false;
    auto token = std::make_shared<DownloadCancel>();
    m_cancelToken = token;
    m_state = "querying";
    emit stateChanged();
    emit resultChanged();
    setStatus(i18n::message("mods.controller.progress.querying"));
    if (m_app) {
        QPointer<ModsController> guard(this);
        m_taskId = m_app->registerCancelableMessage("mods", i18n::message("mods.controller.task.label"), [guard] {
            if (guard) guard->cancel();
        });
    }
    const ModDependencySetup setup = workerSetup(token);
    const QStringList files = m_modFiles;
    m_previewWatcher.setFuture(QtConcurrent::run(&m_pool, [setup, target, files] {
        return ModDependencyApp(setup).preview(target, files);
    }));
}

void ModsController::start()
{
    if (m_shuttingDown) return;
    if (busy()) {
        setStatus(i18n::message("mods.controller.status.busy"));
        return;
    }
    if (m_state == "done") {
        setStatus(i18n::message("mods.controller.status.done_requery"));
        return;
    }
    if (m_state == "ready") {
        setStatus(i18n::message("mods.controller.error.ready_nothing_to_write"));
        return;
    }
    if (m_state == "idle") {
        setStatus(i18n::message("mods.controller.status.need_query_preview"));
        return;
    }
    if (!m_preview.ok) {
        setStatus(i18n::message("mods.controller.status.requery_preview"));
        return;
    }
    if (m_preview.hasBlocking()) {
        setError(i18n::message("mods.controller.error.pending_items"),
                 i18n::message("mods.controller.suggestion.resolve_pending"), i18n::message("mods.controller.error.install_failed_status"));
        return;
    }
    if (!previewInstallable()) {
        setError(i18n::message("mods.controller.error.nothing_to_install"), i18n::message("mods.controller.suggestion.reselect_and_query"),
                 i18n::message("mods.controller.error.install_failed_status"));
        return;
    }
    m_errorText.clear();
    m_errorSuggestion.clear();
    m_cancelRequested = false;
    auto token = std::make_shared<DownloadCancel>();
    m_cancelToken = token;
    m_state = "installing";
    m_installResult = ModDependencyInstallResult{};
    m_resultText.clear();
    m_addedFiles.clear();
    emit stateChanged();
    emit resultChanged();
    setStatus(i18n::message("mods.controller.progress.installing"));
    if (m_app) {
        QPointer<ModsController> guard(this);
        m_taskId = m_app->registerCancelableMessage("mods", i18n::message("mods.controller.task.label"), [guard] {
            if (guard) guard->cancel();
        });
    }
    const ModDependencySetup setup = workerSetup(token);
    const ModDependencyPreview preview = m_preview;
    m_installWatcher.setFuture(QtConcurrent::run(&m_pool, [setup, preview] {
        return ModDependencyApp(setup).confirm(preview);
    }));
}

void ModsController::cancel()
{
    if (m_shuttingDown) return;
    if (!busy() || m_state == "cancelling") return;
    m_cancelRequested = true;
    if (m_cancelToken) m_cancelToken->cancel();
    m_state = "cancelling";
    emit stateChanged();
    setStatus(i18n::message("mods.controller.progress.cancelling"));
}

void ModsController::retry()
{
    if (m_shuttingDown || busy()) return;
    if ((m_state == "error" || m_state == "cancelled") && previewInstallable()) {
        start();
        return;
    }
    query();
}

void ModsController::previewFinished()
{
    clearTask();
    if (m_shuttingDown) return;
    const ModDependencyPreview result = m_previewWatcher.result();
    const bool cancelled = m_cancelRequested;
    m_cancelRequested = false;
    m_cancelToken.reset();
    if (cancelled) {
        m_state = "cancelled";
        m_errorText.clear();
        m_errorSuggestion.clear();
        m_preview = ModDependencyPreview{};
        m_previewItems.clear();
        m_previewNotes.clear();
        m_previewSummary.clear();
        m_previewText.clear();
        setStatus(i18n::message("mods.controller.status.cancelled_query"));
        emit stateChanged();
        return;
    }
    m_preview = result;
    m_previewItems = buildPreviewItems(result);
    m_previewNotes = result.notes;
    m_previewSummary = buildPreviewSummary(result);
    m_previewText = modDependencyPreviewText(result);
    if (!result.ok) {
        m_state = "error";
        m_errorText = result.error.isEmpty() ? i18n::message("mods.controller.error.query_failed") : i18n::Message::raw(result.error);
        m_errorSuggestion = i18n::message("mods.controller.suggestion.query_retry");
        setStatus(i18n::message("mods.controller.error.query_failed"));
        emit stateChanged();
        return;
    }
    m_errorText.clear();
    m_errorSuggestion.clear();
    if (!result.hasBlocking() && !result.hasChanges()) {
        m_state = "ready";
        setStatus(i18n::message("mods.controller.status.ready_unchanged"));
    } else {
        // 存在待处理项时即使没有可下载项也停留在 preview：界面按清单展示冲突/受限项，
        // canInstall 为 false，installBlockedReason 说明原因。
        m_state = "preview";
        setStatus(result.hasBlocking()
                      ? i18n::message("mods.controller.status.preview_with_pending")
                      : i18n::message("mods.controller.status.preview_ready"));
    }
    emit stateChanged();
}

void ModsController::installFinished()
{
    clearTask();
    if (m_shuttingDown) return;
    const ModDependencyInstallResult result = m_installWatcher.result();
    const bool cancelled = m_cancelRequested;
    m_cancelRequested = false;
    m_cancelToken.reset();
    if (cancelled) {
        m_state = "cancelled";
        m_installResult = result;
        m_resultText = i18n::message("mods.controller.result.cancelled");
        m_errorText.clear();
        m_errorSuggestion.clear();
        setStatus(m_resultText);
        emit stateChanged();
        emit resultChanged();
        return;
    }
    m_installResult = result;
    m_addedFiles = result.addedFiles;
    if (result.ok) {
        m_state = "done";
        m_errorText.clear();
        m_errorSuggestion.clear();
        if (result.added == 0) {
            m_resultText = i18n::message("mods.controller.status.ready_unchanged");
        } else {
            m_resultText = i18n::message("mods.controller.result.installed",
                              {m_currentInstanceName, result.added, result.downloaded,
                               result.addedFiles.join(i18n::text("mods.format.list_separator"))});
        }
        setStatus(m_resultText);
    } else {
        m_state = "error";
        m_errorText = result.error.isEmpty() ? i18n::message("mods.controller.error.install_failed") : i18n::Message::raw(result.error);
        m_errorSuggestion = i18n::message("mods.controller.suggestion.install_retry");
        setStatus(i18n::message("mods.controller.status.install_failed_rolled_back"));
    }
    emit stateChanged();
    emit resultChanged();
}
