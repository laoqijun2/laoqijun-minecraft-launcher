#include "downloadcontroller.h"

#include "i18n.h"
#include "java.h"
#include "optifineinstall.h"
#include "versiontypes.h"

#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <QSet>
#include <QUrl>
#include <QtConcurrent>

#include <algorithm>
#include <chrono>
#include <utility>

namespace {

// 加载器安装前说明（与 CatalogDialog 的确认文案一致）：区分加载器与前置库。
QString loaderPrerequisiteNote(const QString &family)
{
    if (family == QStringLiteral("Fabric Loader"))
        return i18n::text("fetch.loader_note.fabric_api");
    if (family == QStringLiteral("Quilt Loader"))
        return i18n::text("fetch.loader_note.quilt_qsl");
    if (family == QStringLiteral("Forge"))
        return i18n::text("fetch.loader_note.forge");
    if (family == QStringLiteral("LiteLoader"))
        return i18n::text("fetch.loader_note.liteloader");
    if (family == QStringLiteral("Legacy Fabric"))
        return i18n::text("fetch.loader_note.legacy_fabric_api");
    if (family == QStringLiteral("NeoForge"))
        return i18n::text("fetch.loader_note.neoforge_prereq");
    return i18n::text("fetch.loader_note.generic_prereq");
}

QString compatibilityKeyFor(OptiFineCompatibilityStatus status)
{
    switch (status) {
    case OptiFineCompatibilityStatus::Compatible: return QStringLiteral("compatible");
    case OptiFineCompatibilityStatus::Conflict: return QStringLiteral("conflict");
    case OptiFineCompatibilityStatus::Insufficient: return QStringLiteral("insufficient");
    case OptiFineCompatibilityStatus::NotSelected: break;
    }
    return QStringLiteral("not-selected");
}

QString optiFineDisplayName(const OptiFineBuild &build)
{
    auto name = build.displayName.trimmed();
    if (name.startsWith(QStringLiteral("OptiFine "), Qt::CaseInsensitive))
        name = name.mid(QStringLiteral("OptiFine ").size()).trimmed();
    return name.isEmpty() ? build.build : name;
}

// 稳定键消息列表按当前语言渲染；消息列表为空（外部/子模块只给了已渲染文本）时原样返回。
QStringList renderMessages(const QVector<i18n::Message> &messages, const QStringList &fallback)
{
    if (messages.isEmpty()) return fallback;
    QStringList out;
    out.reserve(qMax(messages.size(), fallback.size()));
    for (const auto &message : messages) out << message.render();
    for (int i = messages.size(); i < fallback.size(); ++i) out << fallback.at(i);
    return out;
}

QString sourceNameFor(const QString &sourceKey, const QString &fallback)
{
    DownloadSource source = DownloadSource::Official;
    if (parseDownloadSource(sourceKey, &source)) return downloadSourceName(source);
    return fallback;
}

QString sourceModeNameFor(const QString &modeKey, const QString &fallback)
{
    DownloadSourceMode mode = DownloadSourceMode::Auto;
    if (parseDownloadSourceMode(modeKey, &mode)) return downloadSourceModeName(mode);
    return fallback;
}

} // namespace

DownloadController::DownloadController(QObject *parent)
    : DownloadController(CatalogSetup{}, InstallSetup{}, parent)
{
}

DownloadController::DownloadController(const CatalogSetup &catalog, const InstallSetup &install,
                                       QObject *parent)
    : QObject(parent)
    , m_catalogSetup(catalog)
    , m_installSetup(install)
{
    m_model = new VersionListModel(this);
    m_catalogSourceText = i18n::message("fetch.catalog.status.not_loaded");
    m_optiFineStatus = i18n::text("fetch.optifine.status.select_version");
    m_installBlockedReason = i18n::text("fetch.install.blocked.select_version_preview");
    // 语言热切换：只重译已保存状态并发出只读通知，不重新取数、不重新安装。
    if (I18n *context = I18n::instance())
        connect(context, &I18n::languageChanged, this, &DownloadController::retranslate);
}

DownloadController::~DownloadController()
{
    // 丢弃所有在途结果；取消安装并停止进度泵线程，后台任务自身会安全结束。
    ++m_catalogEpoch;
    ++m_previewEpoch;
    ++m_loaderEpoch;
    ++m_optiFineEpoch;
    ++m_installEpoch;
    if (m_cancel) m_cancel->cancel();
    stopProgressPump();
}

void DownloadController::setCatalogSetup(const CatalogSetup &setup)
{
    m_catalogSetup = setup;
}

void DownloadController::setInstallSetup(const InstallSetup &setup)
{
    const bool rootChanged = setup.gameRoot != m_installSetup.gameRoot;
    if (rootChanged && m_installing) return;
    m_installSetup = setup;
    if (rootChanged) {
        // 重试和逐文件恢复都携带上一次安装的绝对路径，不能写回备份。
        m_hasLastRequest = false;
        m_lastRequest = InstallRequest{};
        m_recoveries.clear();
        m_installState = QStringLiteral("idle");
        m_failMessage.clear();
        m_installGated = false;
        m_resultAvailable = false;
        m_lastResult = InstallResult{};
        m_lastProgress = DownloadProgress{};
        m_progressPhase.clear();
        emit installStateChanged();
        emit progressChanged();
        resetPreviewState();
        if (refreshPreview()) return;
    }
    // 安装位置/系统 Java 变化会影响确认数据与分组里的 Java 可复用判断。
    updateInstallGroups();
    updateConfirmation();
    updateInstallAvailability();
}

void DownloadController::setFetch(const CatalogFetch &fetch)
{
    m_catalogSetup.fetch = fetch;
    m_installSetup.fetch = fetch;
}

void DownloadController::setDownloadFetch(const DownloadFetch &download)
{
    m_installSetup.download = download;
    updateInstallAvailability();
}

void DownloadController::setDownloadOptions(const DownloadOptions &options)
{
    // cancel 与 recoveries 由控制器在每次安装时填写，不接受外部覆盖。
    m_downloadOptions = options;
    m_downloadOptions.cancel.reset();
    m_downloadOptions.recoveries.clear();
}

void DownloadController::retranslate()
{
    // 语言热切换：全部由稳定状态/稳定键消息重算；不重新取数、不重新安装，
    // 保留当前版本/加载器/OptiFine 选择、版本列表的搜索/过滤/折叠与编辑中的状态。
    // 单一状态消息（catalog/preview/package/进度/失败原因）在 getter 读取时渲染；
    // 复合文本（加载器状态、加载器族、OptiFine 列表与状态、安装分组、确认数据、
    // 安装可用性、安装结果摘要/错误/恢复动作/暂停文件）在此按当前语言重算。
    m_loaderStatus = buildLoaderStatus();
    // updateOptiFineState() 同时按当前语言重算 OptiFine 列表/状态、加载器族、安装分组、
    // 确认数据与安装可用性，并发出对应的只读通知（不取数、不安装、不改选择）。
    updateOptiFineState();
    // 只发只读 UI 通知：不触发加载、预览、安装或清空编辑；未变化的状态不重复广播。
    emit catalogChanged();
    emit selectionChanged();
    emit previewChanged();
    emit loaderSelectionChanged();
    emit installStateChanged();
    emit progressChanged();
}

// ============================================================================
// 版本清单
// ============================================================================

const CatalogVersion *DownloadController::findVersion(const QString &id) const
{
    const auto it = m_versionLookup.constFind(id);
    if (it == m_versionLookup.constEnd()) return nullptr;
    return &it->version;
}

QString DownloadController::autoVersionTarget() const
{
    if (m_autoVersion == QStringLiteral("latestRelease")) {
        if (!m_catalog.latestRelease.isEmpty() && m_versionLookup.contains(m_catalog.latestRelease))
            return m_catalog.latestRelease;
    } else if (m_autoVersion == QStringLiteral("latestSnapshot")) {
        if (!m_catalog.latestSnapshot.isEmpty() && m_versionLookup.contains(m_catalog.latestSnapshot))
            return m_catalog.latestSnapshot;
    }
    return {};
}

void DownloadController::loadCatalog()
{
    ++m_catalogEpoch;
    const quint64 epoch = m_catalogEpoch;
    m_catalogLoading = true;
    m_catalogError.clear();
    emit catalogChanged();
    const CatalogFetch fetch = m_catalogSetup.fetch;
    const CatalogCache cache = m_catalogSetup.cache;
    const DownloadSourcePolicy source = m_catalogSetup.source;
    if (!fetch) {
        m_catalogLoading = false;
        m_catalogError = i18n::message("fetch.catalog.error.not_configured");
        emit catalogChanged();
        return;
    }
    auto *watcher = new QFutureWatcher<Catalog>(this);
    m_catalogWatcher = watcher;
    connect(watcher, &QFutureWatcher<Catalog>::finished, this, [this, watcher, epoch] {
        if (m_catalogWatcher == watcher) m_catalogWatcher = nullptr;
        watcher->deleteLater();
        if (epoch != m_catalogEpoch) return;  // 已取消或已有更新的取数：丢弃过期结果
        applyCatalog(watcher->result());
    });
    // loadCatalog 自身已返回后台任务的结果，直接交给 watcher（结果回到本线程后才应用）。
    watcher->setFuture(::loadCatalog(fetch, cache, source));
}

void DownloadController::refresh()
{
    loadCatalog();
}

void DownloadController::cancelLoad()
{
    if (!m_catalogLoading) return;
    // 取数接缝没有取消参数：作废本次请求的结果（epoch 递增），界面立即回到未加载状态。
    ++m_catalogEpoch;
    m_catalogLoading = false;
    m_catalogError.clear();
    emit catalogChanged();
}

void DownloadController::applyCatalog(const Catalog &catalog)
{
    m_catalog = catalog;
    m_catalogLoading = false;
    m_catalogLoaded = catalog.ok();
    m_catalogError = catalog.errorMessage.isEmpty() ? i18n::Message::raw(catalog.error)
                                                    : catalog.errorMessage;
    m_catalogEmpty = catalog.ok() && catalog.versions.isEmpty();
    m_catalogNotes = catalog.notes;
    m_catalogNoteMessages = catalog.noteMessages;
    if (catalog.ok()) {
        m_catalogSourceText = catalog.fromCache
            ? i18n::message("fetch.catalog.source.local_cache")
            : i18n::message("fetch.catalog.source.online");
        m_model->setVersions(catalog.versions, catalog.latestRelease, catalog.latestSnapshot);
        m_versionLookup.clear();
        for (const auto &version : catalog.versions) {
            VersionEntry entry;
            entry.version = version;
            entry.classification = VersionClassifier::classify(version);
            m_versionLookup.insert(version.id, entry);
        }
    } else if (m_model->versionCount() == 0) {
        m_catalogSourceText = i18n::message("fetch.catalog.status.failed");
    }
    emit catalogChanged();
    if (!catalog.ok()) return;
    // 清单就绪后：自动安装优先选最新正式版/最新快照；否则保留仍存在的当前选择。
    if (!m_autoVersion.isEmpty()) {
        const auto target = autoVersionTarget();
        if (target.isEmpty()) {
            clearSelection();
        } else if (target == m_selectedVersionId) {
            refreshSelection();
        } else {
            selectVersionInternal(target, true);
        }
    } else if (!m_selectedVersionId.isEmpty()) {
        if (m_versionLookup.contains(m_selectedVersionId)) refreshSelection();
        else clearSelection();
    }
}

// ============================================================================
// 选择与预览
// ============================================================================

QVariantMap DownloadController::selectedVersion() const
{
    QVariantMap map;
    if (m_selectedVersionId.isEmpty()) return map;
    const auto cls = VersionClassifier::classify(m_selectedVersion);
    map.insert(QStringLiteral("id"), m_selectedVersion.id);
    map.insert(QStringLiteral("type"), m_selectedVersion.type);
    map.insert(QStringLiteral("tag"), cls.tagLabel);
    map.insert(QStringLiteral("tagKey"), cls.tagKey);
    map.insert(QStringLiteral("partition"), cls.partitionLabel);
    map.insert(QStringLiteral("partitionKey"), cls.partitionKey);
    map.insert(QStringLiteral("releaseDate"), versionReleaseDate(m_selectedVersion.releaseTime));
    map.insert(QStringLiteral("isLatestRelease"),
               !m_catalog.latestRelease.isEmpty() && m_selectedVersion.id == m_catalog.latestRelease);
    map.insert(QStringLiteral("isLatestSnapshot"),
               !m_catalog.latestSnapshot.isEmpty() && m_selectedVersion.id == m_catalog.latestSnapshot);
    return map;
}

void DownloadController::setAutoVersion(const QString &key)
{
    const auto lower = key.trimmed().toLower();
    QString canonical;
    if (lower == QStringLiteral("latestrelease") || lower == QStringLiteral("release")
        || lower == QStringLiteral("latest"))
        canonical = QStringLiteral("latestRelease");
    else if (lower == QStringLiteral("latestsnapshot") || lower == QStringLiteral("snapshot"))
        canonical = QStringLiteral("latestSnapshot");
    if (canonical != m_autoVersion) {
        m_autoVersion = canonical;
        emit autoVersionChanged();
    }
    if (canonical.isEmpty()) return;
    const auto target = autoVersionTarget();
    if (target.isEmpty()) return;
    if (target == m_selectedVersionId) {
        // 已经是目标版本：仅刷新预览/列表，不重置加载器与 OptiFine 选择。
        if (!m_preview.loaded && !m_previewLoading) refreshSelection();
        return;
    }
    selectVersionInternal(target, true);
}

