#include "importcontroller.h"

#include "i18n.h"
#include "onboarding.h"

#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>
#include <QStandardPaths>
#include <QThreadPool>
#include <QVariantMap>
#include <QtConcurrentRun>

namespace {

QString resolveJavaExecutable(const QString &raw)
{
    const auto trimmed = raw.trimmed();
    if (trimmed.isEmpty()) return {};
    const QFileInfo info(QDir::fromNativeSeparators(trimmed));
    if (info.isDir()) {
        QString executable = info.absoluteFilePath() + QStringLiteral("/bin/java");
#ifdef Q_OS_WIN
        executable += QStringLiteral(".exe");
#endif
        return executable;
    }
    return info.absoluteFilePath();
}

QString previewKindName(ImportKind kind)
{
    switch (kind) {
    case ImportKind::VersionFolder: return QStringLiteral("version");
    case ImportKind::GameDirectory: return QStringLiteral("game");
    case ImportKind::ZipArchive: return QStringLiteral("zip");
    }
    return {};
}

} // namespace

ImportController::ImportController(const ImportControllerOptions &options, QObject *parent)
    : QObject(parent)
    , m_store(options.instancesFile, options.instancesRoot)
    , m_app(&m_store)
    , m_setup(options.setup)
    , m_javaExecutable(options.javaExecutable)
{
    m_pool = new QThreadPool(this);
    m_pool->setMaxThreadCount(1);
    if (m_javaExecutable.trimmed().isEmpty() && options.readOnboardingJava) {
        const auto setup = loadOnboardingSettings();
        m_javaExecutable = setup.javaPath;
        if (m_javaExecutable.trimmed().isEmpty())
            m_javaExecutable = QStandardPaths::findExecutable(QStringLiteral("java"));
    }
    connect(&m_importWatcher, &QFutureWatcher<ImportApp::Result>::finished, this,
            &ImportController::importJobFinished);
    // 语言热切换：已保存的状态文案（Message）在 getter 重新渲染。只发只读展示通知，
    // 不发 previewChanged/itemsChanged/resultChanged，避免面板重算建议名称、取消选项或导入结果。
    if (I18n *context = I18n::instance()) {
        connect(context, &I18n::languageChanged, this, [this] { emit retranslated(); });
    }
}

ImportController::~ImportController()
{
    m_destroying = true;
    if (m_cancelFlag) m_cancelFlag->store(true);
    disconnect(&m_importWatcher, nullptr, this, nullptr);
    if (m_pool) {
        m_pool->clear();
        m_pool->waitForDone(5000);
    }
}

void ImportController::setImportSetup(const ImportSetup &setup)
{
    m_setup = setup;
    if (m_preview.valid()) refreshItemState();
}

void ImportController::setJavaExecutableProvider(std::function<QString()> provider)
{
    m_javaProvider = std::move(provider);
    if (m_preview.valid()) {
        refreshItemState();
        emit previewChanged();
    }
}

void ImportController::setOnImported(std::function<void(const QString &instanceId)> handler)
{
    m_onImported = std::move(handler);
}

QString ImportController::effectiveJavaExecutable() const
{
    if (m_javaProvider) return resolveJavaExecutable(m_javaProvider());
    return resolveJavaExecutable(m_javaExecutable);
}

bool ImportController::canImport() const
{
    if (m_importing || m_imported || !m_preview.valid()) return false;
    if (!m_preview.problems.isEmpty()) return false;
    return QFileInfo(effectiveJavaExecutable()).isFile();
}

void ImportController::setStatus(const i18n::Message &text)
{
    if (m_statusText.render() == text.render()) return;
    m_statusText = text;
    emit statusChanged();
}

void ImportController::reset()
{
    if (m_importing) cancelImport();
    m_sourcePath.clear();
    m_targetName.clear();
    m_preview = ImportPreview{};
    m_previewReady = false;
    m_previewKind.clear();
    m_previewVersion.clear();
    m_summary.clear();
    m_problems.clear();
    m_problemsText.clear();
    m_problemsLevel = 0;
    m_versions.clear();
    m_selectedVersion.clear();
    m_selected.clear();
    m_items.clear();
    m_selectedItems.clear();
    m_copyCount = 0;
    m_copyBytes = 0;
    m_copySizeText.clear();
    m_reuseCount = 0;
    m_pendingCount = 0;
    m_statusText.clear();
    m_progressText.clear();
    m_progressCurrent = 0;
    m_progressTotal = 0;
    m_resultText.clear();
    m_error.clear();
    m_canceled = false;
    m_imported = false;
    m_importedInstanceId.clear();
    m_importedInstanceName.clear();
    emit sourcePathChanged();
    emit targetNameChanged();
    emit previewChanged();
    emit itemsChanged();
    emit statusChanged();
    emit resultChanged();
}

