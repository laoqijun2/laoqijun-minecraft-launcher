#include "loader.h"

#include "download.h"
#include "i18n.h"
#include "install.h"
#include "legacy.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <algorithm>

// LiteLoader 的历史发行适配器：只读取发布方发行清单 versions.json 与原版版本描述，
// 生成 launchwrapper 分层配置（原版 minecraftArguments + --tweakClass）与依赖库清单，
// 再交给共享的安装、检查与启动路径。不复制游戏文件、不改写原版版本描述。
//
// 来源事实（2026-12-22 实测）：
// - 发布方清单 https://dl.liteloader.com/versions/versions.json 在 HTTP 与 HTTPS 均返回 500；
//   文档列出的 BMCLAPI 镜像地址
//   https://bmclapi2.bangbang93.com/maven/com/mumfrey/liteloader/versions.json 返回同一份
//   22495 字节清单（其 MD5 与发布方清单字段一致），因此官方取数失败时回落到镜像并注明。
// - 最新构建的 jar 在 BMCLAPI 镜像 /maven/com/mumfrey/liteloader/<目录>/<文件> 可取得，
//   实测 MD5 与发布方清单一致（1.7.10、1.8、1.9.4、1.10.2、1.12.2 已核对）；1.12.2 的
//   1680383 字节产物与发布方 Jenkins 的 liteloader-1.12.2-SNAPSHOT-release.jar 逐字节相同。
//   镜像只保存每个游戏版本的最新构建，历史构建按缺项报告。
namespace {

constexpr qint64 kMaxBodyBytes = 64LL * 1024 * 1024;
const QString officialManifestUrl = QStringLiteral("https://dl.liteloader.com/versions/versions.json");
const QString mirrorManifestUrl =
    QStringLiteral("https://bmclapi2.bangbang93.com/maven/com/mumfrey/liteloader/versions.json");
const QString publisherArtifactRoot = QStringLiteral("https://dl.liteloader.com/versions/");
const int liteLoaderJavaMajor = 8;  // LiteLoader 1.5.2–1.12.2 对应 Java 8（见 issue 24 证据）

bool readBody(const QString &path, QByteArray *body)
{
    const QFileInfo info(path);
    if (!info.isFile() || info.size() > kMaxBodyBytes) return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    *body = file.readAll();
    return true;
}

bool writeBody(const QString &path, const QByteArray &body)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(body) != body.size()) return false;
    return file.commit();
}

bool fetchBody(const QUrl &url, const CatalogFetch &fetch, QByteArray *body, QString *error)
{
    if (!fetch) {
        *error = i18n::text("loaders.common.fetch_not_configured");
        return false;
    }
    QString failure;
    if (!fetch(url, body, &failure)) {
        *error = failure.isEmpty() ? i18n::text("loaders.common.fetch_failed") : failure;
        return false;
    }
    if (body->size() > kMaxBodyBytes) {
        *error = i18n::text("loaders.common.response_too_large");
        return false;
    }
    return true;
}

bool validHex(const QByteArray &body, int length, QString *hash)
{
    const QRegularExpression valid(QStringLiteral("^[a-f0-9]{%1}$").arg(length));
    const auto text = QString::fromLatin1(body).trimmed().toLower();
    if (!valid.match(text).hasMatch()) return false;
    *hash = text;
    return true;
}

bool isHex(const QString &value, int length)
{
    const QRegularExpression valid(QStringLiteral("^[a-f0-9]{%1}$").arg(length));
    return valid.match(value).hasMatch();
}

InstallCategory *categoryFor(InstallPlan *plan, const QString &name)
{
    for (auto &entry : plan->categories) {
        if (entry.name == name) return &entry;
    }
    plan->categories.append(InstallCategory{name});
    return &plan->categories.last();
}