void DownloadController::selectVersion(const QString &versionId)
{
    if (versionId.isEmpty()) {
        setAutoVersion(QString());
        clearSelection();
        return;
    }
    if (!m_versionLookup.contains(versionId)) return;
    // 手动选择版本后不再跟随自动安装的推荐版本。
    if (!m_autoVersion.isEmpty()) {
        m_autoVersion.clear();
        emit autoVersionChanged();
    }
    selectVersionInternal(versionId, true);
}

void DownloadController::selectVersionInternal(const QString &versionId, bool resetSelections)
{
    const auto it = m_versionLookup.constFind(versionId);
    if (it == m_versionLookup.constEnd()) {
        clearSelection();
        return;
    }
    const bool changed = (versionId != m_selectedVersionId);
    m_selectedVersion = it->version;
    m_selectedVersionId = versionId;
    if (changed || resetSelections) {
        if (changed) {
            // 换版本：沿用对话框语义，重置加载器、OptiFine、逐文件恢复选择与元数据换源授权。
            m_allowMetadataSwitch = m_catalogSetup.allowMetadataSourceSwitch;
            m_recoveries.clear();
            m_hasLastRequest = false;
            m_lastRequest = InstallRequest{};
            m_loaderKind = LoaderKind::None;
            m_loaderBuild.clear();
            m_optiFineBuild.clear();
            m_optiFinePackagePath.clear();
            m_optiFinePackageReady = false;
            m_optiFinePackageBytes = -1;
            m_optiFinePackageCached = false;
            m_optiFinePackageMessage.clear();
            m_optiFinePackageProblem.clear();
            m_optiFineCompat = OptiFineCompatibility{};
        }
    }
    resetPreviewState();
    emit selectionChanged();
    emit loaderSelectionChanged();
    emit optiFineChanged();
    reloadLoaders();
    reloadOptiFine(changed);
    requestPreview();
}

void DownloadController::refreshSelection()
{
    if (m_selectedVersionId.isEmpty() || !m_versionLookup.contains(m_selectedVersionId)) {
        clearSelection();
        return;
    }
    m_selectedVersion = m_versionLookup.value(m_selectedVersionId).version;
    resetPreviewState();
    emit selectionChanged();
    // 刷新清单时保留玩家已选的加载器/OptiFine，只重新取数并让预览核对是否仍可用。
    reloadLoaders();
    reloadOptiFine(false);
    requestPreview();
}

void DownloadController::clearSelection()
{
    ++m_previewEpoch;
    ++m_loaderEpoch;
    ++m_optiFineEpoch;
    m_selectedVersionId.clear();
    m_selectedVersion = CatalogVersion{};
    m_preview = VersionPreview{};
    m_previewLoading = false;
    m_previewError.clear();
    m_previewGated = false;
    m_previewGateError.clear();
    m_previewRecovery.clear();
    m_previewRecoveryMessages.clear();
    m_loaderCatalogs.clear();
    m_loadersLoading = false;
    m_loaderStatusOverride.clear();
    m_loaderStatus.clear();
    m_loaderFamilies.clear();
    m_loaderKind = LoaderKind::None;
    m_loaderBuild.clear();
    m_optiFineCatalog = OptiFineCatalog{};
    m_optiFineCatalogError.clear();
    m_optiFineLoading = false;
    m_optiFineBuild.clear();
    m_optiFinePackagePath.clear();
    m_optiFinePackageReady = false;
    m_optiFinePackageBytes = -1;
    m_optiFinePackageCached = false;
    m_optiFinePackageMessage.clear();
    m_optiFinePackageProblem.clear();
    m_optiFineStatus = i18n::text("fetch.optifine.status.select_version");
    m_optiFineBuilds.clear();
    m_optiFineCompat = OptiFineCompatibility{};
    m_allowMetadataSwitch = m_catalogSetup.allowMetadataSourceSwitch;
    emit selectionChanged();
    emit previewChanged();
    emit loadersChanged();
    emit loaderSelectionChanged();
    emit optiFineChanged();
    updateInstallGroups();
    updateConfirmation();
    updateInstallAvailability();
}

void DownloadController::resetPreviewState()
{
    ++m_previewEpoch;
    m_preview = VersionPreview{};
    m_previewLoading = false;
    m_previewError.clear();
    m_previewGated = false;
    m_previewGateError.clear();
    m_previewRecovery.clear();
    m_previewRecoveryMessages.clear();
    emit previewChanged();
}

QString DownloadController::catalogError() const
{
    return m_catalogError.render();
}

QString DownloadController::catalogSourceText() const
{
    return m_catalogSourceText.render();
}

QStringList DownloadController::catalogNotes() const
{
    return renderMessages(m_catalogNoteMessages, m_catalogNotes);
}

QString DownloadController::previewError() const
{
    return m_previewError.render();
}

QString DownloadController::previewGateError() const
{
    return m_previewGateError.render();
}

QStringList DownloadController::previewRecovery() const
{
    return renderMessages(m_previewRecoveryMessages, m_previewRecovery);
}

QString DownloadController::loaderError() const
{
    if (!m_preview.loaderErrorMessage.isEmpty()) return m_preview.loaderErrorMessage.render();
    return m_preview.loaderError;
}

QString DownloadController::optiFinePackageMessage() const
{
    return m_optiFinePackageMessage.render();
}

QString DownloadController::optiFinePackageProblem() const
{
    return m_optiFinePackageProblem.render();
}

bool DownloadController::previewBlocked() const
{
    if (m_selectedVersionId.isEmpty()) return false;
    if (m_previewLoading) return false;
    return !m_preview.loaded || !m_previewError.isEmpty() || m_previewGated;
}

QVariantMap DownloadController::preview() const
{
    QVariantMap map;
    const auto &p = m_preview;
    map.insert(QStringLiteral("id"), p.id.isEmpty() ? m_selectedVersionId : p.id);
    map.insert(QStringLiteral("type"), p.type);
    const auto cls = VersionClassifier::classify(p.id.isEmpty() ? m_selectedVersionId : p.id, p.type);
    map.insert(QStringLiteral("tag"), cls.tagLabel);
    map.insert(QStringLiteral("loaded"), p.loaded);
    map.insert(QStringLiteral("fromCache"), p.fromCache);
    map.insert(QStringLiteral("error"), previewError());
    map.insert(QStringLiteral("gated"), p.gated);
    // gateCategory 保存机器值；展示时按当前语言映射，原始值不进入文案表。
    map.insert(QStringLiteral("gateCategory"), installCategoryDisplayName(p.gateCategory));
    map.insert(QStringLiteral("gateError"), previewGateError());
    map.insert(QStringLiteral("recovery"), previewRecovery());
    map.insert(QStringLiteral("javaDeclared"), p.javaDeclared);
    map.insert(QStringLiteral("javaMajor"), p.javaMajor);
    map.insert(QStringLiteral("javaComponent"), p.javaComponent);
    QVariantList categories;
    for (const auto &category : p.categories) {
        QVariantMap entry;
        entry.insert(QStringLiteral("name"), installCategoryDisplayName(category.name));
        entry.insert(QStringLiteral("count"), category.count);
        entry.insert(QStringLiteral("bytes"), category.bytes);
        entry.insert(QStringLiteral("reusable"), category.reusable);
        entry.insert(QStringLiteral("reusableBytes"), category.reusableBytes);
        entry.insert(QStringLiteral("unknown"), category.unknown);
        entry.insert(QStringLiteral("bytesText"), formatInstallSize(category.bytes));
        entry.insert(QStringLiteral("summaryText"),
                     category.bytes < 0
                         ? i18n::text("fetch.preview.category_summary_unknown_size")
                               .arg(QString::number(category.count))
                         : i18n::text("fetch.preview.category_summary")
                               .arg(QString::number(category.count),
                                    formatInstallSize(category.bytes)));
        categories << entry;
    }
    map.insert(QStringLiteral("categories"), categories);
    map.insert(QStringLiteral("totalBytes"), p.totalBytes);
    map.insert(QStringLiteral("reusableBytes"), p.reusableBytes);
    map.insert(QStringLiteral("downloadBytes"), p.downloadBytes);
    map.insert(QStringLiteral("totalText"), formatInstallSize(p.totalBytes));
    map.insert(QStringLiteral("reusableText"), formatInstallSize(p.reusableBytes));
    map.insert(QStringLiteral("downloadText"), formatInstallSize(p.downloadBytes));
    map.insert(QStringLiteral("unknownItems"), p.unknownItems);
    map.insert(QStringLiteral("unknown"), renderMessages(p.unknownMessages, p.unknown));
    map.insert(QStringLiteral("notes"), renderMessages(p.noteMessages, p.notes));
    map.insert(QStringLiteral("clientPath"), p.clientPath);
    map.insert(QStringLiteral("assetIndexId"), p.assetIndexId);
    map.insert(QStringLiteral("loggingPath"), p.loggingPath);
    map.insert(QStringLiteral("loaderFamily"), p.loaderFamily);
    map.insert(QStringLiteral("loaderBuild"), p.loaderBuild);
    map.insert(QStringLiteral("loaderFullId"), p.loaderFullId);
    map.insert(QStringLiteral("loaderVersionDirectory"), p.loaderVersionDirectory);
    map.insert(QStringLiteral("loaderError"), loaderError());
    map.insert(QStringLiteral("previewLoading"), m_previewLoading);
    map.insert(QStringLiteral("previewReady"), previewReady());
    return map;
}

void DownloadController::requestPreview()
{
    if (m_selectedVersionId.isEmpty() || !m_versionLookup.contains(m_selectedVersionId)) return;
    ++m_previewEpoch;
    const quint64 epoch = m_previewEpoch;
    m_previewLoading = true;
    m_previewError.clear();
    m_previewGated = false;
    m_previewGateError.clear();
    m_previewRecovery.clear();
    emit previewChanged();
    updateInstallGroups();
    updateConfirmation();
    updateInstallAvailability();

    const CatalogVersion version = m_selectedVersion;
    const CatalogFetch fetch = m_catalogSetup.fetch;
    const CatalogCache cache = m_catalogSetup.cache;
    const QString reuseRoot = m_catalogSetup.reuseRoot;
    const QString gameRoot = m_installSetup.gameRoot;
    const DownloadSourcePolicy source = m_catalogSetup.source;
    const bool allowMetadata = m_allowMetadataSwitch;
    const QString loaderKey = m_loaderKind == LoaderKind::None ? QString() : loaderKindKey(m_loaderKind);
    const QString loaderBuild = m_loaderKind == LoaderKind::None ? QString() : m_loaderBuild;
    if (!fetch) {
        m_previewLoading = false;
        m_preview = VersionPreview{};
        m_previewError = i18n::message("fetch.preview.error.not_configured", {version.id});
        emit previewChanged();
        updateOptiFineState();
        return;
    }
    auto *watcher = new QFutureWatcher<VersionPreview>(this);
    m_previewWatcher = watcher;
    connect(watcher, &QFutureWatcher<VersionPreview>::finished, this, [this, watcher, epoch] {
        if (m_previewWatcher == watcher) m_previewWatcher = nullptr;
        watcher->deleteLater();
        if (epoch != m_previewEpoch) return;  // 已切换版本或已有更新的预览请求：丢弃过期结果
        applyPreview(watcher->result());
    });
    // previewVersion 自身已返回后台任务的结果。
    watcher->setFuture(::previewVersion(version, fetch, cache, reuseRoot, loaderKey, loaderBuild,
                                        gameRoot, source, allowMetadata));
}

void DownloadController::applyPreview(const VersionPreview &preview)
{
    m_previewLoading = false;
    m_preview = preview;
    const auto errorMessage = preview.errorMessage.isEmpty()
        ? i18n::Message::raw(preview.error) : preview.errorMessage;
    const auto gateMessage = preview.gateErrorMessage.isEmpty()
        ? i18n::Message::raw(preview.gateError) : preview.gateErrorMessage;
    m_previewRecovery = preview.recovery;
    m_previewRecoveryMessages = preview.recoveryMessages;
    if (preview.loaded) {
        m_previewError.clear();
        m_previewGated = preview.gated;
        m_previewGateError = preview.gated
            ? (preview.gateError.isEmpty() ? errorMessage : gateMessage)
            : i18n::Message();
    } else {
        m_previewError = preview.error.isEmpty()
            ? i18n::message("fetch.preview.error.failed") : errorMessage;
        m_previewGated = preview.gated;
        m_previewGateError = preview.gated
            ? (preview.gateError.isEmpty() ? m_previewError : gateMessage)
            : i18n::Message();
    }
    emit previewChanged();
    // 加载器可用性/组合可能改变 OptiFine 兼容结论、分组与安装可用性，统一在此刷新。
    updateOptiFineState();
}

bool DownloadController::refreshPreview()
{
    if (m_selectedVersionId.isEmpty()) return false;
    requestPreview();
    return true;
}