void ImportController::setSourcePath(const QString &path)
{
    if (path == m_sourcePath) return;
    m_sourcePath = path;
    if (!m_importing) {
        // 来源改变后旧预览作废，避免按过期的内容导入（沿用 ImportDialog 语义）。
        m_preview = ImportPreview{};
        m_previewReady = false;
        m_previewKind.clear();
        m_previewVersion.clear();
        m_summary.clear();
        m_problems.clear();
        m_problemsText.clear();
        m_problemsLevel = 0;
        m_versions.clear();
        m_selectedVersion.clear();
        m_selected.clear();
        m_items.clear();
        m_selectedItems.clear();
        m_copyCount = 0;
        m_copyBytes = 0;
        m_copySizeText.clear();
        m_reuseCount = 0;
        m_pendingCount = 0;
        m_statusText.clear();
        m_resultText.clear();
        m_error.clear();
        m_canceled = false;
        m_imported = false;
        m_importedInstanceId.clear();
        m_importedInstanceName.clear();
        emit previewChanged();
        emit itemsChanged();
        emit resultChanged();
        emit statusChanged();
    }
    emit sourcePathChanged();
}

void ImportController::setTargetName(const QString &name)
{
    if (name == m_targetName) return;
    m_targetName = name;
    emit targetNameChanged();
}

void ImportController::setJavaExecutable(const QString &path)
{
    if (path == m_javaExecutable) return;
    m_javaExecutable = path;
    if (m_preview.valid()) {
        refreshItemState();
        emit previewChanged();
    }
    emit javaExecutableChanged();
}

void ImportController::refreshItemState()
{
    m_items.clear();
    m_selectedItems.clear();
    m_copyCount = 0;
    m_copyBytes = 0;
    m_reuseCount = 0;
    for (const auto &item : m_preview.items) {
        QVariantMap map;
        map.insert(QStringLiteral("relativePath"), item.relativePath);
        map.insert(QStringLiteral("kindName"), importItemKindName(item.kind));
        map.insert(QStringLiteral("size"), item.size);
        map.insert(QStringLiteral("sizeText"), importSizeText(item.size));
        map.insert(QStringLiteral("writable"), item.writable);
        const bool checked = item.writable && m_selected.contains(item.relativePath);
        map.insert(QStringLiteral("checked"), checked);
        m_items << map;
        if (item.writable) {
            ++m_copyCount;
            m_copyBytes += item.size;
            if (checked) m_selectedItems << item.relativePath;
        } else {
            ++m_reuseCount;
        }
    }
    m_copySizeText = importSizeText(m_copyBytes);
    m_pendingCount = m_preview.pending.size();
    m_versions = m_preview.versions;
    m_selectedVersion = m_preview.versionDirectory;
    m_previewVersion = m_preview.version;
    m_previewKind = previewKindName(m_preview.kind);

    // 摘要与可导入说明沿用经典 ImportDialog::showProblems 的语义。
    if (m_preview.kind == ImportKind::ZipArchive) {
        const auto source = m_preview.inheritedFrom.isEmpty()
            ? i18n::text("imports.archive.source_standalone")
            : i18n::text("imports.archive.source_inherited").arg(m_preview.inheritedFrom);
        const auto reuse = m_preview.reuseRoot.isEmpty()
            ? i18n::text("imports.archive.reuse_none")
            : i18n::text("imports.archive.reuse_root").arg(m_preview.reuseRoot);
        m_summary = m_preview.canPrepare
            ? i18n::message("imports.summary.archive_preparable",
                            {m_preview.version.isEmpty() ? i18n::text("imports.common.unknown") : m_preview.version,
                             source, reuse, QString::number(m_preview.reusableFiles),
                             QString::number(m_preview.downloadFiles), importSizeText(m_preview.downloadBytes)})
            : i18n::message("imports.summary.archive_pending",
                            {m_preview.version.isEmpty() ? i18n::text("imports.common.unknown") : m_preview.version,
                             source, reuse, QString::number(m_reuseCount),
                             QString::number(m_preview.pending.size())});
    } else {
        m_summary = i18n::message("imports.summary.folder_import",
                                  {m_preview.version.isEmpty() ? i18n::text("imports.common.unknown") : m_preview.version,
                                   m_preview.versionDirectory.isEmpty()
                                       ? QString()
                                       : QFileInfo(m_preview.versionDirectory).fileName(),
                                   QString::number(m_reuseCount), QString::number(m_copyCount),
                                   m_copySizeText});
    }

    QStringList pending = m_preview.problems;
    if (!QFileInfo(effectiveJavaExecutable()).isFile())
        pending.prepend(i18n::text("imports.error.java_not_selected"));
    m_problems = pending;
    if (pending.isEmpty() && m_preview.pending.isEmpty()) {
        if (m_preview.canPrepare && m_preview.downloadFiles > 0) {
            m_problemsText = i18n::message("imports.status.archive_preparable",
                                           {QString::number(m_preview.downloadFiles),
                                            importSizeText(m_preview.downloadBytes),
                                            QString::number(m_preview.reusableFiles)});
            m_problemsLevel = 0;
        } else {
            m_problemsText = i18n::message("imports.status.files_ready");
            m_problemsLevel = 1;
        }
    } else if (pending.isEmpty()) {
        m_problemsText = i18n::message("imports.status.pending_items",
                                       {QString::number(m_preview.pending.size()),
                                        m_preview.pending.join(i18n::text("imports.list_separator"))});
        m_problemsLevel = 2;
    } else {
        m_problemsText = i18n::message("imports.status.problems",
                                       {QString::number(pending.size()), pending.join(i18n::text("imports.list_separator"))});
        m_problemsLevel = 2;
    }
}