void addPlanFile(InstallPlan *plan, const DownloadItem &item, bool reusable)
{
    auto *category = categoryFor(plan, item.category);
    ++category->count;
    if (item.size >= 0) category->bytes += item.size;
    if (reusable) {
        ++category->reusable;
        if (item.size >= 0) category->reusableBytes += item.size;
    }
    if (item.size < 0) {
        ++plan->unknownSizes;
        plan->notes << i18n::text("loaders.common.unknown_size").arg(item.label);
    } else {
        plan->totalBytes += item.size;
    }
    if (reusable) {
        ++plan->reusableFiles;
        if (item.size > 0) plan->reusableBytes += item.size;
    }
}

bool alreadyPresent(const QString &gameRoot, const QString &reuseRoot, const DownloadItem &item)
{
    if (fileMatches(QDir(gameRoot).filePath(item.relativePath), item.sha1, item.size, item.md5))
        return true;
    return !reuseRoot.isEmpty()
        && fileMatches(QDir(reuseRoot).filePath(item.relativePath), item.sha1, item.size,
                       item.md5);
}

// 发行清单的一次读取结果：官方主机优先，失败后改用文档列出的 BMCLAPI 镜像，最后回落缓存。
struct ManifestFetch {
    bool ok = false;
    bool fromCache = false;
    bool fromMirror = false;
    QByteArray body;
    QStringList notes;
    QString error;
};

ManifestFetch fetchManifest(const CatalogFetch &fetch, const CatalogCache &cache)
{
    ManifestFetch result;
    const auto cacheFile = cache.directory.isEmpty()
        ? QString()
        : cache.directory + QStringLiteral("/liteloader/versions.json");
    QString officialError;
    QByteArray body;
    if (fetchBody(QUrl(officialManifestUrl), fetch, &body, &officialError)) {
        result.ok = true;
        result.body = body;
        result.notes << i18n::text("loaders.liteloader.manifest.official_source_note");
    } else {
        QString mirrorError;
        if (fetchBody(QUrl(mirrorManifestUrl), fetch, &body, &mirrorError)) {
            result.ok = true;
            result.fromMirror = true;
            result.body = body;
            result.notes << i18n::text("loaders.liteloader.manifest.fallback_to_mirror")
                             .arg(officialManifestUrl, officialError, mirrorManifestUrl);
        } else if (!cacheFile.isEmpty() && readBody(cacheFile, &body)) {
            result.ok = true;
            result.fromCache = true;
            result.body = body;
            result.notes << i18n::text("loaders.liteloader.manifest.using_cache");
        } else {
            result.error = i18n::text("loaders.liteloader.manifest.fetch_failed")
                               .arg(officialManifestUrl, officialError, mirrorManifestUrl,
                                    mirrorError);
            return result;
        }
    }
    if (!result.fromCache && !cacheFile.isEmpty() && !writeBody(cacheFile, result.body))
        result.notes << i18n::text("loaders.liteloader.manifest.cache_write_failed");
    return result;
}

struct LiteLibrary {
    QString name;
    QString declaredUrl;
};

struct LiteBuild {
    QString build;   // 对外构建标识：发布版为 version（如 1.10.2、1.7.10_04），快照为 1.10.2-SNAPSHOT
    QString version; // 发布方 Maven 版本坐标
    QString file;    // 版本坐标目录下的文件名
    QString md5;
    QString tweakClass;
    QString stream; // RELEASE / SNAPSHOT
    bool stable = false;
    bool latest = false;  // 该分区（发布/快照）最近一次构建；BMCLAPI 镜像只保存它
    qint64 timestamp = 0;
    QVector<LiteLibrary> libraries;
};

struct ParsedVersion {
    QVector<LiteBuild> builds;
    QString recommended;  // 有稳定版时取最新稳定版，否则取最新的快照
    QString error;
};

bool parseLibraryList(const QJsonValue &value, QVector<LiteLibrary> *libraries)
{
    for (const auto &item : value.toArray()) {
        const auto object = item.toObject();
        LiteLibrary library;
        library.name = object.value(QStringLiteral("name")).toString().trimmed();
        library.declaredUrl = object.value(QStringLiteral("url")).toString().trimmed();
        if (library.name.isEmpty()) continue;
        const auto parts = library.name.split(':');
        if (parts.size() < 3 || parts.size() > 4) return false;
        if (parts.at(0).isEmpty() || parts.at(1).isEmpty() || parts.at(2).isEmpty()) return false;
        libraries->append(library);
    }
    return true;
}