bool DownloadController::retryPreviewMetadata()
{
    if (m_selectedVersionId.isEmpty()) return false;
    // 玩家明确授权：仅为本次预览/安装所需的元数据临时改用另一来源；文件仍遵守锁定。
    m_allowMetadataSwitch = true;
    emit previewChanged();
    reloadLoaders();
    requestPreview();
    return true;
}

// ============================================================================
// 加载器
// ============================================================================

const LoaderCatalog *DownloadController::loaderCatalog(LoaderKind kind) const
{
    for (const auto &catalog : m_loaderCatalogs) {
        if (catalog.kind == kind) return &catalog;
    }
    return nullptr;
}

QString DownloadController::defaultLoaderBuild(LoaderKind kind) const
{
    const auto *catalog = loaderCatalog(kind);
    if (!catalog || catalog->entries.isEmpty()) return {};
    // Forge 优先官方推荐构建；其余加载器取最新稳定版，再退到第一个构建。
    if (kind == LoaderKind::Forge) {
        for (const auto &entry : catalog->entries) {
            if (entry.recommended) return entry.build;
        }
    }
    if (const auto *stable = catalog->latestStable()) return stable->build;
    return catalog->entries.first().build;
}

QString DownloadController::loaderFamilyKey() const
{
    if (m_loaderKind != LoaderKind::None) return loaderKindKey(m_loaderKind);
    // 只选 OptiFine 时族键为 optifine；其余为原版。
    if (!m_optiFineBuild.isEmpty()) return QStringLiteral("optifine");
    return QStringLiteral("none");
}

QString DownloadController::loaderFamily() const
{
    return loaderFamilyKey();
}

QString DownloadController::loaderFamilyName() const
{
    if (m_loaderKind != LoaderKind::None) {
        if (const auto *catalog = loaderCatalog(m_loaderKind)) {
            if (!catalog->familyName.isEmpty()) return catalog->familyName;
        }
        return loaderKindName(m_loaderKind);
    }
    if (!m_optiFineBuild.isEmpty()) return QStringLiteral("OptiFine");
    return i18n::text("fetch.loader.family.vanilla");
}

LoaderSelection DownloadController::loaderSelection() const
{
    LoaderSelection selection;
    if (m_loaderKind == LoaderKind::None) return selection;
    selection.kind = m_loaderKind;
    selection.build = m_loaderBuild;
    return selection;
}

void DownloadController::reloadLoaders()
{
    ++m_loaderEpoch;
    const quint64 epoch = m_loaderEpoch;
    m_loaderCatalogs.clear();
    m_loadersLoading = true;
    m_loaderStatusOverride = i18n::message("fetch.loader.status.loading");
    m_loaderStatus = m_loaderStatusOverride.render();
    rebuildLoaderFamilies();
    emit loadersChanged();
    const QString gameVersion = m_selectedVersionId;
    if (gameVersion.isEmpty()) {
        m_loadersLoading = false;
        return;
    }
    const CatalogFetch fetch = m_catalogSetup.fetch;
    if (!fetch) {
        m_loadersLoading = false;
        m_loaderStatusOverride = i18n::message("fetch.loader.error.not_configured");
        m_loaderStatus = m_loaderStatusOverride.render();
        rebuildLoaderFamilies();
        emit loadersChanged();
        return;
    }
    const CatalogCache cache = m_catalogSetup.cache;
    const DownloadSourcePolicy policy = m_catalogSetup.source;
    const bool allowMetadata = m_allowMetadataSwitch;
    auto *watcher = new QFutureWatcher<QVector<LoaderCatalog>>(this);
    m_loaderWatcher = watcher;
    connect(watcher, &QFutureWatcher<QVector<LoaderCatalog>>::finished, this,
            [this, watcher, epoch, gameVersion] {
                if (m_loaderWatcher == watcher) m_loaderWatcher = nullptr;
                watcher->deleteLater();
                if (epoch != m_loaderEpoch || gameVersion != m_selectedVersionId) return;
                applyLoaderCatalogs(watcher->result());
            });
    watcher->setFuture(QtConcurrent::run([fetch, cache, policy, allowMetadata, gameVersion] {
        // 加载器元数据按发布方与来源策略取数：锁定来源不提供时不向未授权来源发请求；
        // 各家族分别取数，一个没有适用发行版时其他仍可选择（与对话框一致）。
        const auto gatedFetch = policyLoaderFetch(fetch, policy, allowMetadata);
        QVector<LoaderCatalog> catalogs;
        catalogs.append(loadLoaderCatalog(LoaderKind::Fabric, gameVersion, gatedFetch, cache));
        catalogs.append(loadLoaderCatalog(LoaderKind::Quilt, gameVersion, gatedFetch, cache));
        catalogs.append(loadLoaderCatalog(LoaderKind::Forge, gameVersion, gatedFetch, cache));
        catalogs.append(loadLoaderCatalog(LoaderKind::NeoForge, gameVersion, gatedFetch, cache));
        catalogs.append(loadLoaderCatalog(LoaderKind::LiteLoader, gameVersion, gatedFetch, cache));
        catalogs.append(loadLoaderCatalog(LoaderKind::LegacyFabric, gameVersion, gatedFetch, cache));
        return catalogs;
    }));
}

void DownloadController::applyLoaderCatalogs(const QVector<LoaderCatalog> &catalogs)
{
    m_loaderCatalogs = catalogs;
    m_loadersLoading = false;
    m_loaderStatusOverride.clear();
    m_loaderStatus = buildLoaderStatus();
    // 玩家先选了加载器族、构建列表还没到时：补上推荐/最新稳定/首个构建并重取预览。
    bool buildChanged = false;
    if (m_loaderKind != LoaderKind::None && m_loaderBuild.isEmpty()) {
        const auto build = defaultLoaderBuild(m_loaderKind);
        if (!build.isEmpty()) {
            m_loaderBuild = build;
            buildChanged = true;
        }
    }
    rebuildLoaderFamilies();
    emit loadersChanged();
    if (buildChanged) {
        emit loaderSelectionChanged();
        updateOptiFineState();
        if (!m_selectedVersionId.isEmpty()) requestPreview();
    }
}

QString DownloadController::buildLoaderStatus() const
{
    // 由已保存的加载器目录按当前语言重算状态；不重新取数。加载器模块返回的错误文本
    // 原样直通，其余文案按稳定键重译。
    if (!m_loaderStatusOverride.isEmpty()) return m_loaderStatusOverride.render();
    QStringList statusParts;
    for (const auto &catalog : m_loaderCatalogs) {
        const auto family = catalog.familyName.isEmpty() ? loaderKindName(catalog.kind)
                                                         : catalog.familyName;
        if (!catalog.loaded || catalog.entries.isEmpty()) {
            auto reason = catalog.error.isEmpty()
                ? i18n::text("fetch.loader.error.no_builds").arg(family)
                : catalog.error;
            if (!reason.contains(family))
                reason = i18n::text("fetch.loader.status.family_reason").arg(family, reason);
            statusParts << reason;
            continue;
        }
        // Forge 与 NeoForge 的兼容 OptiFine 构建比最新构建旧，需要完整列出；
        // Fabric/Quilt 等保持简短的最近列表（沿用对话窗的上限 200 / 25）。
        const bool forgeFamily = catalog.kind == LoaderKind::Forge
            || catalog.kind == LoaderKind::NeoForge;
        const int limit = forgeFamily ? 200 : 25;
        auto text = i18n::text("fetch.loader.status.builds")
                        .arg(family, QString::number(catalog.entries.size()));
        if (const auto *stable = catalog.latestStable())
            text += i18n::text("fetch.loader.status.builds_with_stable")
                        .arg(catalog.kind == LoaderKind::Forge
                                 ? i18n::text("fetch.loader.label.official_recommended")
                                 : i18n::text("fetch.loader.label.latest_stable"),
                             stable->build);
        if (catalog.kind == LoaderKind::Forge) {
            int required = 0;
            for (const auto &entry : catalog.entries) {
                if (entry.requiredJavaMajor > 0) {
                    required = entry.requiredJavaMajor;
                    break;
                }
            }
            if (required > 0) text += i18n::text("fetch.loader.status.requires_java").arg(required);
            text += i18n::text("fetch.loader.status.installer_zlib");
        }
        if (catalog.fromCache) text += i18n::text("fetch.common.local_cache_suffix");
        if (catalog.entries.size() > limit)
            text += i18n::text("fetch.loader.status.shown_prefix").arg(limit);
        statusParts << text;
    }
    return statusParts.join(i18n::text("fetch.list.semicolon"));
}

void DownloadController::rebuildLoaderFamilies()
{
    // 族顺序：原版、Forge、NeoForge、Fabric、Quilt、OptiFine、LiteLoader、Legacy Fabric。
    QVariantList list;
    {
        QVariantMap map;
        map.insert(QStringLiteral("key"), QStringLiteral("none"));
        map.insert(QStringLiteral("name"), i18n::text("fetch.loader.family.vanilla"));
        map.insert(QStringLiteral("kind"), QStringLiteral("none"));
        map.insert(QStringLiteral("available"), true);
        map.insert(QStringLiteral("selected"), loaderFamilyKey() == QStringLiteral("none"));
        map.insert(QStringLiteral("status"), i18n::text("fetch.loader.vanilla.status"));
        map.insert(QStringLiteral("error"), QString());
        map.insert(QStringLiteral("entries"), QVariantList());
        map.insert(QStringLiteral("total"), 0);
        map.insert(QStringLiteral("limit"), 0);
        map.insert(QStringLiteral("fromCache"), false);
        map.insert(QStringLiteral("latestStable"), QString());
        map.insert(QStringLiteral("recommendedBuild"), QString());
        list << map;
    }
    const auto addLoaderKind = [this, &list](LoaderKind kind) {
        const auto *catalog = loaderCatalog(kind);
        const auto family = (catalog && !catalog->familyName.isEmpty())
            ? catalog->familyName
            : loaderKindName(kind);
        QVariantMap map;
        map.insert(QStringLiteral("key"), loaderKindKey(kind));
        map.insert(QStringLiteral("name"), family);
        map.insert(QStringLiteral("kind"), loaderKindKey(kind));
        map.insert(QStringLiteral("selected"), m_loaderKind == kind);
        const bool loaded = catalog && catalog->loaded && !catalog->entries.isEmpty();
        map.insert(QStringLiteral("available"), loaded);
        QString error;
        QString status;
        QVariantList entries;
        const bool forgeFamily = kind == LoaderKind::Forge || kind == LoaderKind::NeoForge;
        const int limit = forgeFamily ? 200 : 25;
        if (!catalog) {
            error = m_loadersLoading ? i18n::text("fetch.loader.status.loading_short")
                                     : i18n::text("fetch.loader.status.not_loaded");
            status = error;
        } else if (!catalog->loaded || catalog->entries.isEmpty()) {
            error = catalog->error.isEmpty()
                ? i18n::text("fetch.loader.error.no_builds").arg(family)
                : catalog->error;
            if (!error.contains(family)) error = i18n::text("fetch.loader.status.family_reason").arg(family, error);
            status = error;
        } else {
            int added = 0;
            for (const auto &entry : catalog->entries) {
                if (added >= limit) break;
                auto label = QStringLiteral("%1 %2").arg(family, entry.build);
                if (entry.recommended) label += i18n::text("fetch.loader.label.recommended");
                else if (!entry.stable && !forgeFamily) label += i18n::text("fetch.loader.label.beta");
                QVariantMap item;
                item.insert(QStringLiteral("build"), entry.build);
                item.insert(QStringLiteral("label"), label);
                item.insert(QStringLiteral("stable"), entry.stable);
                item.insert(QStringLiteral("recommended"), entry.recommended);
                item.insert(QStringLiteral("requiredJavaMajor"), entry.requiredJavaMajor);
                item.insert(QStringLiteral("selected"),
                            m_loaderKind == kind && m_loaderBuild == entry.build);
                entries << item;
                ++added;
            }
            status = i18n::text("fetch.loader.status.builds")
                         .arg(family, QString::number(catalog->entries.size()));
            if (const auto *stable = catalog->latestStable())
                status += i18n::text("fetch.loader.status.builds_with_stable")
                              .arg(kind == LoaderKind::Forge ? i18n::text("fetch.loader.label.official_recommended")
                                                             : i18n::text("fetch.loader.label.latest_stable"),
                                   stable->build);
            if (catalog->fromCache) status += i18n::text("fetch.common.local_cache_suffix");
            if (catalog->entries.size() > limit)
                status += i18n::text("fetch.loader.status.shown_prefix").arg(limit);
        }
        map.insert(QStringLiteral("entries"), entries);
        map.insert(QStringLiteral("error"), error);
        map.insert(QStringLiteral("status"), status);
        map.insert(QStringLiteral("total"), catalog ? catalog->entries.size() : 0);
        map.insert(QStringLiteral("limit"), limit);
        map.insert(QStringLiteral("fromCache"), catalog && catalog->fromCache);
        map.insert(QStringLiteral("latestStable"),
                   catalog && catalog->latestStable() ? catalog->latestStable()->build : QString());
        map.insert(QStringLiteral("recommendedBuild"), defaultLoaderBuild(kind));
        list << map;
    };
    addLoaderKind(LoaderKind::Forge);
    addLoaderKind(LoaderKind::NeoForge);
    addLoaderKind(LoaderKind::Fabric);
    addLoaderKind(LoaderKind::Quilt);
    // OptiFine 作为可选「加载器族」放在 Quilt 之后；其条目是 OptiFine 发行版。
    {
        QVariantMap map;
        map.insert(QStringLiteral("key"), QStringLiteral("optifine"));
        map.insert(QStringLiteral("name"), QStringLiteral("OptiFine"));
        map.insert(QStringLiteral("kind"), QStringLiteral("optifine"));
        map.insert(QStringLiteral("selected"), loaderFamilyKey() == QStringLiteral("optifine"));
        const bool available = m_optiFineCatalog.loaded && !m_optiFineCatalog.builds.isEmpty();
        map.insert(QStringLiteral("available"), available);
        QString error;
        QString status;
        if (m_selectedVersionId.isEmpty()) {
            error = i18n::text("fetch.optifine.status.select_version");
            status = error;
        } else if (m_optiFineLoading) {
            error = i18n::text("fetch.optifine.status.loading");
            status = error;
        } else if (!m_optiFineCatalog.loaded) {
            error = i18n::text("fetch.optifine.error.list_failed")
                        .arg(m_optiFineCatalogError.isEmpty()
                                 ? i18n::text("fetch.common.unknown_error")
                                 : m_optiFineCatalogError);
            status = error;
        } else if (m_optiFineCatalog.builds.isEmpty()) {
            error = i18n::text("fetch.optifine.error.no_compatible")
                        .arg(m_selectedVersionId);
            status = error;
        } else {
            status = i18n::text("fetch.optifine.status.count").arg(m_optiFineCatalog.builds.size());
            if (m_optiFineCatalog.fromCache) status += i18n::text("fetch.common.local_cache_suffix");
        }
        map.insert(QStringLiteral("entries"), m_optiFineBuilds);
        map.insert(QStringLiteral("error"), error);
        map.insert(QStringLiteral("status"), status);
        map.insert(QStringLiteral("total"), m_optiFineCatalog.builds.size());
        map.insert(QStringLiteral("limit"), m_optiFineCatalog.builds.size());
        map.insert(QStringLiteral("fromCache"), m_optiFineCatalog.fromCache);
        map.insert(QStringLiteral("latestStable"), QString());
        const auto *recommended = m_optiFineCatalog.recommended();
        map.insert(QStringLiteral("recommendedBuild"), recommended ? recommended->build : QString());
        list << map;
    }
    addLoaderKind(LoaderKind::LiteLoader);
    addLoaderKind(LoaderKind::LegacyFabric);
    m_loaderFamilies = list;
}

