#include "catalog.h"

#include "i18n.h"
#include "install.h"
#include "legacy.h"
#include "loader.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QtConcurrentRun>

namespace {

// 追加说明/未知项：同时保留创建时的译文与稳定键消息，已保存的预览在语言切换后按消息重译；
// 来自加载器/历史兜底等外部模块的文本用 Message::raw 原样直通。
void addNote(VersionPreview *preview, const i18n::Message &message)
{
    preview->noteMessages.append(message);
    preview->notes.append(message.render());
}

void addUnknown(VersionPreview *preview, const i18n::Message &message)
{
    preview->unknownMessages.append(message);
    preview->unknown.append(message.render());
}

void addCatalogNote(Catalog *catalog, const i18n::Message &message)
{
    catalog->noteMessages.append(message);
    catalog->notes.append(message.render());
}


constexpr qint64 kMaxBodyBytes = 64 * 1024 * 1024;

QString manifestUrl()
{
    return QStringLiteral("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json");
}

// 版本清单与版本描述经统一元数据预取接缝取数：瞬时错误在同一来源上额外重试一次，
// 来源顺序与锁定 gating 仍由 downloadMetadataBatch 保持一致。
DownloadMetadata fetchCatalogMetadata(const QUrl &official, const QString &category,
                                      const DownloadSourcePolicy &source,
                                      const CatalogFetch &fetch,
                                      bool allowOtherSource = false)
{
    MetadataPrefetchItem request;
    request.official = official;
    request.category = category;
    request.maxBytes = kMaxBodyBytes;
    request.allowOtherSource = allowOtherSource;
    MetadataPrefetchOptions options;
    options.concurrency = 1;
    options.retries = 1;
    options.retryDelayMs = 200;
    options.rateLimitDelayMs = 600;
    return downloadMetadataBatch({request}, source, fetch, options).items.first();
}

QString safeFileName(const QString &name)
{
    static const QRegularExpression invalid(QStringLiteral("[^A-Za-z0-9._-]"));
    QString safe = name;
    safe.replace(invalid, QStringLiteral("_"));
    while (safe.startsWith(QLatin1Char('.'))) safe.remove(0, 1);
    if (safe.isEmpty()) safe = QStringLiteral("version");
    return safe.left(120);
}

bool readFile(const QString &path, QByteArray *bytes)
{
    const QFileInfo info(path);
    if (!info.isFile() || info.size() > kMaxBodyBytes) return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    *bytes = file.readAll();
    return true;
}

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QByteArray existing;
    if (readFile(path, &existing) && existing == bytes) return true;
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return file.write(bytes) == bytes.size();
}

// 预览只比较大小：安装阶段会重新校验 SHA1，这里不读取大文件内容。
bool presentFile(const QString &root, const QString &relative, qint64 bytes)
{
    if (root.isEmpty() || relative.isEmpty() || bytes < 0 || !mcmeta::safeRelative(relative))
        return false;
    const QFileInfo file(QDir(root).filePath(relative));
    return file.isFile() && file.size() == bytes;
}

// 把锁定来源的缺项结果整理成可直接展示的原因与恢复动作。
QString gateText(const DownloadMetadata &meta)
{
    QString text = meta.error;
    if (meta.recovery.isEmpty()) return text;
    return i18n::text("install.gate.withRecovery").arg(text, meta.recovery.join(i18n::text("install.list.separator")));
}