// 解析某个游戏版本的分区：artefacts（RELEASE）与 snapshots（SNAPSHOT）。
// 每个分区里 md5 键是具体构建，latest 是内容相同的别名，不作为单独构建列出。
bool parseBuilds(const QJsonObject &versionEntry, const QString &gameVersion,
                 QVector<LiteBuild> *builds, QString *error)
{
    Q_UNUSED(gameVersion);
    Q_UNUSED(error);
    const QRegularExpression tweakPattern(
        QStringLiteral("^com\\.mumfrey\\.liteloader\\.[A-Za-z_$][A-Za-z0-9_$.]*$"));
    for (const auto &section : {QStringLiteral("artefacts"), QStringLiteral("snapshots")}) {
        if (!versionEntry.contains(section)) continue;
        const auto artefacts = versionEntry.value(section).toObject()
                                   .value(QStringLiteral("com.mumfrey:liteloader")).toObject();
        if (artefacts.isEmpty()) continue;
        QString latestMd5;
        const auto latest = artefacts.value(QStringLiteral("latest")).toObject();
        if (!latest.isEmpty())
            latestMd5 = latest.value(QStringLiteral("md5")).toString().trimmed().toLower();
        for (auto it = artefacts.constBegin(); it != artefacts.constEnd(); ++it) {
            if (it.key() == QStringLiteral("latest")) continue;
            const auto entry = it.value().toObject();
            LiteBuild build;
            build.version = entry.value(QStringLiteral("version")).toString().trimmed();
            build.file = entry.value(QStringLiteral("file")).toString().trimmed();
            build.md5 = entry.value(QStringLiteral("md5")).toString().trimmed().toLower();
            build.tweakClass = entry.value(QStringLiteral("tweakClass")).toString().trimmed();
            build.stream = entry.value(QStringLiteral("stream")).toString().trimmed().toUpper();
            if (build.stream.isEmpty())
                build.stream = section == QStringLiteral("artefacts")
                    ? QStringLiteral("RELEASE") : QStringLiteral("SNAPSHOT");
            build.stable = build.stream == QStringLiteral("RELEASE");
            const auto timestamp = entry.value(QStringLiteral("timestamp"));
            build.timestamp = timestamp.isString() ? timestamp.toString().toLongLong()
                                                   : timestamp.toInteger();
            if (build.version.isEmpty() || !mcmeta::safeRelative(build.version)
                || build.version.contains('/'))
                return false;
            if (build.file.isEmpty() || !mcmeta::safeRelative(build.file)
                || build.file.contains('/'))
                return false;
            if (!isHex(build.md5, 32)) return false;
            if (!tweakPattern.match(build.tweakClass).hasMatch()) return false;
            if (!parseLibraryList(entry.value(QStringLiteral("libraries")), &build.libraries))
                return false;
            build.build = build.version;
            if (latestMd5.isEmpty() || build.md5 == latestMd5) build.latest = true;
            // 同一 version 出现多次时保留时间较新的一个，避免路径冲突。
            bool replaced = false;
            for (auto &existing : *builds) {
                if (existing.build != build.build) continue;
                if (build.timestamp >= existing.timestamp) existing = build;
                replaced = true;
                break;
            }
            if (!replaced) builds->append(build);
        }
    }
    if (builds->isEmpty()) return false;
    std::stable_sort(builds->begin(), builds->end(), [](const LiteBuild &left,
                                                        const LiteBuild &right) {
        if (left.stable != right.stable) return left.stable;
        return left.timestamp > right.timestamp;
    });
    return true;
}