bool DownloadController::selectLoaderFamily(const QString &familyKey)
{
    const auto key = familyKey.trimmed().toLower();
    if (key == QStringLiteral("optifine")) {
        if (m_optiFineCatalog.builds.isEmpty()) {
            // 下载列表未就绪或没有可用发行版：保持选择不变，由 OptiFine 状态说明原因。
            updateOptiFineState();
            return false;
        }
        const bool familyChanged = m_loaderKind != LoaderKind::None
            || m_optiFineBuild.isEmpty();
        m_loaderKind = LoaderKind::None;
        m_loaderBuild.clear();
        if (m_optiFineBuild.isEmpty() || !currentOptiFineBuild()) {
            // 默认取独立安装下可用的第一个发行版；没有则取下载页首个发行版。
            QString chosen;
            for (const auto &candidate : m_optiFineCatalog.builds) {
                const auto compat = evaluateOptiFineCombination(m_selectedVersionId, QString(), QString(),
                                                                candidate, &m_optiFineCatalog);
                if (compat.installable()) {
                    chosen = candidate.build;
                    break;
                }
            }
            if (chosen.isEmpty()) chosen = m_optiFineCatalog.builds.first().build;
            m_optiFineBuild = chosen;
        }
        emit loaderSelectionChanged();
        updateOptiFineState();
        if (familyChanged && !m_selectedVersionId.isEmpty()) requestPreview();
        return true;
    }
    LoaderKind kind = LoaderKind::None;
    if (key.isEmpty() || key == QStringLiteral("none") || key == QStringLiteral("vanilla")) {
        kind = LoaderKind::None;
    } else if (!parseLoaderKind(key, &kind)) {
        return false;
    }
    if (kind == LoaderKind::None) {
        // 选择原版：同时取消 OptiFine（独立安装请选 optifine 族或单独 selectOptiFine）。
        const bool changed = m_loaderKind != LoaderKind::None || !m_loaderBuild.isEmpty()
            || !m_optiFineBuild.isEmpty() || !m_optiFinePackagePath.isEmpty();
        m_loaderKind = LoaderKind::None;
        m_loaderBuild.clear();
        m_optiFineBuild.clear();
        m_optiFinePackagePath.clear();
        m_optiFinePackageReady = false;
        m_optiFinePackageBytes = -1;
        m_optiFinePackageCached = false;
        m_optiFinePackageMessage.clear();
        m_optiFinePackageProblem.clear();
        emit loaderSelectionChanged();
        updateOptiFineState();
        if (changed && !m_selectedVersionId.isEmpty()) requestPreview();
        return true;
    }
    // 选择加载器族：默认取推荐/最新稳定/首个构建；列表尚未就绪时由 applyLoaderCatalogs 补齐。
    m_loaderKind = kind;
    m_loaderBuild = defaultLoaderBuild(kind);
    emit loaderSelectionChanged();
    updateOptiFineState();
    if (!m_selectedVersionId.isEmpty()) requestPreview();
    return true;
}

bool DownloadController::selectLoaderBuild(const QString &build)
{
    const auto value = build.trimmed();
    if (loaderFamilyKey() == QStringLiteral("optifine")) return selectOptiFine(value);
    if (m_loaderKind == LoaderKind::None || value.isEmpty()) return false;
    const auto *catalog = loaderCatalog(m_loaderKind);
    // 发行版列表已就绪时，只接受列表里的构建；未就绪时先接受，由预览给出可用性结论。
    if (catalog && catalog->loaded && !catalog->entries.isEmpty()
        && !catalog->entry(value))
        return false;
    if (value == m_loaderBuild) return true;
    m_loaderBuild = value;
    emit loaderSelectionChanged();
    updateOptiFineState();
    if (!m_selectedVersionId.isEmpty()) requestPreview();
    return true;
}

// ============================================================================
// OptiFine
// ============================================================================

const OptiFineBuild *DownloadController::currentOptiFineBuild() const
{
    if (m_optiFineBuild.isEmpty()) return nullptr;
    for (const auto &candidate : m_optiFineCatalog.builds) {
        if (candidate.build == m_optiFineBuild) return &candidate;
    }
    return nullptr;
}

QString DownloadController::optiFineShortName(const OptiFineBuild &build) const
{
    return optiFineDisplayName(build);
}

QString DownloadController::optiFineBlockText(const OptiFineCompatibility &compat) const
{
    auto text = compat.summary.isEmpty() ? optiFineCompatibilityLabel(compat.status)
                                                 : compat.summary;
    if (!compat.reason.isEmpty()) text += i18n::text("fetch.optifine.block.reason_separator") + compat.reason;
    if (!compat.alternatives.isEmpty())
        text += i18n::text("fetch.optifine.block.alternatives_prefix")
            + compat.alternatives.join(i18n::text("fetch.list.semicolon"));
    return text;
}

QString DownloadController::compatibilityKey(OptiFineCompatibilityStatus status) const
{
    return compatibilityKeyFor(status);
}

QString DownloadController::optiFineGuidance() const
{
    const auto *build = currentOptiFineBuild();
    if (!build) return i18n::text("fetch.optifine.error.select_build");
    return i18n::text("fetch.optifine.guidance.no_auto_source")
        .arg(optiFineDownloadsUrl().toString(), build->gameVersion, build->fileName);
}

QString DownloadController::optiFinePageUrl() const
{
    return optiFineDownloadsUrl().toString();
}

QVariantMap DownloadController::optiFineCompatibility() const
{
    QVariantMap map;
    map.insert(QStringLiteral("status"), compatibilityKeyFor(m_optiFineCompat.status));
    map.insert(QStringLiteral("label"), optiFineCompatibilityLabel(m_optiFineCompat.status));
    map.insert(QStringLiteral("installable"), m_optiFineCompat.installable());
    map.insert(QStringLiteral("summary"), m_optiFineCompat.summary);
    map.insert(QStringLiteral("reason"), m_optiFineCompat.reason);
    map.insert(QStringLiteral("alternatives"), m_optiFineCompat.alternatives);
    map.insert(QStringLiteral("evidence"), m_optiFineCompat.evidence);
    map.insert(QStringLiteral("loaderKind"), m_optiFineCompat.loaderKind);
    map.insert(QStringLiteral("loaderBuild"), m_optiFineCompat.loaderBuild);
    map.insert(QStringLiteral("build"), m_optiFineCompat.optiFine.build);
    return map;
}

OptiFineSelection DownloadController::optiFineSelection() const
{
    OptiFineSelection selection;
    if (m_optiFineBuild.isEmpty()) return selection;
    selection.enabled = true;
    selection.build = m_optiFineBuild;
    selection.packagePath = m_optiFinePackagePath.trimmed();
    // 自动获取来源未登记：autoSourceUrl 等字段保持为空，安装时只能使用本地包或任务缓存。
    return selection;
}

void DownloadController::reloadOptiFine(bool resetSelection)
{
    ++m_optiFineEpoch;
    const quint64 epoch = m_optiFineEpoch;
    if (resetSelection) {
        m_optiFineBuild.clear();
        m_optiFinePackagePath.clear();
        m_optiFinePackageReady = false;
        m_optiFinePackageBytes = -1;
        m_optiFinePackageCached = false;
        m_optiFinePackageMessage.clear();
        m_optiFinePackageProblem.clear();
        m_optiFineCompat = OptiFineCompatibility{};
    }
    m_optiFineCatalog = OptiFineCatalog{};
    m_optiFineCatalogError.clear();
    m_optiFineBuilds.clear();
    m_optiFineLoading = true;
    m_optiFineStatus = i18n::text("fetch.optifine.status.loading");
    rebuildLoaderFamilies();
    emit optiFineChanged();
    emit loadersChanged();
    const QString gameVersion = m_selectedVersionId;
    if (gameVersion.isEmpty()) {
        m_optiFineLoading = false;
        m_optiFineStatus = i18n::text("fetch.optifine.status.select_version");
        return;
    }
    const CatalogFetch fetch = m_catalogSetup.fetch;
    if (!fetch) {
        m_optiFineLoading = false;
        m_optiFineCatalogError = i18n::text("fetch.optifine.error.not_configured");
        updateOptiFineState();
        return;
    }
    const QString cacheDir = m_catalogSetup.cache.directory.isEmpty()
        ? QString()
        : QDir(m_catalogSetup.cache.directory).filePath(QStringLiteral("optifine"));
    auto *watcher = new QFutureWatcher<OptiFineCatalog>(this);
    m_optiFineWatcher = watcher;
    connect(watcher, &QFutureWatcher<OptiFineCatalog>::finished, this, [this, watcher, epoch, gameVersion] {
        if (m_optiFineWatcher == watcher) m_optiFineWatcher = nullptr;
        watcher->deleteLater();
        if (epoch != m_optiFineEpoch || gameVersion != m_selectedVersionId) return;
        const auto result = watcher->result();
        const auto error = result.error;
        applyOptiFineCatalog(result, error);
    });
    watcher->setFuture(QtConcurrent::run([gameVersion, fetch, cacheDir] {
        OptiFineCatalog result;
        QString error;
        if (!loadOptiFineCatalog(gameVersion, fetch, cacheDir, &result, &error)) result.error = error;
        return result;
    }));
}

void DownloadController::applyOptiFineCatalog(const OptiFineCatalog &catalog, const QString &error)
{
    m_optiFineCatalog = catalog;
    m_optiFineCatalogError = catalog.error.isEmpty() ? error : catalog.error;
    if (!catalog.loaded && m_optiFineCatalogError.isEmpty())
        m_optiFineCatalogError = i18n::text("fetch.common.unknown_error");
    m_optiFineLoading = false;
    updateOptiFineState();
}