bool ImportController::runPreview()
{
    if (m_importing) return false;
    m_store.load();
    m_preview = ImportPreview{};
    m_previewReady = false;
    m_previewKind.clear();
    m_previewVersion.clear();
    m_summary.clear();
    m_problems.clear();
    m_problemsText.clear();
    m_problemsLevel = 0;
    m_versions.clear();
    m_selectedVersion.clear();
    m_selected.clear();
    m_items.clear();
    m_selectedItems.clear();
    m_copyCount = 0;
    m_copyBytes = 0;
    m_copySizeText.clear();
    m_reuseCount = 0;
    m_pendingCount = 0;
    m_statusText.clear();
    m_resultText.clear();
    m_error.clear();
    m_canceled = false;
    m_imported = false;
    m_importedInstanceId.clear();
    m_importedInstanceName.clear();
    const auto source = m_sourcePath.trimmed();
    ImportPreviewOptions options;
    options.setup = m_setup;
    ImportPreview result;
    QString error;
    if (!m_app.preview(source, options, &result, &error)) {
        m_problems = result.problems;
        m_problemsText = error.isEmpty() ? i18n::message("imports.error.preview_failed") : i18n::Message::raw(error);
        m_problemsLevel = 2;
        emit previewChanged();
        emit itemsChanged();
        emit statusChanged();
        emit resultChanged();
        return false;
    }
    m_preview = result;
    m_previewReady = true;
    for (const auto &item : result.items) {
        if (item.writable) m_selected.insert(item.relativePath);
    }
    refreshItemState();
    m_statusText = i18n::message("imports.status.preview_ready", {result.versions.size()});
    emit previewChanged();
    emit itemsChanged();
    emit statusChanged();
    emit resultChanged();
    return true;
}

bool ImportController::preview()
{
    return runPreview();
}

bool ImportController::chooseVersion(const QString &versionDirectory)
{
    if (m_importing || versionDirectory.isEmpty()) return false;
    const auto source = m_sourcePath.trimmed();
    if (source.isEmpty()) return false;
    m_store.load();
    ImportPreviewOptions options;
    options.setup = m_setup;
    options.versionDirectory = versionDirectory;
    ImportPreview switched;
    QString error;
    if (!m_app.preview(source, options, &switched, &error)) {
        m_problemsText = error.isEmpty() ? i18n::message("imports.error.preview_version_failed") : i18n::Message::raw(error);
        m_problemsLevel = 2;
        emit previewChanged();
        return false;
    }
    m_preview = switched;
    m_previewReady = true;
    m_imported = false;
    m_canceled = false;
    m_resultText.clear();
    m_error.clear();
    m_selected.clear();
    for (const auto &item : switched.items) {
        if (item.writable) m_selected.insert(item.relativePath);
    }
    refreshItemState();
    m_statusText = i18n::message("imports.status.preview_ready", {switched.versions.size()});
    emit previewChanged();
    emit itemsChanged();
    emit statusChanged();
    emit resultChanged();
    return true;
}

void ImportController::setItemSelected(const QString &relativePath, bool selected)
{
    bool found = false;
    for (const auto &item : m_preview.items) {
        if (item.writable && item.relativePath == relativePath) {
            found = true;
            break;
        }
    }
    if (!found) return;
    const bool was = m_selected.contains(relativePath);
    if (was == selected) return;
    if (selected) m_selected.insert(relativePath);
    else m_selected.remove(relativePath);
    refreshItemState();
    emit itemsChanged();
    emit previewChanged();
}

