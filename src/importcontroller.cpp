#include "importcontroller.h"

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

void ImportController::setStatus(const QString &text)
{
    if (m_statusText == text) return;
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
            ? QStringLiteral("独立版本描述")
            : QStringLiteral("继承 %1").arg(m_preview.inheritedFrom);
        const auto reuse = m_preview.reuseRoot.isEmpty()
            ? QStringLiteral("没有可复用的游戏目录")
            : QStringLiteral("复用 %1").arg(m_preview.reuseRoot);
        m_summary = m_preview.canPrepare
            ? QStringLiteral("实验版 %1 · %2 · %3 · 可复用 %4 项，需准备 %5 项 %6")
                  .arg(m_preview.version.isEmpty() ? QStringLiteral("未识别") : m_preview.version,
                       source, reuse, QString::number(m_preview.reusableFiles),
                       QString::number(m_preview.downloadFiles), importSizeText(m_preview.downloadBytes))
            : QStringLiteral("实验版 %1 · %2 · %3 · 只读复用 %4 项，待补 %5 项")
                  .arg(m_preview.version.isEmpty() ? QStringLiteral("未识别") : m_preview.version,
                       source, reuse, QString::number(m_reuseCount),
                       QString::number(m_preview.pending.size()));
    } else {
        m_summary = QStringLiteral("目标实例：%1 · %2 · 只读复用 %3 项（不复制），可复制 %4 项 %5")
                        .arg(m_preview.version.isEmpty() ? QStringLiteral("未识别") : m_preview.version,
                             m_preview.versionDirectory.isEmpty()
                                 ? QString()
                                 : QFileInfo(m_preview.versionDirectory).fileName(),
                             QString::number(m_reuseCount), QString::number(m_copyCount),
                             m_copySizeText);
    }

    QStringList pending = m_preview.problems;
    if (!QFileInfo(effectiveJavaExecutable()).isFile())
        pending.prepend(QStringLiteral("尚未选择可用的 Java 运行时"));
    m_problems = pending;
    if (pending.isEmpty() && m_preview.pending.isEmpty()) {
        if (m_preview.canPrepare && m_preview.downloadFiles > 0) {
            m_problemsText = QStringLiteral("可导入；将按版本描述声明的地址准备 %1 项（%2），已可复用 %3 项。")
                                 .arg(QString::number(m_preview.downloadFiles),
                                      importSizeText(m_preview.downloadBytes),
                                      QString::number(m_preview.reusableFiles));
            m_problemsLevel = 0;
        } else {
            m_problemsText = QStringLiteral("文件齐备，可启动。");
            m_problemsLevel = 1;
        }
    } else if (pending.isEmpty()) {
        m_problemsText = QStringLiteral("可导入；待补 %1 项：%2")
                             .arg(QString::number(m_preview.pending.size()),
                                  m_preview.pending.join(QStringLiteral("；")));
        m_problemsLevel = 2;
    } else {
        m_problemsText = QStringLiteral("待处理 %1 项：%2")
                             .arg(QString::number(pending.size()), pending.join(QStringLiteral("；")));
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
        m_problemsText = error.isEmpty() ? QStringLiteral("无法读取这个来源") : error;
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
    m_statusText = QStringLiteral("已识别 %1 个版本；确认内容后点「导入」。").arg(result.versions.size());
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
        m_problemsText = error.isEmpty() ? QStringLiteral("无法预览这个版本") : error;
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
    m_statusText = QStringLiteral("已识别 %1 个版本；确认内容后点「导入」。").arg(switched.versions.size());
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
    if (!m_store.storageAvailable(&m_error)) {
        emit resultChanged();
        return;
    }
    m_resultText.clear();
    m_canceled = false;
    if (!m_preview.valid()) {
        m_error = QStringLiteral("请先预览来源。");
        emit resultChanged();
        return;
    }
    if (!m_preview.problems.isEmpty()) {
        m_error = QStringLiteral("还有待处理项，暂时不能导入：") + m_preview.problems.value(0);
        emit resultChanged();
        return;
    }
    const auto java = effectiveJavaExecutable();
    if (!QFileInfo(java).isFile()) {
        m_error = QStringLiteral("请先在首页选择可用的 Java 运行时。");
        emit resultChanged();
        return;
    }
    m_importing = true;
    m_imported = false;
    m_progressCurrent = 0;
    m_progressTotal = 0;
    m_progressText = m_preview.kind == ImportKind::ZipArchive
        ? QStringLiteral("正在准备实验版内容…")
        : QStringLiteral("正在复制选定的内容…");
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
                    guard->m_progressText = QStringLiteral("正在处理 %1 / %2 个文件…").arg(copying).arg(total);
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
    m_progressText = QStringLiteral("正在取消；已复制的临时内容会被清理，原件不受影响。");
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
        const auto pendingNote = m_preview.pending.isEmpty()
            ? QString()
            : QStringLiteral("（待补 %1 项，补齐前启动会说明缺件）").arg(m_preview.pending.size());
        m_resultText = (m_preview.kind == ImportKind::ZipArchive
                            ? QStringLiteral("已导入实验版实例 %1%2；压缩包与已有实例保持原样。")
                            : QStringLiteral("已导入实例 %1%2；只复制了选定的内容，原件保持原样。"))
                           .arg(result.instance.name, pendingNote);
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
            ? QStringLiteral("已取消导入；原件和已有实例保持原样。")
            : result.error;
    } else {
        m_error = QStringLiteral("导入失败：%1")
                      .arg(result.error.isEmpty() ? QStringLiteral("无法完成导入") : result.error);
    }
    m_resultText.clear();
    refreshPreviewQuietly();
    emit resultChanged();
    emit previewChanged();
    emit itemsChanged();
    emit statusChanged();
    emit importFinished(false);
}