bool parseManifest(const QByteArray &body, Catalog *catalog)
{
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(body, &parseError);
    if (!document.isObject()) {
        catalog->errorMessage = i18n::message("install.catalog.error.parseManifest", {parseError.errorString()});
        catalog->error = catalog->errorMessage.render();
        return false;
    }
    const auto root = document.object();
    const auto latest = root.value(QStringLiteral("latest")).toObject();
    catalog->latestRelease = latest.value(QStringLiteral("release")).toString();
    catalog->latestSnapshot = latest.value(QStringLiteral("snapshot")).toString();
    for (const auto &entry : root.value(QStringLiteral("versions")).toArray()) {
        const auto object = entry.toObject();
        CatalogVersion version;
        version.id = object.value(QStringLiteral("id")).toString();
        version.type = object.value(QStringLiteral("type")).toString();
        version.url = QUrl(object.value(QStringLiteral("url")).toString());
        version.releaseTime = object.value(QStringLiteral("releaseTime")).toString();
        version.sha1 = object.value(QStringLiteral("sha1")).toString();
        if (version.id.isEmpty() || version.url.isEmpty()) {
            addCatalogNote(catalog, i18n::message("install.catalog.note.skippedManifestEntries"));
            continue;
        }
        catalog->versions.append(version);
    }
    if (catalog->versions.isEmpty()) {
        catalog->errorMessage = i18n::message("install.catalog.error.noVersionEntries");
        catalog->error = catalog->errorMessage.render();
        return false;
    }
    return true;
}

QString versionClientPath(const QString &id)
{
    return QStringLiteral("versions/") + id + QLatin1Char('/') + id + QStringLiteral(".jar");
}

struct LibraryFile {
    QString label;
    QString path;
    qint64 bytes = -1;
};

void appendLibraryFiles(const QJsonObject &library, QVector<LibraryFile> *files, VersionPreview *preview)
{
    const auto name = library.value(QStringLiteral("name")).toString();
    const auto downloads = library.value(QStringLiteral("downloads")).toObject();
    const auto artifact = downloads.value(QStringLiteral("artifact")).toObject();
    if (!artifact.isEmpty()) {
        const auto path = artifact.value(QStringLiteral("path")).toString();
        if (!mcmeta::safeRelative(path)) {
            addNote(preview, i18n::message("install.catalog.note.libraryInvalidPath", {name}));
        } else if (mcmeta::matchesThisArchitecture(name, path)) {
            files->append({name, QStringLiteral("libraries/") + path,
                           artifact.value(QStringLiteral("size")).toInteger(-1)});
        }
    }
    const auto natives = library.value(QStringLiteral("natives")).toObject();
    if (!natives.isEmpty()) {
        const auto classifier = natives.value(mcmeta::platformName()).toString();
        if (!classifier.isEmpty()) {
            const auto native = downloads.value(QStringLiteral("classifiers")).toObject()
                                    .value(classifier).toObject();
            const auto path = native.value(QStringLiteral("path")).toString();
            if (!mcmeta::safeRelative(path))
                addNote(preview, i18n::message("install.catalog.note.libraryNativeMissing", {name}));
            else
                files->append({name, QStringLiteral("libraries/") + path,
                               native.value(QStringLiteral("size")).toInteger(-1)});
        }
    }
}

bool objectPresent(const QString &root, const QString &name, const QString &hash, qint64 bytes,
                   bool virtualLayout, const QString &indexId)
{
    if (presentFile(root, QStringLiteral("assets/objects/") + hash.left(2) + QLatin1Char('/') + hash,
                    bytes))
        return true;
    if (!virtualLayout || !mcmeta::safeRelative(name)) return false;
    if (presentFile(root, QStringLiteral("resources/") + name, bytes)) return true;
    return presentFile(root, QStringLiteral("assets/virtual/") + indexId + QLatin1Char('/') + name,
                       bytes);
}