void DownloadController::updateOptiFineState()
{
    // 依据当前加载器（或独立安装）重新评估所选 OptiFine 的兼容结论、校验本地/缓存安装包，
    // 并刷新可选项列表、状态文案、加载器族列表与安装清单/确认数据。
    const auto *selectedBuild = currentOptiFineBuild();
    const auto loaderKey = m_loaderKind == LoaderKind::None ? QString() : loaderKindKey(m_loaderKind);
    const auto loaderBuild = m_loaderKind == LoaderKind::None ? QString() : m_loaderBuild;
    m_optiFineCompat = OptiFineCompatibility{};
    if (selectedBuild && !m_selectedVersionId.isEmpty())
        m_optiFineCompat = evaluateOptiFineCombination(m_selectedVersionId, loaderKey, loaderBuild,
                                                       *selectedBuild, &m_optiFineCatalog);
    m_optiFineBuilds.clear();
    for (const auto &candidate : m_optiFineCatalog.builds) {
        QVariantMap item;
        item.insert(QStringLiteral("build"), candidate.build);
        item.insert(QStringLiteral("displayName"), candidate.displayName);
        item.insert(QStringLiteral("fileName"), candidate.fileName);
        item.insert(QStringLiteral("preview"), candidate.preview);
        item.insert(QStringLiteral("forgeVersion"), candidate.forgeVersion);
        item.insert(QStringLiteral("releaseDate"), candidate.releaseDate);
        const auto compat = evaluateOptiFineCombination(m_selectedVersionId, loaderKey, loaderBuild,
                                                        candidate, &m_optiFineCatalog);
        auto label = QStringLiteral("OptiFine %1").arg(optiFineDisplayName(candidate));
        switch (compat.status) {
        case OptiFineCompatibilityStatus::Compatible: label += i18n::text("fetch.optifine.compat.suffix.compatible"); break;
        case OptiFineCompatibilityStatus::Conflict: label += i18n::text("fetch.optifine.compat.suffix.conflict"); break;
        case OptiFineCompatibilityStatus::Insufficient: label += i18n::text("fetch.optifine.compat.suffix.insufficient"); break;
        case OptiFineCompatibilityStatus::NotSelected: break;
        }
        item.insert(QStringLiteral("label"), label);
        item.insert(QStringLiteral("compatibilityKey"), compatibilityKeyFor(compat.status));
        item.insert(QStringLiteral("compatibilityLabel"), optiFineCompatibilityLabel(compat.status));
        item.insert(QStringLiteral("installable"), compat.installable());
        const auto *recommended = m_optiFineCatalog.recommended();
        item.insert(QStringLiteral("recommended"),
                    recommended && recommended->build == candidate.build);
        item.insert(QStringLiteral("selected"), m_optiFineBuild == candidate.build);
        m_optiFineBuilds << item;
    }
    m_optiFinePackageReady = false;
    m_optiFinePackageBytes = -1;
    m_optiFinePackageCached = false;
    m_optiFinePackageProblem.clear();
    m_optiFinePackageMessage.clear();
    if (m_selectedVersionId.isEmpty()) {
        m_optiFineStatus = i18n::text("fetch.optifine.status.select_version");
        rebuildLoaderFamilies();
        emit optiFineChanged();
        emit loadersChanged();
        updateInstallGroups();
        updateConfirmation();
        updateInstallAvailability();
        return;
    }
    if (!m_optiFineBuild.isEmpty() && !selectedBuild) {
        m_optiFineStatus = i18n::text("fetch.optifine.error.build_unresolved");
        rebuildLoaderFamilies();
        emit optiFineChanged();
        emit loadersChanged();
        updateInstallGroups();
        updateConfirmation();
        updateInstallAvailability();
        return;
    }
    if (!selectedBuild) {
        // 未选择 OptiFine：说明下载列表可用性与数量（沿用现有指导文案）。
        if (m_optiFineLoading) {
            m_optiFineStatus = i18n::text("fetch.optifine.status.loading");
        } else if (!m_optiFineCatalog.loaded) {
            m_optiFineStatus = i18n::text("fetch.optifine.error.list_failed_still_vanilla")
                .arg(m_optiFineCatalogError.isEmpty() ? i18n::text("fetch.common.unknown_error")
                                                             : m_optiFineCatalogError);
        } else if (m_optiFineCatalog.builds.isEmpty()) {
            m_optiFineStatus = i18n::text("fetch.optifine.error.no_compatible_still_vanilla")
                .arg(m_selectedVersionId);
        } else {
            m_optiFineStatus = i18n::text("fetch.optifine.status.not_selected_counts")
                .arg(m_selectedVersionId)
                .arg(m_optiFineCatalog.builds.size());
        }
        rebuildLoaderFamilies();
        emit optiFineChanged();
        emit loadersChanged();
        updateInstallGroups();
        updateConfirmation();
        updateInstallAvailability();
        return;
    }

    QStringList statusLines;
    if (!m_optiFineCompat.summary.isEmpty()) statusLines << m_optiFineCompat.summary;
    if (!m_optiFineCompat.reason.isEmpty()) statusLines << m_optiFineCompat.reason;
    if (!m_optiFineCompat.alternatives.isEmpty())
        statusLines << i18n::text("fetch.optifine.status.alternatives_prefix")
                           + m_optiFineCompat.alternatives.join(i18n::text("fetch.list.semicolon"));
    if (!m_optiFineCompat.evidence.isEmpty())
        statusLines << i18n::text("fetch.optifine.status.evidence_prefix")
                           + m_optiFineCompat.evidence.join(i18n::text("fetch.list.semicolon"));

    // Forge/NeoForge 组合安装要求官方安装包带 Forge 兼容模组入口。
    const bool forgeMod = m_loaderKind == LoaderKind::Forge || m_loaderKind == LoaderKind::NeoForge;
    const auto packagePath = m_optiFinePackagePath.trimmed();
    if (!packagePath.isEmpty()) {
        const QFileInfo info(packagePath);
        OptiFinePackage package;
        QString inspectError;
        if (!info.isFile()) {
            m_optiFinePackageProblem =
                i18n::message("fetch.optifine.package.error.missing", {packagePath});
        } else if (!inspectOptiFinePackage(info.absoluteFilePath(), &package, &inspectError)) {
            m_optiFinePackageProblem =
                i18n::message("fetch.optifine.package.error.unusable", {inspectError});
        } else if (!optiFinePackageMatches(package, *selectedBuild, &inspectError)) {
            // 安装包核对模块返回的原始错误文本：原样直通。
            m_optiFinePackageProblem = i18n::Message::raw(inspectError);
        } else if (forgeMod && !package.forgeMod) {
            m_optiFinePackageProblem =
                i18n::message("fetch.optifine.package.error.not_forge_mod");
        } else {
            m_optiFinePackageReady = true;
            m_optiFinePackageBytes = package.size;
            m_optiFinePackageMessage = i18n::message(
                "fetch.optifine.package.verified_local",
                {info.fileName(), QString::number(package.size), package.sha1});
        }
    } else {
        // 没有新选的本地文件时，只有任务管理缓存里已核对过的官方安装包可以直接复用。
        bool cachedOk = false;
        QString cachedName;
        qint64 cachedBytes = -1;
        if (!m_installSetup.gameRoot.isEmpty()) {
            const auto cachePath =
                QDir(QFileInfo(m_installSetup.gameRoot).absoluteFilePath())
                    .filePath(QStringLiteral(".launcher/cache/optifine/") + selectedBuild->fileName);
            if (QFileInfo(cachePath).isFile()) {
                OptiFinePackage cached;
                QString inspectError;
                if (inspectOptiFinePackage(cachePath, &cached, &inspectError)
                    && optiFinePackageMatches(cached, *selectedBuild, &inspectError)
                    && (!forgeMod || cached.forgeMod)) {
                    cachedOk = true;
                    cachedName = cached.path;
                    cachedBytes = cached.size;
                }
            }
        }
        if (cachedOk) {
            m_optiFinePackageReady = true;
            m_optiFinePackageCached = true;
            m_optiFinePackageBytes = cachedBytes;
            m_optiFinePackageMessage =
                i18n::message("fetch.optifine.package.reuse_cached", {cachedName});
        } else {
            // 指导文案由稳定状态生成，语言切换时 updateOptiFineState() 会重算。
            m_optiFinePackageMessage = i18n::Message::raw(optiFineGuidance());
        }
    }
    if (!m_optiFinePackageProblem.isEmpty())
        statusLines << m_optiFinePackageProblem.render();
    else if (!m_optiFinePackageMessage.isEmpty())
        statusLines << m_optiFinePackageMessage.render();
    m_optiFineStatus = statusLines.join(QLatin1Char('\n'));
    rebuildLoaderFamilies();
    emit optiFineChanged();
    emit loadersChanged();
    updateInstallGroups();
    updateConfirmation();
    updateInstallAvailability();
}

bool DownloadController::selectOptiFine(const QString &build)
{
    const auto value = build.trimmed();
    if (value.isEmpty()) {
        if (m_optiFineBuild.isEmpty()) return true;
        m_optiFineBuild.clear();
        emit loaderSelectionChanged();
        updateOptiFineState();
        return true;
    }
    const OptiFineBuild *found = nullptr;
    for (const auto &candidate : m_optiFineCatalog.builds) {
        if (candidate.build == value) {
            found = &candidate;
            break;
        }
    }
    if (!found) return false;
    m_optiFineBuild = value;
    // 独立安装时族键变为 optifine；与加载器组合时保持加载器族并重新评估兼容结论。
    emit loaderSelectionChanged();
    updateOptiFineState();
    return true;
}

bool DownloadController::selectOptiFinePackage(const QString &path)
{
    m_optiFinePackagePath = path.trimmed();
    updateOptiFineState();
    return m_optiFinePackageProblem.isEmpty()
        && (m_optiFinePackagePath.isEmpty() || m_optiFinePackageReady);
}

void DownloadController::clearOptiFinePackage()
{
    selectOptiFinePackage(QString());
}

// ============================================================================
// 安装清单分组与安装前确认
// ============================================================================

InstallGroupInput DownloadController::installGroupInput() const
{
    InstallGroupInput input;
    input.preview = m_preview;
    input.loaderFamily = m_preview.loaderFamily.isEmpty()
        ? (m_loaderKind == LoaderKind::None ? QString() : loaderFamilyName())
        : m_preview.loaderFamily;
    input.loaderBuild = m_preview.loaderBuild.isEmpty() ? m_loaderBuild : m_preview.loaderBuild;
    input.optiFineEnabled = optiFineEnabled();
    if (const auto *build = currentOptiFineBuild()) {
        input.optiFineDisplay = optiFineShortName(*build);
        input.optiFineFileName = build->fileName;
    }
    if (input.optiFineEnabled && m_optiFinePackageReady) {
        input.optiFinePackageBytes = m_optiFinePackageBytes;
        input.optiFinePackageCached = m_optiFinePackageCached;
        input.optiFinePackageLocal = !m_optiFinePackageCached && !m_optiFinePackagePath.trimmed().isEmpty();
    }
    input.javaRequired = m_preview.javaDeclared && m_preview.javaMajor > 0;
    input.javaMajor = m_preview.javaMajor;
    input.javaComponent = m_preview.javaComponent;
    const auto system = inspectJava(m_installSetup.systemJava);
    if (input.javaRequired && system.isValid() && javaSatisfies(system, m_preview.javaMajor)) {
        input.javaReusable = true;
        input.javaReuseText = system.version;
    }
    return input;
}

void DownloadController::updateInstallGroups()
{
    m_installGroupsData = buildInstallGroups(installGroupInput());
    m_installGroups = m_installGroupsData.toGroupList();
    m_installSummary = m_installGroupsData.toVariantMap();
    emit installGroupsChanged();
}

void DownloadController::updateConfirmation()
{
    m_confirmation = buildConfirmationMap();
    m_confirmationText = buildConfirmationText();
    m_confirmation.insert(QStringLiteral("text"), m_confirmationText);
    emit confirmationChanged();
}