ParsedVersion parseVersionEntry(const QJsonObject &versions, const QString &gameVersion)
{
    ParsedVersion parsed;
    if (!versions.contains(gameVersion)) {
        parsed.error = i18n::text("loaders.liteloader.catalog.no_release_for_version")
                           .arg(gameVersion);
        return parsed;
    }
    const auto entry = versions.value(gameVersion).toObject();
    if (!parseBuilds(entry, gameVersion, &parsed.builds, &parsed.error)
        || parsed.builds.isEmpty()) {
        parsed.error = i18n::text("loaders.liteloader.catalog.invalid_build_entry")
                           .arg(gameVersion);
        return parsed;
    }
    for (const auto &build : parsed.builds) {
        if (build.stable) {
            parsed.recommended = build.build;
            break;
        }
    }
    if (parsed.recommended.isEmpty()) parsed.recommended = parsed.builds.first().build;
    return parsed;
}

bool parseManifest(const QByteArray &body, QJsonObject *versions, QString *error)
{
    const auto document = QJsonDocument::fromJson(body);
    if (!document.isObject()
        || !document.object().value(QStringLiteral("versions")).isObject()) {
        *error = i18n::text("loaders.liteloader.catalog.invalid_manifest_json");
        return false;
    }
    *versions = document.object().value(QStringLiteral("versions")).toObject();
    return true;
}

LoaderCatalog catalogFromParsed(const QString &gameVersion, const ParsedVersion &parsed,
                                const ManifestFetch &manifest)
{
    LoaderCatalog catalog;
    catalog.kind = LoaderKind::LiteLoader;
    catalog.gameVersion = gameVersion;
    catalog.familyName = loaderKindName(LoaderKind::LiteLoader);
    catalog.fromCache = manifest.fromCache;
    catalog.notes = manifest.notes;
    if (!parsed.error.isEmpty()) {
        catalog.error = parsed.error;
        return catalog;
    }
    catalog.loaded = true;
    bool hasStable = false;
    for (const auto &build : parsed.builds) {
        LoaderCatalogEntry entry;
        entry.build = build.build;
        entry.stable = build.stable;
        entry.requiredJavaMajor = liteLoaderJavaMajor;
        entry.recommended = build.stable && build.build == parsed.recommended;
        hasStable = hasStable || build.stable;
        catalog.entries.append(entry);
    }
    if (hasStable)
        catalog.notes << i18n::text("loaders.liteloader.catalog.note_release_and_snapshot");
    else
        catalog.notes << i18n::text("loaders.liteloader.catalog.note_snapshot_only")
                             .arg(gameVersion);
    catalog.notes << i18n::text("loaders.liteloader.catalog.note_latest_build_only");
    return catalog;
}

LoaderCatalog catalogForVersion(const QString &gameVersion, const CatalogFetch &fetch,
                                const CatalogCache &cache)
{
    LoaderCatalog catalog;
    catalog.kind = LoaderKind::LiteLoader;
    catalog.gameVersion = gameVersion;
    catalog.familyName = loaderKindName(LoaderKind::LiteLoader);
    if (gameVersion.trimmed().isEmpty()) {
        catalog.error = i18n::text("loaders.liteloader.catalog.missing_game_version");
        return catalog;
    }
    const auto manifest = fetchManifest(fetch, cache);
    if (!manifest.ok) {
        catalog.error = manifest.error;
        return catalog;
    }
    QJsonObject versions;
    QString parseError;
    if (!parseManifest(manifest.body, &versions, &parseError)) {
        catalog.error = parseError;
        return catalog;
    }
    const auto parsed = parseVersionEntry(versions, gameVersion);
    return catalogFromParsed(gameVersion, parsed, manifest);
}