void fillPreview(const QJsonObject &data, const CatalogVersion &version, const QString &reuseRoot,
                 VersionPreview &preview)
{
    if (data.value(QStringLiteral("id")).toString() != version.id) {
        addNote(&preview, i18n::message("install.catalog.note.versionIdMismatch",
                                        {data.value(QStringLiteral("id")).toString(), version.id}));
    }
    // 记录未声明大小的项目数；预计下载量只累加已声明大小，并在说明里点明差额。
    int unknownSizes = 0;

    const auto java = data.value(QStringLiteral("javaVersion")).toObject();
    preview.javaMajor = java.value(QStringLiteral("majorVersion")).toInt();
    preview.javaComponent = java.value(QStringLiteral("component")).toString();
    preview.javaDeclared = preview.javaMajor > 0;
    if (!preview.javaDeclared) {
        // 2013 年的 18 个旧格式版本没有 javaVersion：按官方启动器默认 Java 8 显示，
        // 并明确标成兼容兜底而非硬性要求；无法判断时才列为未知项。
        const auto fallback = legacy::javaFallback(data);
        if (fallback.applicable) {
            preview.javaMajor = fallback.major;
            preview.javaComponent = fallback.component;
            addNote(&preview, i18n::Message::raw(fallback.basis));
        } else {
            addUnknown(&preview, i18n::message("install.catalog.unknown.javaUndeclared"));
        }
    }

    const bool idSafe = mcmeta::safeRelative(version.id);

    PreviewCategory client{i18n::source("install.category.client")};
    const auto clientMeta = data.value(QStringLiteral("downloads")).toObject()
                                .value(QStringLiteral("client")).toObject();
    if (clientMeta.isEmpty()) {
        client.unknown = 1;
        ++unknownSizes;
        addUnknown(&preview, i18n::message("install.catalog.unknown.clientMissing"));
    } else if (!idSafe) {
        client.unknown = 1;
        ++unknownSizes;
        addUnknown(&preview, i18n::message("install.catalog.unknown.clientUnsafeId"));
    } else {
        preview.clientPath = versionClientPath(version.id);
        preview.clientBytes = clientMeta.value(QStringLiteral("size")).toInteger(-1);
        client.count = 1;
        client.bytes = preview.clientBytes;
        if (preview.clientBytes < 0) {
            client.unknown = 1;
            ++unknownSizes;
            addUnknown(&preview, i18n::message("install.catalog.unknown.clientSizeMissing", {version.id}));
        } else if (presentFile(reuseRoot, preview.clientPath, preview.clientBytes)) {
            client.reusable = 1;
            client.reusableBytes = preview.clientBytes;
        }
    }

    PreviewCategory libraries{i18n::source("install.category.libraries")};
    QVector<LibraryFile> libraryFiles;
    for (const auto &entry : data.value(QStringLiteral("libraries")).toArray()) {
        const auto library = entry.toObject();
        if (!mcmeta::appliesToThisPlatform(library)) continue;
        appendLibraryFiles(library, &libraryFiles, &preview);
    }
    QSet<QString> seenPaths;
    for (const auto &file : libraryFiles) {
        if (seenPaths.contains(file.path)) continue;
        seenPaths.insert(file.path);
        ++libraries.count;
        if (file.bytes < 0) {
            ++libraries.unknown;
            ++unknownSizes;
            addUnknown(&preview, i18n::message("install.catalog.unknown.librarySizeMissing", {file.label}));
            continue;
        }
        libraries.bytes = (libraries.bytes < 0 ? 0 : libraries.bytes) + file.bytes;
        if (presentFile(reuseRoot, file.path, file.bytes)) {
            ++libraries.reusable;
            libraries.reusableBytes += file.bytes;
        }
    }
    if (libraryFiles.isEmpty()) libraries.bytes = 0;

    PreviewCategory indexCategory{i18n::source("install.category.assetIndex")};
    PreviewCategory assetsCategory{i18n::source("install.category.assets")};
    const auto assetIndex = data.value(QStringLiteral("assetIndex")).toObject();
    if (assetIndex.isEmpty()) {
        indexCategory.unknown = 1;
        assetsCategory.unknown = 1;
        ++unknownSizes;
        addUnknown(&preview, i18n::message("install.catalog.unknown.assetIndexMissing"));
    } else {
        preview.assetIndexId = assetIndex.value(QStringLiteral("id")).toString();
        preview.assetIndexBytes = assetIndex.value(QStringLiteral("size")).toInteger(-1);
        preview.assetsBytes = assetIndex.value(QStringLiteral("totalSize")).toInteger(-1);
        const bool indexIdSafe = mcmeta::safeRelative(preview.assetIndexId)
            && !preview.assetIndexId.contains(QLatin1Char('/'));
        if (!indexIdSafe) {
            indexCategory.unknown = 1;
            ++unknownSizes;
            addUnknown(&preview, i18n::message("install.catalog.unknown.assetIndexUnsafeId"));
        } else {
            indexCategory.count = 1;
            indexCategory.bytes = preview.assetIndexBytes;
            if (preview.assetIndexBytes < 0) {
                indexCategory.unknown = 1;
                ++unknownSizes;
                addUnknown(&preview, i18n::message("install.catalog.unknown.assetIndexSizeMissing"));
            }
            const auto indexPath = QStringLiteral("assets/indexes/") + preview.assetIndexId
                + QStringLiteral(".json");
            QByteArray indexBody;
            QJsonObject localIndex;
            if (!reuseRoot.isEmpty()) {
                const QFileInfo local(QDir(reuseRoot).filePath(indexPath));
                const bool sizeMatches = preview.assetIndexBytes < 0
                    || local.size() == preview.assetIndexBytes;
                if (local.isFile() && sizeMatches && readFile(local.absoluteFilePath(), &indexBody)) {
                    const auto declaredSha1 = assetIndex.value(QStringLiteral("sha1")).toString();
                    const bool digestMatches = declaredSha1.isEmpty()
                        || QCryptographicHash::hash(indexBody, QCryptographicHash::Sha1).toHex()
                            == declaredSha1.toLatin1();
                    const auto document = QJsonDocument::fromJson(indexBody);
                    if (digestMatches && document.isObject()) {
                        localIndex = document.object();
                        indexCategory.reusable = 1;
                        indexCategory.reusableBytes = local.size();
                    }
                }
            }
            const auto objects = localIndex.value(QStringLiteral("objects")).toObject();
            if (!localIndex.isEmpty() && !objects.isEmpty()) {
                static const QRegularExpression validHash(QStringLiteral("^[a-f0-9]{40}$"));
                const bool virtualLayout = localIndex.value(QStringLiteral("map_to_resources")).toBool()
                    || localIndex.value(QStringLiteral("virtual")).toBool();
                if (localIndex.value(QStringLiteral("virtual")).toBool())
                    addNote(&preview, i18n::message("install.catalog.note.virtualLayout", {preview.assetIndexId}));
                else if (localIndex.value(QStringLiteral("map_to_resources")).toBool())
                    addNote(&preview, i18n::message("install.catalog.note.mapToResources"));
                qint64 declaredObjectBytes = 0;
                int reusable = 0;
                qint64 reusableBytes = 0;
                int unknownObjects = 0;
                for (auto it = objects.constBegin(); it != objects.constEnd(); ++it) {
                    const auto object = it.value().toObject();
                    const auto hash = object.value(QStringLiteral("hash")).toString();
                    const auto size = object.value(QStringLiteral("size")).toInteger(-1);
                    if (!validHash.match(hash).hasMatch() || size < 0) {
                        ++unknownObjects;
                        continue;
                    }
                    declaredObjectBytes += size;
                    if (objectPresent(reuseRoot, it.key(), hash, size, virtualLayout,
                                      preview.assetIndexId)) {
                        ++reusable;
                        reusableBytes += size;
                    }
                }
                assetsCategory.count = objects.size();
                assetsCategory.bytes = preview.assetsBytes >= 0 ? preview.assetsBytes
                                                                 : declaredObjectBytes;
                assetsCategory.reusable = reusable;
                assetsCategory.reusableBytes = reusableBytes;
                if (unknownObjects > 0) {
                    assetsCategory.unknown = unknownObjects;
                    ++unknownSizes;
                    addUnknown(&preview, i18n::message("install.catalog.unknown.assetObjectMissing", {unknownObjects}));
                }
            } else {
                assetsCategory.bytes = preview.assetsBytes;
                addNote(&preview, i18n::message("install.catalog.note.assetIndexNotRead"));
            }
        }
    }

    PreviewCategory logging{i18n::source("install.category.logging")};
    const auto loggingFile = data.value(QStringLiteral("logging")).toObject()
                                 .value(QStringLiteral("client")).toObject()
                                 .value(QStringLiteral("file")).toObject();
    if (!loggingFile.isEmpty()) {
        const auto id = loggingFile.value(QStringLiteral("id")).toString();
        const bool loggingNameSafe = mcmeta::safeRelative(id) && !id.contains(QLatin1Char('/'));
        logging.count = 1;
        preview.loggingPath = loggingNameSafe ? QStringLiteral("assets/log_configs/") + id : QString();
        preview.loggingBytes = loggingFile.value(QStringLiteral("size")).toInteger(-1);
        logging.bytes = preview.loggingBytes;
        if (!loggingNameSafe || preview.loggingBytes < 0) {
            logging.unknown = 1;
            ++unknownSizes;
            addUnknown(&preview, i18n::message("install.catalog.unknown.loggingMissing"));
        } else if (presentFile(reuseRoot, preview.loggingPath, preview.loggingBytes)) {
            logging.reusable = 1;
            logging.reusableBytes = preview.loggingBytes;
        }
    } else {
        logging.bytes = 0;
    }

    preview.categories << client << libraries << indexCategory << assetsCategory << logging;
    preview.totalBytes = 0;
    preview.reusableBytes = 0;
    for (const auto &category : preview.categories) {
        if (category.bytes > 0) preview.totalBytes += category.bytes;
        preview.reusableBytes += category.reusableBytes;
    }
    preview.downloadBytes = preview.totalBytes - preview.reusableBytes;
    preview.unknownItems = preview.unknown.size();
    if (unknownSizes > 0) {
        addNote(&preview, i18n::message("install.catalog.note.unknownSizes", {unknownSizes}));
    }
    if (!reuseRoot.isEmpty()) {
        addNote(&preview, i18n::message("install.catalog.note.reuseBySize"));
    }
}

} // namespace