QVariantMap DownloadController::buildConfirmationMap() const
{
    QVariantMap map;
    const auto &groups = m_installGroupsData;
    const auto cls = VersionClassifier::classify(m_selectedVersion);
    const auto &policy = m_installSetup.source;
    const auto system = inspectJava(m_installSetup.systemJava);
    const auto *optiFine = currentOptiFineBuild();
    const bool optiFineOn = optiFineEnabled();
    const bool forgeCombo = m_loaderKind == LoaderKind::Forge || m_loaderKind == LoaderKind::NeoForge;
    map.insert(QStringLiteral("versionId"), m_selectedVersionId);
    map.insert(QStringLiteral("versionType"), m_selectedVersion.type);
    map.insert(QStringLiteral("versionTag"), cls.tagLabel);
    map.insert(QStringLiteral("versionPartition"), cls.partitionLabel);
    map.insert(QStringLiteral("versionText"),
               i18n::text("fetch.preview.version_text").arg(m_selectedVersionId, cls.tagLabel));
    map.insert(QStringLiteral("sourceModeKey"), downloadSourceModeKey(policy.mode));
    map.insert(QStringLiteral("sourceModeName"), policy.name());
    map.insert(QStringLiteral("sourceName"), downloadSourceName(policy.preferred));
    map.insert(QStringLiteral("sourceLocked"), policy.locked());
    map.insert(QStringLiteral("sourcePolicyText"),
               policy.locked()
                   ? i18n::text("fetch.install.source.locked")
                         .arg(downloadSourceName(policy.preferred))
                   : i18n::text("fetch.install.source.auto"));
    map.insert(QStringLiteral("gameRoot"), m_installSetup.gameRoot);
    map.insert(QStringLiteral("javaRoot"), m_installSetup.javaRoot);
    map.insert(QStringLiteral("reuseRoot"), m_catalogSetup.reuseRoot);
    const auto loader = loaderSelection();
    map.insert(QStringLiteral("loaderKind"), loaderKindKey(loader.kind));
    map.insert(QStringLiteral("loaderFamily"),
               m_loaderKind == LoaderKind::None ? QString() : loaderFamilyName());
    map.insert(QStringLiteral("loaderBuild"),
               m_loaderKind == LoaderKind::None ? QString() : m_loaderBuild);
    map.insert(QStringLiteral("loaderFullId"), m_preview.loaderFullId);
    map.insert(QStringLiteral("loaderText"),
               m_loaderKind == LoaderKind::None
                   ? i18n::text("fetch.install.loader.none")
                   : i18n::text("fetch.install.loader.with_build")
                         .arg(loaderFamilyName(), m_loaderBuild,
                              m_preview.loaderFullId.isEmpty() ? i18n::text("fetch.install.loader.unresolved")
                                                                         : m_preview.loaderFullId));
    map.insert(QStringLiteral("loaderNote"),
               m_loaderKind == LoaderKind::None ? QString() : loaderPrerequisiteNote(loaderFamilyName()));
    map.insert(QStringLiteral("optiFineEnabled"), optiFineOn);
    map.insert(QStringLiteral("optiFineBuild"), m_optiFineBuild);
    map.insert(QStringLiteral("optiFineDisplay"), optiFine ? optiFineShortName(*optiFine) : QString());
    map.insert(QStringLiteral("optiFineFileName"), optiFine ? optiFine->fileName : QString());
    map.insert(QStringLiteral("optiFineCompatibilityKey"), compatibilityKeyFor(m_optiFineCompat.status));
    map.insert(QStringLiteral("optiFineCompatibilityLabel"),
               optiFineCompatibilityLabel(m_optiFineCompat.status));
    map.insert(QStringLiteral("optiFineReason"), m_optiFineCompat.reason);
    map.insert(QStringLiteral("optiFineInstallable"), m_optiFineCompat.installable());
    map.insert(QStringLiteral("optiFineForgeCombo"), forgeCombo && optiFineOn);
    map.insert(QStringLiteral("optiFinePackageReady"), m_optiFinePackageReady);
    map.insert(QStringLiteral("optiFinePackagePath"), m_optiFinePackagePath.trimmed());
    map.insert(QStringLiteral("optiFinePackageCached"),
               m_optiFinePackageReady && m_optiFinePackageCached);
    QString packageText;
    if (optiFineOn) {
        if (!m_optiFinePackagePath.trimmed().isEmpty())
            packageText = m_optiFinePackagePath.trimmed();
        else if (m_optiFinePackageReady)
            packageText = i18n::text("fetch.install.package.cached")
                              .arg(optiFine ? optiFine->fileName : QString());
        else
            packageText = i18n::text("fetch.install.package.local_pending")
                              .arg(optiFine ? optiFine->fileName : QString());
    }
    map.insert(QStringLiteral("optiFinePackageText"), packageText);
    map.insert(QStringLiteral("optiFineGuidance"), optiFineGuidance());
    map.insert(QStringLiteral("optiFineStatus"), m_optiFineStatus);
    map.insert(QStringLiteral("expectedDownloadBytes"), groups.expectedDownloadBytes);
    map.insert(QStringLiteral("reusableBytes"), groups.reusableBytes);
    map.insert(QStringLiteral("totalBytes"), groups.totalBytes);
    map.insert(QStringLiteral("unknownItems"), groups.unknownItems);
    map.insert(QStringLiteral("expectedDownloadText"), formatInstallSize(groups.expectedDownloadBytes));
    map.insert(QStringLiteral("reusableText"), formatInstallSize(groups.reusableBytes));
    map.insert(QStringLiteral("totalText"), formatInstallSize(groups.totalBytes));
    map.insert(QStringLiteral("summaryText"), groups.summaryText());
    QStringList groupSummaries;
    for (const auto &group : groups.groups) groupSummaries << group.summaryText();
    map.insert(QStringLiteral("groupSummaries"), groupSummaries);
    map.insert(QStringLiteral("groups"), m_installGroups);
    map.insert(QStringLiteral("javaDeclared"), m_preview.javaDeclared);
    map.insert(QStringLiteral("javaMajor"), m_preview.javaMajor);
    map.insert(QStringLiteral("javaComponent"), m_preview.javaComponent);
    const bool javaReusable = m_preview.javaDeclared && system.isValid()
        && javaSatisfies(system, m_preview.javaMajor);
    map.insert(QStringLiteral("javaReusable"), javaReusable);
    map.insert(QStringLiteral("javaSystemVersion"), system.isValid() ? system.version : QString());
    QString javaText;
    if (m_preview.javaDeclared) {
        if (javaReusable) {
            javaText = i18n::text("fetch.install.java.reuse_local").arg(system.version);
        } else {
            javaText = i18n::text("fetch.install.java.need")
                           .arg(QString::number(m_preview.javaMajor),
                                m_preview.javaComponent.isEmpty()
                                    ? i18n::text("fetch.install.java.undeclared_component")
                                    : m_preview.javaComponent);
        }
    } else {
        javaText = i18n::text("fetch.install.java.no_requirement");
    }
    map.insert(QStringLiteral("javaText"), javaText);
    map.insert(QStringLiteral("notes"), renderMessages(m_preview.noteMessages, m_preview.notes));
    return map;
}

QString DownloadController::buildConfirmationText() const
{
    QStringList lines;
    const auto cls = VersionClassifier::classify(m_selectedVersion);
    const auto &groups = m_installGroupsData;
    lines << i18n::text("fetch.confirm.version").arg(m_selectedVersionId, cls.tagLabel);
    lines << i18n::text("fetch.confirm.source").arg(m_installSetup.source.name());
    lines << i18n::text("fetch.confirm.install_location").arg(QDir::toNativeSeparators(m_installSetup.gameRoot));
    if (!m_installSetup.javaRoot.isEmpty())
        lines << i18n::text("fetch.confirm.java_dir").arg(QDir::toNativeSeparators(m_installSetup.javaRoot));
    const bool optiFineOn = optiFineEnabled();
    const auto *optiFine = currentOptiFineBuild();
    const bool forgeCombo = m_loaderKind == LoaderKind::Forge || m_loaderKind == LoaderKind::NeoForge;
    if (m_loaderKind != LoaderKind::None) {
        lines << i18n::text("fetch.confirm.loader")
                     .arg(loaderFamilyName(), m_loaderBuild,
                          m_preview.loaderFullId.isEmpty() ? i18n::text("fetch.install.loader.unresolved")
                                                                     : m_preview.loaderFullId);
        lines << loaderPrerequisiteNote(loaderFamilyName());
    } else {
        lines << i18n::text("fetch.confirm.loader_none");
    }
    if (optiFineOn && optiFine) {
        const auto display = optiFineShortName(*optiFine);
        if (forgeCombo) {
            lines << i18n::text("fetch.confirm.optifine.forge_combo")
                         .arg(loaderKindName(m_loaderKind), m_loaderBuild, display,
                              optiFineCompatibilityLabel(m_optiFineCompat.status),
                              loaderKindName(m_loaderKind));
        } else {
            lines << i18n::text("fetch.confirm.optifine.standalone")
                         .arg(display, optiFineCompatibilityLabel(m_optiFineCompat.status));
        }
        if (!m_optiFineCompat.reason.isEmpty())
            lines << i18n::text("fetch.confirm.optifine.evidence").arg(m_optiFineCompat.reason);
        QString packageText;
        if (!m_optiFinePackagePath.trimmed().isEmpty()) {
            packageText = m_optiFinePackagePath.trimmed();
        } else if (m_optiFinePackageReady) {
            packageText = i18n::text("fetch.install.package.cached").arg(optiFine->fileName);
        } else {
            packageText = i18n::text("fetch.install.package.local_pending").arg(optiFine->fileName);
        }
        lines << i18n::text("fetch.confirm.optifine.package").arg(packageText);
        if (!m_optiFinePackageProblem.isEmpty())
            lines << i18n::text("fetch.confirm.optifine.package_problem")
                         .arg(m_optiFinePackageProblem.render());
        if (m_optiFinePackagePath.trimmed().isEmpty() && !m_optiFinePackageReady)
            lines << i18n::text("fetch.confirm.optifine.acquisition").arg(optiFineGuidance());
    }
    lines << i18n::text("fetch.confirm.estimated_download")
                 .arg(formatInstallSize(groups.expectedDownloadBytes),
                      formatInstallSize(groups.reusableBytes));
    if (groups.unknownItems > 0)
        lines << i18n::text("fetch.confirm.unknown_size").arg(groups.unknownItems);
    for (const auto &group : groups.groups) lines << group.summaryText();
    if (m_installSetup.source.locked()) {
        lines << i18n::text("fetch.install.source.locked")
                     .arg(downloadSourceName(m_installSetup.source.preferred));
    } else {
        lines << i18n::text("fetch.install.source.auto");
    }
    const auto system = inspectJava(m_installSetup.systemJava);
    if (m_preview.javaDeclared) {
        if (system.isValid() && javaSatisfies(system, m_preview.javaMajor)) {
            lines << i18n::text("fetch.confirm.java.reuse").arg(system.version);
        } else {
            lines << i18n::text("fetch.confirm.java.need")
                         .arg(QString::number(m_preview.javaMajor),
                              m_preview.javaComponent.isEmpty()
                                  ? i18n::text("fetch.install.java.undeclared_component")
                                  : m_preview.javaComponent);
        }
    } else {
        lines << i18n::text("fetch.confirm.java.no_requirement");
    }
    lines << QString();
    lines << i18n::text("fetch.confirm.footer");
    return lines.join(QLatin1Char('\n'));
}

void DownloadController::updateInstallAvailability()
{
    QStringList reasons;
    if (m_installing) reasons << i18n::text("fetch.install.blocked.installing");
    if (m_selectedVersionId.isEmpty()) {
        reasons << i18n::text("fetch.optifine.status.select_version");
    } else if (m_previewLoading) {
        reasons << i18n::text("fetch.install.blocked.preview_loading");
    } else if (!m_preview.loaded) {
        auto reason = m_previewError.isEmpty()
            ? previewError()
            : i18n::text("fetch.install.blocked.preview_not_loaded");
        if (m_previewGated) reason += i18n::text("fetch.install.blocked.gated_suffix");
        reasons << reason;
    } else if (!loaderError().isEmpty()) {
        reasons << i18n::text("fetch.install.blocked.loader_unavailable").arg(loaderError());
    }
    if (optiFineEnabled()) {
        if (!currentOptiFineBuild()) {
            reasons << i18n::text("fetch.optifine.error.build_unresolved");
        } else if (!m_optiFineCompat.installable()) {
            reasons << optiFineBlockText(m_optiFineCompat);
        } else if (!m_optiFinePackageProblem.isEmpty()) {
            reasons << m_optiFinePackageProblem.render();
        } else if (!m_optiFinePackageReady) {
            reasons << optiFineGuidance();
        }
    }
    if (!m_installSetup.download) reasons << i18n::text("fetch.install.blocked.no_download_fetch");
    if (m_installSetup.gameRoot.isEmpty()) reasons << i18n::text("fetch.install.blocked.no_game_root");
    const bool ready = !m_installing && reasons.isEmpty();
    const auto blocked = reasons.join(i18n::text("fetch.list.semicolon"));
    if (ready != m_installReady || blocked != m_installBlockedReason) {
        m_installReady = ready;
        m_installBlockedReason = blocked;
        emit installAvailabilityChanged();
    }
}

// ============================================================================
// 安装 / 取消 / 恢复
// ============================================================================

InstallRequest DownloadController::buildInstallRequest() const
{
    InstallRequest request;
    request.version = m_selectedVersion;
    request.cache = m_catalogSetup.cache;
    request.fetch = m_catalogSetup.fetch;
    request.download = m_installSetup.download;
    request.downloadOptions = m_downloadOptions;
    request.downloadOptions.cancel.reset();
    request.downloadOptions.recoveries = m_recoveries;
    request.source = m_installSetup.source;
    request.allowMetadataSourceSwitch = m_allowMetadataSwitch;
    request.gameRoot = m_installSetup.gameRoot;
    request.reuseRoot = m_catalogSetup.reuseRoot;
    request.javaRoot = m_installSetup.javaRoot;
    request.systemJava = m_installSetup.systemJava;
    request.installJava = true;
    request.allowJavaDownload = true;
    request.loader = loaderSelection();
    request.optifine = optiFineSelection();
    // 安装器类加载器的运行接缝：界面与测试都经 InstallSetup.forgeInstaller 注入。
    request.installerRunner = m_installSetup.forgeInstaller;
    request.forgeInstaller = m_installSetup.forgeInstaller;
    return request;
}

bool DownloadController::install()
{
    if (m_installing) return false;
    updateInstallAvailability();
    if (!m_installReady) {
        failInstall(!m_installBlockedReason.isEmpty()
                        ? i18n::Message::raw(m_installBlockedReason)
                        : i18n::message("fetch.install.error.generic_blocked"));
        return false;
    }
    // 新的一次安装：沿用玩家已选择的逐文件恢复方式与元数据换源授权；成功后清空。
    m_lastRequest = buildInstallRequest();
    m_hasLastRequest = true;
    return startInstall(m_lastRequest);
}

bool DownloadController::retryInstall()
{
    if (m_installing || !m_hasLastRequest) return false;
    // 重试同一份安装清单：只补未完成项，已校验内容复用；取消后的重试从断点续传。
    return startInstall(m_lastRequest);
}