// 依赖库的官方地址：launchwrapper、jopt-simple 等来自 Minecraft 官方库；asm-all 来自
// Maven Central（5.2 不在 Minecraft 官方库）；清单显式声明的地址只接受已知的官方仓库，
// 并把 http 升级为 https，避免降级传输。
bool libraryOfficialUrl(const LiteLibrary &library, QUrl *url, QString *path, QString *error)
{
    const auto parts = library.name.split(':');
    if (parts.size() < 3 || parts.size() > 4) {
        *error = i18n::text("loaders.liteloader.build.invalid_library_coordinate").arg(library.name);
        return false;
    }
    QString base;
    const auto group = parts.at(0);
    const auto artifact = parts.at(1);
    if (group == QStringLiteral("org.ow2.asm") && artifact == QStringLiteral("asm-all")) {
        base = QStringLiteral("https://repo.maven.apache.org/maven2/");
    } else if (!library.declaredUrl.isEmpty()) {
        const QUrl declared(library.declaredUrl);
        const auto host = declared.host().toLower();
        if (declared.scheme() != QStringLiteral("http")
            && declared.scheme() != QStringLiteral("https")) {
            *error = i18n::text("loaders.liteloader.build.unsupported_library_url_scheme")
                         .arg(library.name, library.declaredUrl);
            return false;
        }
        const bool allowed = host == QStringLiteral("libraries.minecraft.net")
            || host == QStringLiteral("repo.maven.apache.org")
            || host == QStringLiteral("repo.liteloader.com")
            || host == QStringLiteral("dl.liteloader.com");
        if (!allowed) {
            *error = i18n::text("loaders.liteloader.build.untrusted_library_repository")
                         .arg(library.name, library.declaredUrl);
            return false;
        }
        base = QStringLiteral("https://") + host + declared.path();
        if (!base.endsWith('/')) base += '/';
    } else {
        base = QStringLiteral("https://libraries.minecraft.net/");
    }
    if (!loaderMavenArtifact(library.name, base, path, url)) {
        *error = i18n::text("loaders.liteloader.build.invalid_library_coordinate").arg(library.name);
        return false;
    }
    return true;
}

// 取依赖库的 .sha1：先请求官方仓库，失败时回落到 BMCLAPI 镜像的同一路径。
// 两个来源都取不到或内容无效时返回 false，不把未校验的库放进游戏。
bool fetchSidecarSha1(const QUrl &official, const CatalogFetch &fetch, QString *sha1,
                      QString *error)
{
    QStringList failures;
    QVector<QUrl> candidates{official};
    const auto mirror = sourceUrl(official, DownloadSource::BmclApi);
    if (mirror.isValid() && mirror != official) candidates.append(mirror);
    for (const auto &base : candidates) {
        QUrl sidecar = base;
        sidecar.setPath(base.path(QUrl::FullyEncoded) + QStringLiteral(".sha1"));
        QByteArray body;
        QString failure;
        if (!fetchBody(sidecar, fetch, &body, &failure)) {
            failures << i18n::text("forge.common.source_failure").arg(sidecar.toString(), failure);
            continue;
        }
        if (!validHex(body, 40, sha1)) {
            failures << i18n::text("loaders.liteloader.build.invalid_sha1_sidecar").arg(sidecar.toString());
            continue;
        }
        return true;
    }
    *error = failures.join(i18n::text("forge.common.semicolon_separator"));
    return false;
}

bool buildFor(const ParsedVersion &parsed, const QString &buildId, LiteBuild *build,
              QString *error)
{
    for (const auto &candidate : parsed.builds) {
        if (candidate.build == buildId) {
            *build = candidate;
            return true;
        }
    }
    QStringList available;
    for (const auto &candidate : parsed.builds) available << candidate.build;
    *error = i18n::text("loaders.liteloader.build.unknown_build")
                 .arg(buildId, available.join(i18n::text("forge.common.list_separator")));
    return false;
}

// 版本坐标目录下应安装的文件：发布版取清单里的 file（如 liteloader-1.7.10_04.jar），
// 保证与库坐标 com.mumfrey:liteloader:<version> 推导出的路径一致。
QString installedJarRelativePath(const LiteBuild &build)
{
    return QStringLiteral("libraries/com/mumfrey/liteloader/") + build.version + '/'
        + build.file;
}