void ImportController::startImport()
{
    // 导入进行中或本次已成功导入：不重复发起（清空/再次导入需先 reset 并重新预览）。
    if (m_importing || m_imported) return;
    m_error.clear();
    m_store.load();
    QString storageError;
    if (!m_store.storageAvailable(&storageError)) {
        m_error = i18n::Message::raw(storageError);
        emit resultChanged();
        return;
    }
    m_resultText.clear();
    m_canceled = false;
    if (!m_preview.valid()) {
        m_error = i18n::message("imports.error.preview_required");
        emit resultChanged();
        return;
    }
    if (!m_preview.problems.isEmpty()) {
        m_error = i18n::message("imports.error.pending_block_import", {m_preview.problems.value(0)});
        emit resultChanged();
        return;
    }
    const auto java = effectiveJavaExecutable();
    if (!QFileInfo(java).isFile()) {
        m_error = i18n::message("imports.error.java_select_on_home");
        emit resultChanged();
        return;
    }
    m_importing = true;
    m_imported = false;
    m_progressCurrent = 0;
    m_progressTotal = 0;
    m_progressText = m_preview.kind == ImportKind::ZipArchive
        ? i18n::message("imports.progress.preparing_archive")
        : i18n::message("imports.progress.copying_selected");
    auto cancel = std::make_shared<std::atomic_bool>(false);
    m_cancelFlag = cancel;
    emit importingChanged();
    emit progressChanged();
    emit resultChanged();
    emit previewChanged();

    const auto preview = m_preview;
    const auto selected = m_selectedItems;
    const auto targetName = m_targetName;
    QPointer<ImportController> guard(this);
    ImportApp *app = &m_app;
    m_importWatcher.setFuture(QtConcurrent::run(m_pool, [guard, app, preview, selected, targetName, java, cancel]() -> ImportApp::Result {
        const auto progress = [guard, cancel](int copying, int total) {
            if (cancel->load()) return false;
            if (guard) {
                QMetaObject::invokeMethod(guard.data(), [guard, copying, total] {
                    if (!guard) return;
                    guard->m_progressCurrent = copying;
                    guard->m_progressTotal = total;
                    guard->m_progressText = i18n::message("imports.progress.handling_files", {copying, total});
                    emit guard->progressChanged();
                }, Qt::QueuedConnection);
            }
            return !cancel->load();
        };
        return app->importSelected(preview, selected, targetName, java, progress);
    }));
}

void ImportController::cancelImport()
{
    if (!m_importing) return;
    if (m_cancelFlag && m_cancelFlag->load()) return; // 已经请求取消：不重复发进度更新/递归
    if (m_cancelFlag) m_cancelFlag->store(true);
    m_progressText = i18n::message("imports.progress.canceling");
    emit progressChanged();
}

void ImportController::refreshPreviewQuietly()
{
    // 失败或取消后重新核对来源：文件可能已被移走，待处理项要跟着更新；保留错误/结果文案。
    if (m_sourcePath.trimmed().isEmpty() || m_importing) return;
    m_store.load();
    ImportPreviewOptions options;
    options.setup = m_setup;
    ImportPreview refreshed;
    QString error;
    if (!m_app.preview(m_sourcePath.trimmed(), options, &refreshed, &error)) return;
    m_preview = refreshed;
    m_previewReady = true;
    m_selected.clear();
    for (const auto &item : refreshed.items) {
        if (item.writable) m_selected.insert(item.relativePath);
    }
    refreshItemState();
}

void ImportController::importJobFinished()
{
    if (m_destroying) return;
    const auto result = m_importWatcher.result();
    m_importing = false;
    m_cancelFlag.reset();
    m_progressText.clear();
    m_progressCurrent = 0;
    m_progressTotal = 0;
    emit importingChanged();
    emit progressChanged();
    if (result.ok) {
        m_imported = true;
        m_canceled = false;
        m_importedInstanceId = result.instance.id;
        m_importedInstanceName = result.instance.name;
        const QString pendingNote = m_preview.pending.isEmpty()
            ? QString()
            : i18n::text("imports.result.pending_note").arg(m_preview.pending.size());
        m_resultText = i18n::message(m_preview.kind == ImportKind::ZipArchive
                            ? "imports.result.archive_imported"
                            : "imports.result.folder_imported",
                           {result.instance.name, pendingNote});
        m_error.clear();
        emit resultChanged();
        emit previewChanged();
        emit importFinished(true);
        if (m_onImported) m_onImported(result.instance.id);
        emit instanceImported(result.instance.id);
        return;
    }
    m_imported = false;
    m_canceled = result.canceled;
    if (result.canceled) {
        m_error = result.error.isEmpty()
            ? i18n::message("imports.result.canceled")
            : i18n::Message::raw(result.error);
    } else {
        m_error = i18n::message("imports.result.failed",
                               {result.error.isEmpty() ? i18n::text("imports.error.import_unknown_failure") : result.error});
    }
    m_resultText.clear();
    refreshPreviewQuietly();
    emit resultChanged();
    emit previewChanged();
    emit itemsChanged();
    emit statusChanged();
    emit importFinished(false);
}