void DownloadController::cancel()
{
    if (!m_installing) return;
    if (m_cancel) m_cancel->cancel();
    if (!m_cancelRequested) {
        m_cancelRequested = true;
        emit installStateChanged();
    }
}

bool DownloadController::recoverLocalFile(const QString &relativePath, const QString &localPath)
{
    if (m_installing || relativePath.isEmpty() || localPath.isEmpty()) return false;
    const QFileInfo info(localPath);
    if (!info.isFile()) return false;
    m_recoveries[relativePath].localFile = info.absoluteFilePath();
    if (!m_hasLastRequest) return false;
    return retryInstall();
}

bool DownloadController::recoverOtherSource(const QString &relativePath)
{
    if (m_installing || relativePath.isEmpty()) return false;
    m_recoveries[relativePath].allowOtherSource = true;
    if (!m_hasLastRequest) return false;
    return retryInstall();
}

bool DownloadController::recoverMetadataSource()
{
    if (m_installing) return false;
    // 玩家明确授权：仅为元数据临时改用另一来源；文件下载仍遵守锁定设置。
    m_allowMetadataSwitch = true;
    m_lastRequest.allowMetadataSourceSwitch = true;
    emit previewChanged();
    if (m_hasLastRequest) return retryInstall();
    if (m_selectedVersionId.isEmpty()) return false;
    reloadLoaders();
    requestPreview();
    return true;
}

void DownloadController::clearRecoveries()
{
    m_recoveries.clear();
    m_lastRequest.downloadOptions.recoveries.clear();
}

void DownloadController::failInstall(const i18n::Message &reason)
{
    if (m_installing) return;
    m_installState = QStringLiteral("failed");
    m_failMessage = reason;
    m_resultAvailable = false;
    m_lastResult = InstallResult{};
    m_installGated = false;
    emit installStateChanged();
    updateInstallAvailability();
}

bool DownloadController::startInstall(const InstallRequest &request)
{
    if (m_directoryCheck) {
        const auto error = m_directoryCheck();
        if (!error.isEmpty()) {
            failInstall(i18n::Message::raw(error));
            return false;
        }
    }
    ++m_installEpoch;
    const quint64 epoch = m_installEpoch;
    auto cancel = std::make_shared<DownloadCancel>();
    m_cancel = cancel;
    InstallRequest run = request;
    run.cancel = cancel;
    run.downloadOptions.cancel = cancel;
    run.downloadOptions.recoveries = m_recoveries;
    run.allowMetadataSourceSwitch = m_allowMetadataSwitch;
    // 保存不含取消令牌的请求，供重试/恢复复用（每次重试换新令牌，旧令牌作废）。
    m_lastRequest = request;
    m_lastRequest.cancel.reset();
    m_lastRequest.downloadOptions.cancel.reset();
    m_lastRequest.downloadOptions.recoveries = m_recoveries;
    m_lastRequest.allowMetadataSourceSwitch = m_allowMetadataSwitch;
    m_hasLastRequest = true;

    m_installing = true;
    m_cancelRequested = false;
    m_installState = QStringLiteral("running");
    m_failMessage.clear();
    m_installGated = false;
    m_resultAvailable = false;
    m_lastResult = InstallResult{};
    m_lastProgress = DownloadProgress{};
    m_progressPhase = m_installSetup.source.locked()
        ? i18n::message("fetch.install.phase.preparing_locked",
                        {m_installSetup.source.name()})
        : i18n::message("fetch.install.phase.preparing_auto",
                        {downloadSourceName(m_installSetup.source.preferred)});
    emit installStateChanged();
    emit progressChanged();
    emit installAvailabilityChanged();

    // 安装进度由后台进度泵约 100 ms 节流回传（installVersion 只暴露共享快照状态）；
    // QML 只绑定属性与信号，不轮询。
    auto progress = std::make_shared<InstallProgressState>();
    startProgressPump(progress, epoch);
    auto *watcher = new QFutureWatcher<InstallResult>(this);
    m_installWatcher = watcher;
    connect(watcher, &QFutureWatcher<InstallResult>::finished, this, [this, watcher, epoch] {
        if (m_installWatcher == watcher) m_installWatcher = nullptr;
        watcher->deleteLater();
        if (epoch != m_installEpoch) return;
        onInstallFinished(watcher->result());
    });
    // installVersion 自身已返回后台任务的结果；进度由进度泵从共享快照回传。
    watcher->setFuture(::installVersion(run, progress));
    return true;
}

void DownloadController::startProgressPump(const std::shared_ptr<InstallProgressState> &state,
                                           quint64 epoch)
{
    stopProgressPump();
    if (!state) return;
    m_progressStop.store(false);
    m_progressThread = std::thread([this, state, epoch] {
        DownloadProgress last;
        QString lastPhase;
        bool haveLast = false;
        while (!m_progressStop.load()) {
            DownloadProgress snapshot = state->progress();
            // 阶段是稳定键消息（或子模块原始文本）：比较当前渲染结果决定是否回传，
            // 回传保存消息本身，界面读取时再按当前语言渲染。
            const i18n::Message phase = state->phaseMessage();
            const QString phaseText = phase.render();
            const bool changed = !haveLast || phaseText != lastPhase
                || snapshot.completed != last.completed || snapshot.failed != last.failed
                || snapshot.downloaded != last.downloaded || snapshot.reused != last.reused
                || snapshot.completedBytes != last.completedBytes
                || snapshot.inFlightBytes != last.inFlightBytes
                || snapshot.total != last.total || snapshot.totalBytes != last.totalBytes
                || snapshot.currentFile != last.currentFile || snapshot.cancelled != last.cancelled;
            if (changed) {
                last = snapshot;
                lastPhase = phaseText;
                haveLast = true;
                QMetaObject::invokeMethod(
                    this,
                    [this, epoch, snapshot, phase] {
                        if (epoch == m_installEpoch && m_installing)
                            applyProgressSnapshot(snapshot, phase);
                    },
                    Qt::QueuedConnection);
            }
            std::unique_lock<std::mutex> lock(m_progressMutex);
            m_progressCv.wait_for(lock, std::chrono::milliseconds(100),
                                  [this] { return m_progressStop.load(); });
        }
    });
}

void DownloadController::stopProgressPump()
{
    m_progressStop.store(true);
    m_progressCv.notify_all();
    if (m_progressThread.joinable()) m_progressThread.join();
}

void DownloadController::applyProgressSnapshot(const DownloadProgress &snapshot,
                                               const i18n::Message &phase)
{
    m_lastProgress = snapshot;
    m_progressPhase = phase;
    emit progressChanged();
}

void DownloadController::updateFinalProgress(const InstallResult &result)
{
    m_lastProgress.inFlightBytes = 0;
    m_lastProgress.finished = true;
    if (result.cancelled) {
        m_lastProgress.cancelled = true;
        m_progressPhase = i18n::message("fetch.cancelled");
        return;
    }
    m_lastProgress.cancelled = false;
    if (result.ok) {
        m_lastProgress.total = result.files;
        m_lastProgress.completed = result.files;
        m_lastProgress.totalBytes = result.bytes;
        m_lastProgress.completedBytes = result.bytes;
        m_lastProgress.reused = result.reused;
        m_lastProgress.downloaded = result.downloaded;
        m_lastProgress.currentFile.clear();
        m_lastProgress.currentSource = result.sourceName;
        m_progressPhase = i18n::message("fetch.install.phase.done");
        return;
    }
    // 失败/暂停：保留最后的进度计数；若从未收到进度快照，用结果里的文件数与完成项补齐。
    if (m_lastProgress.total <= 0 && result.files > 0) {
        m_lastProgress.total = result.files;
        m_lastProgress.completed = qMin(result.files,
                                       result.reused + result.downloaded + result.recovered + result.local);
        m_lastProgress.totalBytes = result.bytes;
    }
    m_progressPhase = i18n::message("fetch.install.phase.incomplete");
}

void DownloadController::onInstallFinished(const InstallResult &result)
{
    m_installing = false;
    m_cancelRequested = false;
    m_cancel.reset();
    stopProgressPump();
    m_lastResult = result;
    m_resultAvailable = true;
    m_failMessage.clear();
    m_installGated = result.gated;
    updateFinalProgress(result);
    if (result.cancelled) {
        // 取消：保留 .part 断点与已完成内容，不视为失败；再次安装会从断点续传。
        m_installState = QStringLiteral("cancelled");
        emit installStateChanged();
        emit progressChanged();
        updateInstallAvailability();
        emit installCancelled();
        emit installFinished(false);
        return;
    }
    if (result.ok) {
        m_installState = QStringLiteral("succeeded");
        m_installGated = false;
        m_recoveries.clear();
        // 预留的「已安装」标记：把成功安装的版本标到版本列表模型上。
        if (!result.versionId.isEmpty()) m_model->setInstalledVersion(result.versionId, true);
        emit installStateChanged();
        emit progressChanged();
        updateInstallAvailability();
        emit installSucceeded();
        emit installFinished(true);
        return;
    }
    // 失败 / 锁定来源缺项暂停：给出原因与可执行恢复入口（重试、本地补件、仅该文件换源、元数据换源）。
    m_installState = QStringLiteral("failed");
    emit installStateChanged();
    emit progressChanged();
    updateInstallAvailability();
    emit installFailed();
    emit installFinished(false);
}

QVariantList DownloadController::pausedFilesFor(const InstallResult &result) const
{
    QVariantList list;
    for (const auto &file : result.fileOutcomes) {
        if (!file.paused) continue;
        const auto recovery = m_recoveries.value(file.relativePath);
        QVariantMap item;
        item.insert(QStringLiteral("relativePath"), file.relativePath);
        item.insert(QStringLiteral("label"),
                    file.label.isEmpty() ? file.relativePath : file.label);
        item.insert(QStringLiteral("failure"),
                    file.failureMessage.isEmpty() ? file.failure : file.failureMessage.render());
        item.insert(QStringLiteral("failureKind"), downloadFailureKindKey(file.failureKind));
        item.insert(QStringLiteral("recoveryHint"),
                    file.recoveryHintMessage.isEmpty() ? file.recoveryHint
                                                       : file.recoveryHintMessage.render());
        QStringList options;
        for (const auto option : file.recoveryOptions) options << downloadRecoveryKey(option);
        item.insert(QStringLiteral("recoveryOptions"), options);
        item.insert(QStringLiteral("localFile"), recovery.localFile);
        item.insert(QStringLiteral("hasLocalFile"), !recovery.localFile.isEmpty());
        item.insert(QStringLiteral("allowOtherSource"), recovery.allowOtherSource);
        list << item;
    }
    return list;
}

QString DownloadController::resultSourceSummary(const InstallResult &result) const
{
    // 来源统计由稳定计数重算；没有计数（外部构造的结果）时回落到原始摘要。
    if (result.reused > 0 || result.downloadedOfficial > 0 || result.downloadedBmclapi > 0
        || result.switched > 0 || result.local > 0 || result.paused > 0) {
        return downloadSourceSummary(result.reused, result.downloadedOfficial,
                                     result.downloadedBmclapi, result.switched, result.local,
                                     result.paused);
    }
    return result.sourceSummary;
}

QString DownloadController::resultSourceModeName(const InstallResult &result) const
{
    return sourceModeNameFor(result.sourceModeKey, result.sourceModeName);
}

QStringList DownloadController::resultPausedFileNames(const InstallResult &result) const
{
    QStringList names;
    for (const auto &file : result.fileOutcomes) {
        if (!file.paused) continue;
        names << i18n::text("install.pausedFile.format").arg(file.label, file.relativePath);
    }
    if (names.isEmpty()) names = renderMessages(result.pausedFileMessages, result.pausedFiles);
    return names;
}

QString DownloadController::installFailureDetail(const InstallResult &result) const
{
    QString detail = result.errorMessage.isEmpty() ? result.error : result.errorMessage.render();
    if (detail.isEmpty()) detail = i18n::text("fetch.install.phase.incomplete");
    if (result.gated) detail += i18n::text("fetch.install.failure.gated_suffix");
    if (result.paused > 0) {
        const auto names = resultPausedFileNames(result);
        const auto joined = names.isEmpty() ? i18n::text("fetch.install.failure.unnamed_file")
                                            : names.join(i18n::text("fetch.list.comma"));
        detail += i18n::text("fetch.install.failure.paused_files").arg(joined);
    }
    const auto summary = resultSourceSummary(result);
    if ((result.local > 0 || result.switched > 0 || result.paused > 0) && !summary.isEmpty())
        detail += i18n::text("fetch.install.failure.actual_source").arg(summary);
    return detail;
}

QString DownloadController::installError() const
{
    if (m_installing) return QString();
    if (m_resultAvailable) {
        if (m_lastResult.ok || m_lastResult.cancelled) return QString();
        return installFailureDetail(m_lastResult);
    }
    return m_failMessage.render();
}

QStringList DownloadController::installRecoveryActions() const
{
    if (m_resultAvailable && !m_lastResult.ok && !m_lastResult.cancelled)
        return renderMessages(m_lastResult.recoveryActionMessages, m_lastResult.recoveryActions);
    return {};
}