const PreviewCategory *VersionPreview::category(const QString &name) const
{
    for (const auto &entry : categories) {
        if (entry.name == name) return &entry;
    }
    return nullptr;
}

CatalogCache CatalogCache::defaults()
{
    const auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return {base + QStringLiteral("/catalog")};
}

QString CatalogCache::manifestFile() const
{
    return directory + QStringLiteral("/version_manifest_v2.json");
}

QString CatalogCache::versionFile(const CatalogVersion &version) const
{
    const auto name = version.sha1.isEmpty() ? safeFileName(version.id) : version.sha1;
    return directory + QStringLiteral("/versions/") + name + QStringLiteral(".json");
}

QFuture<Catalog> loadCatalog(CatalogFetch fetch, const CatalogCache &cache,
                             DownloadSourcePolicy source)
{
    const QString cacheFile = cache.manifestFile();
    return QtConcurrent::run([fetch, cacheFile, source](QPromise<Catalog> &job) {
        Catalog result;
        QByteArray body;
        QString fetchError;
        bool fetched = false;
        if (!fetch) {
            fetchError = i18n::text("install.error.fetchNotConfigured");
        } else {
            const auto meta = fetchCatalogMetadata(QUrl(manifestUrl()),
                                                   i18n::source("install.category.manifest"), source, fetch);
            if (meta.ok) {
                fetched = true;
                body = meta.body;
            } else {
                fetchError = gateText(meta);
            }
        }
        if (fetched) {
            Catalog parsed;
            if (parseManifest(body, &parsed)) {
                if (!writeFile(cacheFile, body))
                    addCatalogNote(&parsed, i18n::message("install.catalog.note.manifestCacheWriteFailed"));
                job.addResult(parsed);
                return;
            }
            result.error = parsed.error;
            result.errorMessage = parsed.errorMessage;
        } else {
            // 外层说明按稳定键保存（语言切换后重译）；fetchError 可能是嵌套的外部取数
            // 原始错误或已本地化的缺项说明，作为原始参数原样传递。
            result.errorMessage =
                i18n::message("install.catalog.error.fetchManifest", {fetchError});
            result.error = result.errorMessage.render();
        }
        // 取数或解析失败时回落到上一次成功写入的缓存；两者都不可用时保留错误供界面重试。
        QByteArray cached;
        if (readFile(cacheFile, &cached)) {
            Catalog fallback;
            if (parseManifest(cached, &fallback)) {
                fallback.fromCache = true;
                const auto cacheNote = i18n::message("install.catalog.note.manifestFromCache");
                fallback.noteMessages.prepend(cacheNote);
                fallback.notes.prepend(cacheNote.render());
                job.addResult(fallback);
                return;
            }
        }
        job.addResult(result);
    });
}