// 下载地址：镜像只保存每个游戏版本的最新构建，其目录是
// <游戏版本>（稳定版）或 <游戏版本>-SNAPSHOT（只有快照的版本），文件名取 latest 别名；
// 其他历史构建使用发布方的版本坐标路径，当前两个来源都不可用，下载会报告缺项。
QUrl artifactUrl(const QString &gameVersion, const LiteBuild &build, bool mirrorAvailable)
{
    if (mirrorAvailable) {
        const auto folder = build.stable ? gameVersion : build.version;
        return QUrl(publisherArtifactRoot + QStringLiteral("com/mumfrey/liteloader/") + folder
                    + QStringLiteral("/liteloader-") + folder + QStringLiteral(".jar"));
    }
    return QUrl(publisherArtifactRoot + QStringLiteral("com/mumfrey/liteloader/") + build.version
                + '/' + build.file);
}

QString isoTime(qint64 timestamp)
{
    return QDateTime::fromSecsSinceEpoch(timestamp, Qt::UTC).toString(Qt::ISODate);
}

} // namespace

LoaderCatalog liteloaderCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                                const CatalogCache &cache)
{
    return catalogForVersion(gameVersion, fetch, cache);
}

bool resolveLiteloaderBuild(const LoaderSelection &selection, const CatalogVersion &baseVersion,
                            const CatalogFetch &fetch, const CatalogCache &cache,
                            const QString &gameRoot, const QString &reuseRoot, InstallPlan *plan,
                            LoaderBuild *build, QString *error)
{
    auto fail = [build, error](const QString &message) {
        if (build) {
            build->error = message;
            build->kind = LoaderKind::None;
        }
        if (error) *error = message;
        return false;
    };
    if (selection.kind != LoaderKind::LiteLoader)
        return fail(i18n::text("loaders.liteloader.build.no_loader_selected"));
    if (baseVersion.id.isEmpty() || !mcmeta::safeRelative(baseVersion.id)
        || baseVersion.id.contains('/'))
        return fail(i18n::text("loaders.common.unsafe_version_path").arg(baseVersion.id));
    if (gameRoot.isEmpty()) return fail(i18n::text("loaders.common.no_game_root"));

    const auto manifest = fetchManifest(fetch, cache);
    if (!manifest.ok) return fail(manifest.error);
    QJsonObject versions;
    QString parseError;
    if (!parseManifest(manifest.body, &versions, &parseError)) return fail(parseError);
    const auto parsed = parseVersionEntry(versions, baseVersion.id);
    if (!parsed.error.isEmpty()) return fail(parsed.error);

    LiteBuild chosen;
    if (selection.build.isEmpty()) {
        if (!buildFor(parsed, parsed.recommended, &chosen, &parseError)) return fail(parseError);
    } else if (!buildFor(parsed, selection.build, &chosen, &parseError)) {
        return fail(parseError);
    }

    // 元数据自洽性：tweak 类、MD5、文件路径与 launchwrapper 依赖都来自发布方清单。
    if (!chosen.md5.isEmpty() && !isHex(chosen.md5, 32))
        return fail(i18n::text("loaders.liteloader.build.invalid_md5").arg(chosen.build));
    if (chosen.tweakClass.isEmpty() || chosen.file.isEmpty() || chosen.version.isEmpty())
        return fail(i18n::text("loaders.liteloader.build.incomplete_release_info").arg(chosen.build));
    bool hasLaunchwrapper = false;
    for (const auto &library : chosen.libraries) {
        if (library.name.startsWith(QStringLiteral("net.minecraft:launchwrapper:")))
            hasLaunchwrapper = true;
    }
    if (!hasLaunchwrapper) {
        return fail(i18n::text("loaders.liteloader.build.missing_launchwrapper_dependency")
                        .arg(chosen.build));
    }

    // 原版版本描述：LiteLoader 需要旧格式 minecraftArguments，并在此基础上追加 tweak 类。
    // 先读缓存（预览与安装流程已写入），没有时再取数并校验清单声明的 SHA1。
    const auto cacheFile = cache.directory.isEmpty() ? QString() : cache.versionFile(baseVersion);
    QByteArray baseBody;
    bool baseCached = !cacheFile.isEmpty() && readBody(cacheFile, &baseBody);
    if (!baseCached) {
        QString baseError;
        if (!fetchBody(baseVersion.url, fetch, &baseBody, &baseError)) {
            return fail(i18n::text("loaders.liteloader.build.minecraft_description_read_failed")
                            .arg(baseVersion.id, baseError));
        }
        if (!baseVersion.sha1.isEmpty()) {
            const auto actual = QString::fromLatin1(
                QCryptographicHash::hash(baseBody, QCryptographicHash::Sha1).toHex());
            if (actual.compare(baseVersion.sha1, Qt::CaseInsensitive) != 0)
                return fail(i18n::text("loaders.liteloader.build.minecraft_description_sha1_mismatch")
                                .arg(baseVersion.id));
        }
        if (!cacheFile.isEmpty() && !writeBody(cacheFile, baseBody))
            return fail(i18n::text("loaders.liteloader.build.minecraft_description_cache_write_failed").arg(baseVersion.id));
    }
    const auto baseDocument = QJsonDocument::fromJson(baseBody);
    if (!baseDocument.isObject())
        return fail(i18n::text("loaders.liteloader.build.invalid_minecraft_description").arg(baseVersion.id));
    const auto baseData = baseDocument.object();
    if (baseData.value(QStringLiteral("id")).toString() != baseVersion.id)
        return fail(i18n::text("loaders.liteloader.build.minecraft_description_id_mismatch").arg(baseVersion.id));
    if (!legacy::usesLegacyArguments(baseData)) {
        return fail(i18n::text("loaders.liteloader.build.legacy_arguments_required")
                        .arg(baseVersion.id));
    }
    const auto baseArguments = baseData.value(QStringLiteral("minecraftArguments")).toString();
    if (baseArguments.contains(QStringLiteral("--tweakClass"))) {
        return fail(i18n::text("loaders.liteloader.build.tweak_class_conflict")
                        .arg(baseVersion.id));
    }
    if (!baseData.value(QStringLiteral("libraries")).isArray()
        || baseData.value(QStringLiteral("libraries")).toArray().isEmpty())
        return fail(i18n::text("loaders.liteloader.build.minecraft_description_missing_libraries").arg(baseVersion.id));

    // 分层配置：与原版共享资源与依赖，主类换成 launchwrapper，启动参数追加 tweak 类。
    const auto fullId = QStringLiteral("liteloader-") + chosen.version;
    if (!mcmeta::safeRelative(fullId) || fullId.contains('/'))
        return fail(i18n::text("loaders.liteloader.build.invalid_version_id").arg(fullId));
    const auto tweakClass = chosen.tweakClass;
    QJsonArray layerLibraries;
    for (const auto &library : chosen.libraries) {
        // 层描述只记录坐标；依赖库的实际下载地址由本模块统一解析为 https 官方仓库，
        // 不把发布方清单里的 http 地址带进生成的文件。
        layerLibraries.append(QJsonObject{{QStringLiteral("name"), library.name}});
    }
    layerLibraries.append(QJsonObject{
        {QStringLiteral("name"), QStringLiteral("com.mumfrey:liteloader:") + chosen.version},
        {QStringLiteral("url"), publisherArtifactRoot}});

    QJsonObject layer;
    layer.insert(QStringLiteral("id"), fullId);
    layer.insert(QStringLiteral("inheritsFrom"), baseVersion.id);
    layer.insert(QStringLiteral("time"), isoTime(chosen.timestamp));
    layer.insert(QStringLiteral("releaseTime"), isoTime(chosen.timestamp));
    layer.insert(QStringLiteral("type"),
                 chosen.stable ? QStringLiteral("release") : QStringLiteral("snapshot"));
    layer.insert(QStringLiteral("mainClass"), QStringLiteral("net.minecraft.launchwrapper.Launch"));
    layer.insert(QStringLiteral("minecraftArguments"),
                 baseArguments.trimmed() + QStringLiteral(" --tweakClass ") + tweakClass);
    layer.insert(QStringLiteral("libraries"), layerLibraries);

    LoaderBuild result;
    result.kind = LoaderKind::LiteLoader;
    result.gameVersion = baseVersion.id;
    result.build = chosen.build;
    result.fullId = fullId;
    result.versionDirectory = QDir(gameRoot).filePath(QStringLiteral("versions/") + fullId);
    result.requiredJavaMajor = liteLoaderJavaMajor;
    result.layer = layer;
    result.layerBody = QJsonDocument(layer).toJson(QJsonDocument::Indented);
    result.notes << manifest.notes;
    result.notes << i18n::text("loaders.liteloader.build.resolved_note")
                        .arg(chosen.build, chosen.stable ? i18n::text("loaders.liteloader.build.channel_stable")
                                                         : i18n::text("loaders.liteloader.build.channel_snapshot"),
                             fullId);
    result.notes << i18n::text("loaders.liteloader.build.launchwrapper_note")
                        .arg(tweakClass)
                        .arg(liteLoaderJavaMajor);
    result.notes << i18n::text("loaders.liteloader.build.official_host_unavailable_note");
    const bool mirrorAvailable = chosen.build == parsed.recommended;
    if (!mirrorAvailable) {
        result.notes << i18n::text("loaders.liteloader.build.not_latest_build_note")
                             .arg(chosen.build, parsed.recommended);
    }
    result.notes << i18n::text("loaders.liteloader.build.mods_not_bundled_note");

    QSet<QString> seen;
    auto appendItem = [&](DownloadItem item) {
        if (item.relativePath.isEmpty() || !mcmeta::safeRelative(item.relativePath)
            || seen.contains(item.relativePath))
            return;
        seen.insert(item.relativePath);
        if (plan) addPlanFile(plan, item, alreadyPresent(gameRoot, reuseRoot, item));
        result.files.append(item);
    };

    // 依赖库：坐标、官方地址与 .sha1 均须从发布方清单与官方仓库核对。
    for (const auto &library : chosen.libraries) {
        QUrl url;
        QString path;
        QString libraryError;
        if (!libraryOfficialUrl(library, &url, &path, &libraryError))
            return fail(libraryError);
        QString sha1;
        QString sidecarError;
        if (!fetchSidecarSha1(url, fetch, &sha1, &sidecarError)) {
            return fail(i18n::text("loaders.liteloader.build.library_sha1_fetch_failed")
                            .arg(library.name, sidecarError));
        }
        DownloadItem item;
        item.relativePath = QStringLiteral("libraries/") + path;
        item.label = library.name;
        item.category = i18n::source("loaders.category.liteloader_libraries");
        item.url = url;
        item.sha1 = sha1;
        item.size = -1;
        appendItem(item);
    }

    // 加载器 jar：发布方清单只给 MD5，下载引擎按 MD5 校验并允许按文件换源。
    DownloadItem jarItem;
    jarItem.relativePath = installedJarRelativePath(chosen);
    jarItem.label = chosen.file;
    jarItem.category = i18n::source("loaders.category.liteloader_loader");
    jarItem.url = artifactUrl(baseVersion.id, chosen, mirrorAvailable);
    jarItem.md5 = chosen.md5;
    jarItem.size = -1;
    if (chosen.md5.isEmpty())
        return fail(i18n::text("loaders.liteloader.build.missing_md5").arg(chosen.build));
    appendItem(jarItem);

    // 层描述由启动器本地写入，不计入下载来源。
    if (plan) {
        DownloadItem layerItem;
        layerItem.relativePath = QStringLiteral("versions/") + fullId + '/' + fullId
            + QStringLiteral(".json");
        layerItem.sha1 = QString::fromLatin1(
            QCryptographicHash::hash(result.layerBody, QCryptographicHash::Sha1).toHex());
        layerItem.size = result.layerBody.size();
        layerItem.category = i18n::source("loaders.category.loader_description");
        layerItem.label = fullId + QStringLiteral(".json");
        addPlanFile(plan, layerItem, alreadyPresent(gameRoot, reuseRoot, layerItem));
        // 模组前置库与加载器分开：LiteLoader 加载器不附带模组，也没有需要自动补齐的前置库。
        result.notes << i18n::text("loaders.liteloader.build.no_prerequisite_libraries_note");
        plan->notes << result.notes;
    }

    if (build) *build = result;
    if (error) error->clear();
    return true;
}