QStringList DownloadController::installNotes() const
{
    if (!m_resultAvailable) return {};
    return renderMessages(m_lastResult.noteMessages, m_lastResult.notes);
}

QVariantList DownloadController::pausedFiles() const
{
    if (!m_resultAvailable) return {};
    return pausedFilesFor(m_lastResult);
}

QVariantMap DownloadController::installResult() const
{
    if (!m_resultAvailable) return {};
    return resultToVariantMap(m_lastResult);
}

QString DownloadController::installSummaryText() const
{
    if (!m_resultAvailable) return QString();
    if (m_lastResult.cancelled) return i18n::text("fetch.install.summary.cancelled");
    if (m_lastResult.ok) return successSummary(m_lastResult);
    return QString();
}

QString DownloadController::installStatusText() const
{
    if (m_installing) {
        if (m_cancelRequested) return i18n::text("fetch.install.cancel.cancelling");
        return progressPhase();
    }
    if (m_resultAvailable) {
        const auto &result = m_lastResult;
        if (result.cancelled) {
            const int done = qMin(result.files, result.reused + result.downloaded
                                                     + result.recovered + result.local);
            return result.files > 0
                ? i18n::text("fetch.install.status.cancelled_with_progress")
                      .arg(QString::number(done), QString::number(result.files))
                : i18n::text("fetch.install.status.cancelled");
        }
        if (result.ok) return successSummary(result);
        QStringList lines{installFailureDetail(result)};
        lines << installRecoveryActions();
        return lines.join(QLatin1Char('\n'));
    }
    return m_failMessage.render();
}

QString DownloadController::successSummary(const InstallResult &result) const
{
    const auto preferredName = sourceNameFor(result.sourceKey, result.sourceName);
    const auto modeName = resultSourceModeName(result);
    const auto summary = resultSourceSummary(result);
    const auto origin = result.sourceModeKey == QStringLiteral("auto")
        ? i18n::text("fetch.install.success.origin_preferred").arg(preferredName)
        : i18n::text("fetch.install.success.origin_locked").arg(modeName);
    QString text = i18n::text("fetch.install.success.summary")
                       .arg(result.versionId, QString::number(result.files),
                            formatInstallSize(result.bytes), origin,
                            summary.isEmpty() ? preferredName : summary);
    if (result.local > 0)
        text += i18n::text("fetch.install.success.local_files").arg(result.local);
    if (result.switched > 0) {
        QStringList switched;
        for (const auto &file : result.fileOutcomes) {
            if (!file.switched || file.reused) continue;
            switched << QStringLiteral("%1→%2").arg(file.label, downloadSourceName(file.source));
        }
        if (switched.isEmpty()) switched = result.switchedFiles;
        const auto shown = switched.mid(0, 3);
        text += i18n::text("fetch.install.success.switched")
                    .arg(shown.join(i18n::text("fetch.list.comma")),
                         switched.size() > 3 ? i18n::text("fetch.ellipsis") : QString());
    }
    if (result.loaderInstalled) {
        text += i18n::text("fetch.install.success.loader")
                    .arg(loaderKindName(result.loader.kind), result.loaderBuild.build);
    }
    if (result.optiFineInstalled) {
        text += i18n::text("fetch.install.success.optifine")
                    .arg(result.optiFineBuild,
                         result.optiFineStandalone
                             ? i18n::text("fetch.install.success.optifine_standalone")
                             : result.loader.valid()
                                   ? i18n::text("fetch.install.success.optifine_mod")
                                         .arg(loaderKindName(result.loader.kind))
                                   : i18n::text("fetch.install.success.mod"));
    }
    if (result.recovered > 0)
        text += i18n::text("fetch.install.success.recovered").arg(result.recoverySummary());
    if (result.java.isValid()) {
        text += i18n::text("fetch.install.success.java")
                    .arg(result.java.version,
                         result.javaDownloaded ? i18n::text("fetch.install.success.java_downloaded")
                                               : i18n::text("fetch.install.success.java_reused"));
    }
    return text;
}

QVariantMap DownloadController::resultToVariantMap(const InstallResult &result) const
{
    QVariantMap map;
    map.insert(QStringLiteral("ok"), result.ok);
    map.insert(QStringLiteral("cancelled"), result.cancelled);
    const auto renderedError = result.errorMessage.isEmpty() ? result.error
                                                              : result.errorMessage.render();
    QStringList failures;
    for (const auto &file : result.fileOutcomes) {
        if (file.failure.isEmpty() && file.failureMessage.isEmpty()) continue;
        failures << (file.failureMessage.isEmpty() ? file.failure : file.failureMessage.render());
    }
    if (failures.isEmpty()) failures = result.failures;
    map.insert(QStringLiteral("error"), renderedError);
    map.insert(QStringLiteral("failures"), failures);
    map.insert(QStringLiteral("gated"), result.gated);
    QVariantMap gate;
    gate.insert(QStringLiteral("active"), result.gate.active);
    gate.insert(QStringLiteral("category"), installCategoryDisplayName(result.gate.category));
    gate.insert(QStringLiteral("locked"), downloadSourceName(result.gate.locked));
    gate.insert(QStringLiteral("alternative"), downloadSourceName(result.gate.alternative));
    gate.insert(QStringLiteral("attemptedUrl"), result.gate.attemptedUrl);
    gate.insert(QStringLiteral("error"), result.gate.error);
    gate.insert(QStringLiteral("recovery"), result.gate.recovery);
    map.insert(QStringLiteral("gate"), gate);
    map.insert(QStringLiteral("paused"), result.paused);
    map.insert(QStringLiteral("pausedFiles"), resultPausedFileNames(result));
    map.insert(QStringLiteral("local"), result.local);
    map.insert(QStringLiteral("switched"), result.switched);
    QStringList switchedFiles;
    for (const auto &file : result.fileOutcomes) {
        if (!file.switched || file.reused) continue;
        switchedFiles << QStringLiteral("%1→%2").arg(file.label, downloadSourceName(file.source));
    }
    if (switchedFiles.isEmpty()) switchedFiles = result.switchedFiles;
    map.insert(QStringLiteral("switchedFiles"), switchedFiles);
    map.insert(QStringLiteral("reused"), result.reused);
    map.insert(QStringLiteral("downloaded"), result.downloaded);
    map.insert(QStringLiteral("recovered"), result.recovered);
    map.insert(QStringLiteral("files"), result.files);
    map.insert(QStringLiteral("bytes"), result.bytes);
    map.insert(QStringLiteral("downloadedBytes"), result.downloadedBytes);
    map.insert(QStringLiteral("sourceKey"), result.sourceKey);
    map.insert(QStringLiteral("sourceName"), sourceNameFor(result.sourceKey, result.sourceName));
    map.insert(QStringLiteral("sourceModeKey"), result.sourceModeKey);
    map.insert(QStringLiteral("sourceModeName"), resultSourceModeName(result));
    map.insert(QStringLiteral("sourceSummary"), resultSourceSummary(result));
    // installed 信息：安装目录、加载器、OptiFine 与 Java 的实际结果。
    map.insert(QStringLiteral("installed"), result.ok && !result.versionDirectory.isEmpty());
    map.insert(QStringLiteral("versionId"), result.versionId);
    map.insert(QStringLiteral("versionDirectory"), result.versionDirectory);
    map.insert(QStringLiteral("gameArchitecture"), result.gameArchitecture);
    map.insert(QStringLiteral("translated"), result.translated);
    map.insert(QStringLiteral("loaderInstalled"), result.loaderInstalled);
    map.insert(QStringLiteral("loaderKind"), loaderKindKey(result.loader.kind));
    map.insert(QStringLiteral("loaderFamily"), loaderKindName(result.loader.kind));
    map.insert(QStringLiteral("loaderBuild"), result.loaderBuild.build);
    map.insert(QStringLiteral("loaderFullId"), result.loaderBuild.fullId);
    map.insert(QStringLiteral("loaderVersionDirectory"), result.loaderBuild.versionDirectory);
    map.insert(QStringLiteral("loaderFiles"), result.loaderFiles);
    map.insert(QStringLiteral("optiFineInstalled"), result.optiFineInstalled);
    map.insert(QStringLiteral("optiFineStandalone"), result.optiFineStandalone);
    map.insert(QStringLiteral("optiFineBuild"), result.optiFineBuild);
    map.insert(QStringLiteral("optiFineFullId"), result.optiFineFullId);
    map.insert(QStringLiteral("optiFineVersionDirectory"), result.optiFineVersionDirectory);
    map.insert(QStringLiteral("optiFineModPlaced"), result.optiFineModPlaced);
    map.insert(QStringLiteral("optiFineModPath"), result.optiFineModPath);
    map.insert(QStringLiteral("optiFinePackageSha1"), result.optiFinePackageSha1);
    map.insert(QStringLiteral("optiFinePackageBytes"), result.optiFinePackageBytes);
    map.insert(QStringLiteral("javaValid"), result.java.isValid());
    map.insert(QStringLiteral("javaVersion"), result.java.version);
    map.insert(QStringLiteral("javaMajor"), result.java.major);
    map.insert(QStringLiteral("javaExecutable"), result.java.executable);
    map.insert(QStringLiteral("javaDirectory"), result.java.directory);
    map.insert(QStringLiteral("javaDownloaded"), result.javaDownloaded);
    map.insert(QStringLiteral("javaReused"), result.javaReused);
    map.insert(QStringLiteral("javaComponent"), result.javaComponent);
    map.insert(QStringLiteral("recoverySummary"), result.recoverySummary());
    map.insert(QStringLiteral("recoveryActions"),
               renderMessages(result.recoveryActionMessages, result.recoveryActions));
    map.insert(QStringLiteral("notes"), renderMessages(result.noteMessages, result.notes));
    // Forge+OptiFine 组合的待放置模组：调用方建立实例后可据此放入 mods/。
    QVariantList placements;
    for (const auto &placement : result.modPlacements) {
        QVariantMap item;
        item.insert(QStringLiteral("sourcePath"), placement.sourcePath);
        item.insert(QStringLiteral("fileName"), placement.fileName);
        item.insert(QStringLiteral("sha1"), placement.sha1);
        item.insert(QStringLiteral("size"), placement.size);
        placements << item;
    }
    map.insert(QStringLiteral("modPlacements"), placements);
    return map;
}

// ============================================================================
// 进度读取（由进度快照派生，QML 只绑定属性，不轮询）
// ============================================================================

QString DownloadController::progressPhase() const
{
    const auto phase = m_progressPhase.render();
    if (!phase.isEmpty()) return phase;
    if (m_installing) return i18n::text("fetch.install.phase.preparing");
    return QString();
}

QString DownloadController::progressCurrentFile() const
{
    if (!m_lastProgress.currentFile.isEmpty()) return m_lastProgress.currentFile;
    if (!m_lastProgress.current.isEmpty()) return m_lastProgress.current;
    return QString();
}

double DownloadController::progressValue() const
{
    if (m_lastProgress.totalBytes > 0) {
        // 在途字节计入进度：大文件流式下载期间百分比持续推进，不长时间停在已完成字节。
        const qint64 done = m_lastProgress.completedBytes + qMax<qint64>(0, m_lastProgress.inFlightBytes);
        return qBound(0.0, static_cast<double>(done) / static_cast<double>(m_lastProgress.totalBytes), 1.0);
    }
    if (m_lastProgress.total > 0) {
        return qBound(0.0, static_cast<double>(m_lastProgress.completed)
                           / static_cast<double>(m_lastProgress.total),
                      1.0);
    }
    return 0.0;
}

QString DownloadController::progressText() const
{
    auto text = progressPhase();
    if (text.isEmpty()) text = i18n::text("fetch.install.progress.not_started");
    if (m_lastProgress.total > 0)
        text += i18n::text("fetch.install.progress.files")
                    .arg(QString::number(m_lastProgress.completed),
                         QString::number(m_lastProgress.total));
    const qint64 received = m_lastProgress.completedBytes + qMax<qint64>(0, m_lastProgress.inFlightBytes);
    if (m_lastProgress.totalBytes > 0) {
        text += i18n::text("fetch.install.progress.bytes")
                    .arg(formatInstallSize(received), formatInstallSize(m_lastProgress.totalBytes));
        if (m_lastProgress.inFlightBytes > 0)
            text += i18n::text("fetch.install.progress.in_flight").arg(formatInstallSize(m_lastProgress.inFlightBytes));
    } else if (m_lastProgress.completedBytes > 0) {
        text += i18n::text("fetch.install.progress.processed").arg(formatInstallSize(m_lastProgress.completedBytes));
    }
    if (m_installing && !m_lastProgress.currentFile.isEmpty())
        text += i18n::text("fetch.install.progress.current").arg(m_lastProgress.currentFile);
    return text;
}

QString DownloadController::progressSourceSummary() const
{
    const auto &p = m_lastProgress;
    if (p.reused == 0 && p.downloadedOfficial == 0 && p.downloadedBmclapi == 0 && p.switched == 0
        && p.local == 0 && p.paused == 0)
        return QString();
    return downloadSourceSummary(p.reused, p.downloadedOfficial, p.downloadedBmclapi, p.switched,
                                p.local, p.paused);
}