QFuture<VersionPreview> previewVersion(const CatalogVersion &version, CatalogFetch fetch,
                                       const CatalogCache &cache, const QString &reuseRoot,
                                       const QString &loaderFamily,
                                       const QString &loaderBuild, const QString &gameRoot,
                                       DownloadSourcePolicy source,
                                       bool allowMetadataSourceSwitch)
{
    const QString cacheFile = cache.versionFile(version);
    return QtConcurrent::run([version, fetch, cacheFile, reuseRoot, loaderFamily, loaderBuild,
                              gameRoot, source, allowMetadataSourceSwitch, cache](
                                  QPromise<VersionPreview> &job) {
        VersionPreview preview;
        preview.id = version.id;
        preview.type = version.type;

        QByteArray body;
        bool fromCache = false;
        QString failure;
        if (readFile(cacheFile, &body) && !body.isEmpty()) {
            if (QJsonDocument::fromJson(body).isObject()) fromCache = true;
        }
        QJsonDocument document;
        DownloadMetadata fetchedMeta;
        if (fromCache) {
            document = QJsonDocument::fromJson(body);
        } else {
            const auto meta = fetchCatalogMetadata(version.url, i18n::source("install.category.versionBody"),
                                                   source, fetch, allowMetadataSourceSwitch);
            fetchedMeta = meta;
            if (meta.ok) {
                body = meta.body;
                document = QJsonDocument::fromJson(body);
                if (!document.isObject()) failure = i18n::text("install.catalog.error.invalidJsonObject");
            } else {
                failure = gateText(meta);
                preview.gated = meta.gated;
                preview.gateCategory = i18n::source("install.category.versionBody");
                preview.gateError = meta.error;
                preview.gateErrorMessage = meta.errorMessage.isEmpty()
                    ? i18n::Message::raw(meta.error) : meta.errorMessage;
                preview.recovery = meta.recovery;
                preview.recoveryMessages = meta.recoveryMessages;
            }
            if (!document.isObject()) {
                preview.errorMessage = i18n::message("install.catalog.error.fetchVersionDescription",
                                                     {version.id, failure});
                preview.error = preview.errorMessage.render();
                job.addResult(preview);
                return;
            }
        }
        if (fromCache) {
            addNote(&preview, i18n::message("install.catalog.note.versionFromCache"));
        } else if (!writeFile(cacheFile, body)) {
            addNote(&preview, i18n::message("install.catalog.note.versionCacheWriteFailed"));
        }
        if (!fromCache && fetchedMeta.switched)
            addNote(&preview, i18n::message("install.catalog.note.versionSwitchedSource",
                                            {downloadSourceName(fetchedMeta.source)}));
        preview.fromCache = fromCache;
        fillPreview(document.object(), version, reuseRoot, preview);
        if (!loaderFamily.isEmpty()) {
            LoaderKind kind = LoaderKind::None;
            if (!parseLoaderKind(loaderFamily, &kind) || kind == LoaderKind::None) {
                preview.loaderErrorMessage =
                    i18n::message("install.catalog.error.unknownLoader", {loaderFamily});
                preview.loaderError = preview.loaderErrorMessage.render();
            } else {
                InstallPlan plan;
                LoaderBuild build;
                QString loaderError;
                // 加载器元数据不在 BMCLAPI 镜像内：锁定 BMCLAPI 时按 09 规则暂停并给出
                // 授权恢复入口；只有玩家授权仅为元数据换源后才请求官方 Meta/Maven。
                bool loaderMetadataGated = false;
                QString loaderMetadataGateError;
                const auto loaderFetch = policyLoaderFetch(fetch, source,
                                                           allowMetadataSourceSwitch,
                                                           &loaderMetadataGated,
                                                           &loaderMetadataGateError);
                if (!buildLoaderPlan(LoaderSelection{kind, loaderBuild}, version, loaderFetch,
                                     cache, gameRoot, reuseRoot, &plan, &build, &loaderError)) {
                    preview.loaderError = loaderError;
                    // 加载器模块返回的错误文本按原始外部文本直通，不尝试反查键。
                    preview.loaderErrorMessage = i18n::Message::raw(loaderError);
                    preview.unknown.append(loaderError);
                    preview.unknownMessages.append(preview.loaderErrorMessage);
                    preview.notes << loaderError;
                    preview.noteMessages.append(preview.loaderErrorMessage);
                    preview.unknownItems = preview.unknown.size();
                    if (loaderMetadataGated) {
                        preview.gated = true;
                        preview.gateCategory = i18n::source("install.category.loaderMetadata");
                        preview.gateError = loaderError;
                        preview.gateErrorMessage = preview.loaderErrorMessage;
                        preview.recovery = {i18n::text("install.action.retry"),
                                            i18n::text("install.action.switchLoaderMetadataSourceOnly")};
                        preview.recoveryMessages = {i18n::message("install.action.retry"),
                                                    i18n::message("install.action.switchLoaderMetadataSourceOnly")};
                    }
                } else {
                    for (const auto &category : plan.categories) {
                        auto existing = false;
                        for (auto &target : preview.categories) {
                            if (target.name != category.name) continue;
                            target.count += category.count;
                            if (category.bytes > 0)
                                target.bytes = (target.bytes < 0 ? 0 : target.bytes)
                                    + category.bytes;
                            target.reusable += category.reusable;
                            target.reusableBytes += category.reusableBytes;
                            existing = true;
                            break;
                        }
                        if (!existing) {
                            PreviewCategory converted;
                            converted.name = category.name;
                            converted.count = category.count;
                            converted.bytes = category.bytes;
                            converted.reusable = category.reusable;
                            converted.reusableBytes = category.reusableBytes;
                            preview.categories.append(converted);
                        }
                    }
                    preview.totalBytes += plan.totalBytes;
                    preview.reusableBytes += plan.reusableBytes;
                    preview.downloadBytes = preview.totalBytes - preview.reusableBytes;
                    preview.unknownItems = preview.unknown.size();
                    for (const auto &note : plan.notes) {
                        preview.noteMessages.append(i18n::Message::raw(note));
                        preview.notes.append(note);
                    }
                    preview.loaderFamily = loaderKindName(kind);
                    preview.loaderBuild = build.build;
                    preview.loaderFullId = build.fullId;
                    preview.loaderVersionDirectory = build.versionDirectory;
                    if (build.requiredJavaMajor > preview.javaMajor) {
                        preview.javaMajor = build.requiredJavaMajor;
                        preview.javaDeclared = true;
                    }
                }
            }
        }
        preview.loaded = true;
        job.addResult(preview);
    });
}