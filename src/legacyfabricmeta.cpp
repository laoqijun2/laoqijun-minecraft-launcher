#include "loader.h"

#include "i18n.h"
#include "install.h"
#include "legacy.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

// Legacy Fabric 的分层安装适配器：只读取 Legacy Fabric 官方 Meta
// （https://meta.legacyfabric.net）的发行版列表、构建信息与安装配置（profile/json），
// 把它们换成与 Fabric/Quilt 相同的 LoaderBuild/InstallPlan 结构，再交给共享的安装与
// 启动路径。加载器工件沿用 net.fabricmc:fabric-loader（Legacy Fabric 官方发布如此），
// 但映射必须是 net.legacyfabric:intermediary；任何取数失败或映射不符都明确失败，
// 不会回落到现代 Fabric Meta，也不会把现代 Fabric 的配置当成 Legacy Fabric。
namespace {

constexpr qint64 kMaxBodyBytes = 64LL * 1024 * 1024;
const QString legacyFabricMetaHost = QStringLiteral("meta.legacyfabric.net");
const QString legacyFabricLoaderPrefix = QStringLiteral("net.fabricmc:fabric-loader:");
const QString legacyIntermediaryPrefix = QStringLiteral("net.legacyfabric:intermediary:");

QString cacheKey(const QString &value)
{
    return QString::fromLatin1(
        QCryptographicHash::hash(value.toUtf8(), QCryptographicHash::Sha1).toHex());
}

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

bool fetchJson(const QUrl &url, const CatalogFetch &fetch, QByteArray *body, QString *error)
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

QUrl metaUrl(const QString &gameVersion, const QString &build, const QString &suffix)
{
    QUrl url;
    url.setScheme(QStringLiteral("https"));
    url.setHost(legacyFabricMetaHost);
    auto path = QStringLiteral("/v2/versions/loader/") + gameVersion;
    if (!build.isEmpty()) path += '/' + build;
    url.setPath(path + suffix);
    return url;
}

bool hashText(const QByteArray &body, QString *hash)
{
    static const QRegularExpression valid(QStringLiteral("^[a-f0-9]{40}$"));
    const auto text = QString::fromLatin1(body).trimmed().toLower();
    if (!valid.match(text).hasMatch()) return false;
    *hash = text;
    return true;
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
    if (fileMatches(QDir(gameRoot).filePath(item.relativePath), item.sha1, item.size))
        return true;
    return !reuseRoot.isEmpty()
        && fileMatches(QDir(reuseRoot).filePath(item.relativePath), item.sha1, item.size);
}

// Legacy Fabric 的 profile 只应引用 Legacy Fabric 与 Fabric 的官方 Maven：
// 加载器工件与混入依赖来自 maven.fabricmc.net，Legacy 映射与 LWJGL 2 兼容库来自
// maven.legacyfabric.net（该域名由官方 302 跳转到 repo.legacyfabric.net）。
// 不跟随其他来源，也不改写为 BMCLAPI。
bool allowedLegacyMaven(const QUrl &url)
{
    if (!url.isValid() || url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0)
        return false;
    if (!url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()) return false;
    const auto host = url.host().toLower();
    return host == QStringLiteral("maven.fabricmc.net")
        || host == QStringLiteral("maven.legacyfabric.net");
}

// Legacy Fabric Meta 对未支持的游戏版本返回 HTTP 400 + 空数组 []（2026-12-22
// 实测 1.20.1），旧接口/缓存可能表现为 404；两种都按「没有适用发行版」说明。
bool isUnsupportedResponse(const QString &error)
{
    return error.contains(QStringLiteral("404")) || error.contains(QStringLiteral("400"))
        || error.contains(QStringLiteral("Not Found"), Qt::CaseInsensitive);
}

// 从构建信息的 launcherMeta.libraries 里收集内联的 SHA1 与大小：Legacy Fabric 的
// profile 只对混入/ASM 依赖带校验值，其余（fabric-loader、intermediary、LWJGL 2）
// 需要向对应官方 Maven 的 .sha1 文件取得。
void collectLauncherMeta(const QJsonObject &single, QHash<QString, QString> *sha1,
                         QHash<QString, qint64> *size)
{
    const auto libraries =
        single.value(QStringLiteral("launcherMeta")).toObject()
            .value(QStringLiteral("libraries")).toObject();
    for (const auto &group : {QStringLiteral("client"), QStringLiteral("common"),
                              QStringLiteral("server"), QStringLiteral("development")}) {
        for (const auto &entry : libraries.value(group).toArray()) {
            const auto object = entry.toObject();
            const auto name = object.value(QStringLiteral("name")).toString();
            if (name.isEmpty()) continue;
            QString parsed;
            if (hashText(object.value(QStringLiteral("sha1")).toString().toLatin1(), &parsed))
                sha1->insert(name, parsed);
            if (object.contains(QStringLiteral("size")))
                size->insert(name, object.value(QStringLiteral("size")).toInteger(-1));
        }
    }
}

class LegacyFabricPlan {
public:
    LegacyFabricPlan(const LoaderSelection &selection, const CatalogVersion &baseVersion,
                     const CatalogFetch &fetch, const CatalogCache &cache,
                     const QString &gameRoot, const QString &reuseRoot, InstallPlan *plan,
                     LoaderBuild *build)
        : selection(selection)
        , baseVersion(baseVersion)
        , fetch(fetch)
        , cache(cache)
        , gameRoot(gameRoot)
        , reuseRoot(reuseRoot)
        , plan(plan)
        , build(build)
    {
    }

    bool run(QString *error);

private:
    bool fail(const QString &message)
    {
        if (build) {
            build->error = message;
            build->kind = LoaderKind::None;
        }
        error = message;
        if (errorOut) *errorOut = message;
        return false;
    }

    bool chooseBuild();
    bool readBuildInfo(QJsonObject *single);
    bool readProfile(QJsonObject *profile);
    bool collectLibraries(const QJsonObject &single, const QJsonObject &profile,
                          const QJsonObject &launcherMeta);

    LoaderSelection selection;
    CatalogVersion baseVersion;
    CatalogFetch fetch;
    CatalogCache cache;
    QString gameRoot;
    QString reuseRoot;
    InstallPlan *plan = nullptr;
    LoaderBuild *build = nullptr;
    QString error;
    QString *errorOut = nullptr;
    QString buildVersion;
    LoaderBuild result;
    QByteArray layerBody;
};

bool LegacyFabricPlan::chooseBuild()
{
    buildVersion = selection.build;
    if (buildVersion.isEmpty()) {
        const auto catalog = legacyFabricLoaderCatalog(baseVersion.id, fetch, cache);
        if (!catalog.loaded) return fail(catalog.error);
        const auto *recommended = catalog.latestStable();
        if (!recommended) {
            return fail(catalog.error.isEmpty()
                            ? i18n::text("loaders.legacy_fabric.build.no_stable_release")
                                  .arg(baseVersion.id)
                            : catalog.error);
        }
        buildVersion = recommended->build;
    }
    if (!mcmeta::safeRelative(buildVersion) || buildVersion.contains('/'))
        return fail(i18n::text("loaders.legacy_fabric.build.invalid_build_id").arg(buildVersion));
    result.kind = LoaderKind::LegacyFabric;
    result.gameVersion = baseVersion.id;
    result.build = buildVersion;
    result.notes << i18n::text("loaders.legacy_fabric.build.resolved_from_official")
                        .arg(buildVersion);
    return true;
}

bool LegacyFabricPlan::readBuildInfo(QJsonObject *single)
{
    const auto path = cache.directory.isEmpty()
        ? QString()
        : cache.directory + QStringLiteral("/legacyfabric/builds-")
            + cacheKey(baseVersion.id + ':' + buildVersion) + QStringLiteral(".json");
    QByteArray body;
    QString fetchError;
    if (!fetchJson(metaUrl(baseVersion.id, buildVersion, {}), fetch, &body, &fetchError)) {
        if (!path.isEmpty() && readBody(path, &body)) {
            result.notes << i18n::text("loaders.legacy_fabric.build.using_cached_build_info");
        } else {
            return fail(i18n::text("loaders.legacy_fabric.build.build_info_fetch_failed")
                            .arg(buildVersion, fetchError));
        }
    } else if (!path.isEmpty() && !writeBody(path, body)) {
        result.notes << i18n::text("loaders.legacy_fabric.build.build_info_cache_write_failed");
    }
    const auto document = QJsonDocument::fromJson(body);
    if (!document.isObject())
        return fail(i18n::text("loaders.legacy_fabric.build.invalid_build_info")
                        .arg(buildVersion));
    *single = document.object();
    const auto loader = single->value(QStringLiteral("loader")).toObject();
    if (loader.value(QStringLiteral("version")).toString() != buildVersion)
        return fail(i18n::text("loaders.legacy_fabric.build.build_info_mismatch")
                        .arg(buildVersion));
    const auto loaderMaven = loader.value(QStringLiteral("maven")).toString();
    if (loaderMaven != legacyFabricLoaderPrefix + buildVersion) {
        return fail(i18n::text("loaders.legacy_fabric.build.unexpected_loader_artifact")
                        .arg(buildVersion, legacyFabricLoaderPrefix + buildVersion,
                             loaderMaven.isEmpty() ? i18n::text("loaders.common.empty_value") : loaderMaven));
    }
    // 映射必须是 Legacy Fabric 的 intermediary；出现现代 Fabric 的映射即拒绝。
    const auto intermediary = single->value(QStringLiteral("intermediary")).toObject();
    const auto intermediaryMaven = intermediary.value(QStringLiteral("maven")).toString();
    if (intermediaryMaven.startsWith(QStringLiteral("net.fabricmc:intermediary:"))) {
        return fail(i18n::text("loaders.legacy_fabric.build.modern_fabric_mapping_rejected")
                        .arg(buildVersion, intermediaryMaven));
    }
    if (intermediaryMaven != legacyIntermediaryPrefix + baseVersion.id) {
        return fail(i18n::text("loaders.legacy_fabric.build.missing_legacy_mapping")
                        .arg(buildVersion, baseVersion.id,
                             intermediaryMaven.isEmpty() ? i18n::text("loaders.common.empty_value") : intermediaryMaven));
    }
    result.requiredJavaMajor =
        single->value(QStringLiteral("launcherMeta")).toObject()
            .value(QStringLiteral("min_java_version")).toInt();
    return true;
}

bool LegacyFabricPlan::readProfile(QJsonObject *profile)
{
    const auto path = cache.directory.isEmpty()
        ? QString()
        : cache.directory + QStringLiteral("/legacyfabric/profiles-")
            + cacheKey(baseVersion.id + ':' + buildVersion) + QStringLiteral(".json");
    QByteArray body;
    QString fetchError;
    if (!fetchJson(metaUrl(baseVersion.id, buildVersion, QStringLiteral("/profile/json")), fetch,
                   &body, &fetchError)) {
        if (!path.isEmpty() && readBody(path, &body)) {
            result.notes << i18n::text("loaders.legacy_fabric.build.using_cached_profile");
        } else {
            return fail(i18n::text("loaders.legacy_fabric.build.profile_fetch_failed")
                            .arg(buildVersion, fetchError));
        }
    } else if (!path.isEmpty() && !writeBody(path, body)) {
        result.notes << i18n::text("loaders.legacy_fabric.build.profile_cache_write_failed");
    }
    const auto document = QJsonDocument::fromJson(body);
    if (!document.isObject())
        return fail(i18n::text("loaders.legacy_fabric.build.invalid_profile")
                        .arg(buildVersion));
    *profile = document.object();
    return true;
}

bool LegacyFabricPlan::collectLibraries(const QJsonObject &single, const QJsonObject &profile,
                                        const QJsonObject &launcherMeta)
{
    const auto fullId = profile.value(QStringLiteral("id")).toString();
    if (fullId.isEmpty() || !mcmeta::safeRelative(fullId) || fullId.contains('/'))
        return fail(i18n::text("loaders.legacy_fabric.build.invalid_profile_version_id").arg(fullId));
    const auto inherits = profile.value(QStringLiteral("inheritsFrom")).toString();
    if (inherits != baseVersion.id) {
        return fail(i18n::text("loaders.legacy_fabric.build.minecraft_version_mismatch")
                        .arg(buildVersion,
                             inherits.isEmpty() ? i18n::text("loaders.common.unknown") : inherits,
                             baseVersion.id));
    }
    const auto mainClass = profile.value(QStringLiteral("mainClass")).toString();
    if (mainClass.isEmpty())
        return fail(i18n::text("loaders.legacy_fabric.build.profile_missing_main_class").arg(buildVersion));
    const auto declaredMain =
        launcherMeta.value(QStringLiteral("mainClass")).toObject().value(QStringLiteral("client"))
            .toString();
    if (!declaredMain.isEmpty() && mainClass != declaredMain) {
        return fail(i18n::text("loaders.legacy_fabric.build.profile_main_class_mismatch")
                        .arg(buildVersion, mainClass, declaredMain));
    }
    if (!profile.value(QStringLiteral("libraries")).isArray())
        return fail(i18n::text("loaders.legacy_fabric.build.profile_missing_libraries").arg(buildVersion));

    result.fullId = fullId;
    result.versionDirectory = QDir(gameRoot).filePath(QStringLiteral("versions/") + fullId);
    result.layer = profile;
    layerBody = QJsonDocument(profile).toJson(QJsonDocument::Indented);
    result.layerBody = layerBody;

    QHash<QString, QString> metadataSha1;
    QHash<QString, qint64> metadataSize;
    collectLauncherMeta(single, &metadataSha1, &metadataSize);

    // 目标平台与游戏运行架构决定加载器层里 natives 映射选哪个 classifier。
    const auto targetPlatform = mcmeta::platformName();
    const auto targetArch = plan && !plan->gameArchitecture.isEmpty()
        ? plan->gameArchitecture
        : mcmeta::nativeArchitecture();

    const auto expectedLoader = legacyFabricLoaderPrefix + buildVersion;
    const auto expectedIntermediary = legacyIntermediaryPrefix + baseVersion.id;
    bool hasLoader = false;
    bool hasIntermediary = false;
    QSet<QString> seen;
    for (const auto &entry : profile.value(QStringLiteral("libraries")).toArray()) {
        const auto library = entry.toObject();
        const auto name = library.value(QStringLiteral("name")).toString();
        if (name.startsWith(QStringLiteral("net.fabricmc:intermediary:"))) {
            return fail(i18n::text("loaders.legacy_fabric.build.modern_fabric_dependency_rejected")
                            .arg(name));
        }
        if (name == expectedLoader) hasLoader = true;
        if (name == expectedIntermediary) hasIntermediary = true;

        const auto baseText = library.value(QStringLiteral("url")).toString();
        const QUrl baseUrl(baseText);
        if (!allowedLegacyMaven(baseUrl)) {
            return fail(i18n::text("loaders.legacy_fabric.build.library_source_not_allowed")
                            .arg(name, baseText.isEmpty() ? i18n::text("loaders.common.missing_address")
                                                          : baseText));
        }
        // 加载器层条目可能只声明 natives 映射（LWJGL 2 兼容库）：没有 downloads，
        // 按目标平台的 classifier 推导仓库文件；其他条目按 Maven 坐标取主工件。
        QString artifactName = name;
        if (library.contains(QStringLiteral("natives"))) {
            const auto classifier =
                legacy::nativeClassifier(library, targetPlatform, targetArch);
            if (classifier.isEmpty()) {
                return fail(i18n::text("loaders.legacy_fabric.build.no_native_library_for_platform")
                                .arg(name, targetPlatform, targetArch));
            }
            artifactName += ':' + classifier;
        }
        QString path;
        QUrl url;
        if (!loaderMavenArtifact(artifactName, baseText, &path, &url))
            return fail(i18n::text("loaders.legacy_fabric.build.invalid_library_coordinate").arg(name));
        if (seen.contains(path)) continue;
        seen.insert(path);

        DownloadItem item;
        item.relativePath = QStringLiteral("libraries/") + path;
        item.label = artifactName == name ? name : name + QLatin1Char(':')
                + artifactName.section(':', -1);
        item.category = name.startsWith(legacyFabricLoaderPrefix)
            ? i18n::source("loaders.category.legacy_fabric_loader")
            : i18n::source("loaders.category.legacy_fabric_libraries");
        item.url = url;
        item.sha1 = library.value(QStringLiteral("sha1")).toString().trimmed().toLower();
        item.size = library.value(QStringLiteral("size")).toInteger(-1);
        if (item.sha1.isEmpty()) item.sha1 = metadataSha1.value(name);
        if (item.size < 0) item.size = metadataSize.value(name, -1);
        if (item.sha1.isEmpty()) {
            // 加载器、Legacy 映射与 LWJGL 2 兼容库在 profile 里不内联校验值；官方
            // Maven 提供对应的 .sha1 文件，安装前必须取得它，避免把未校验内容放进游戏。
            QByteArray hashBody;
            QString hashError;
            if (!fetchJson(QUrl(item.url.toString() + QStringLiteral(".sha1")), fetch, &hashBody,
                           &hashError)) {
                return fail(i18n::text("loaders.legacy_fabric.build.library_sha1_fetch_failed")
                                .arg(item.label, hashError));
            }
            if (!hashText(hashBody, &item.sha1))
                return fail(i18n::text("loaders.legacy_fabric.build.invalid_library_sha1")
                                .arg(item.label));
        }
        result.files.append(item);
        if (plan) addPlanFile(plan, item, alreadyPresent(gameRoot, reuseRoot, item));
    }
    if (result.files.isEmpty())
        return fail(i18n::text("loaders.legacy_fabric.build.profile_without_libraries").arg(buildVersion));
    if (!hasLoader) {
        return fail(i18n::text("loaders.legacy_fabric.build.profile_missing_loader_dependency")
                        .arg(buildVersion, expectedLoader));
    }
    if (!hasIntermediary) {
        return fail(i18n::text("loaders.legacy_fabric.build.profile_missing_mapping_dependency")
                        .arg(buildVersion, expectedIntermediary));
    }

    // 层描述由启动器写入，不从网络下载；单独列为清单项，便于确认与复用。
    if (plan) {
        DownloadItem layerItem;
        layerItem.relativePath =
            QStringLiteral("versions/") + fullId + '/' + fullId + QStringLiteral(".json");
        layerItem.sha1 = QString::fromLatin1(
            QCryptographicHash::hash(layerBody, QCryptographicHash::Sha1).toHex());
        layerItem.size = layerBody.size();
        layerItem.category = i18n::source("loaders.category.loader_description");
        layerItem.label = fullId + QStringLiteral(".json");
        addPlanFile(plan, layerItem, alreadyPresent(gameRoot, reuseRoot, layerItem));

        result.notes << i18n::text("loaders.legacy_fabric.build.note_dependencies_from_official_maven");
        result.notes << i18n::text("loaders.legacy_fabric.build.note_artifact_and_mapping")
                            .arg(buildVersion, baseVersion.id);
        result.notes << i18n::text("loaders.legacy_fabric.build.note_inherits_minecraft")
                            .arg(baseVersion.id);
        result.notes << i18n::text("loaders.legacy_fabric.build.note_api_prerequisite");
        plan->notes << result.notes;
    }
    return true;
}

bool LegacyFabricPlan::run(QString *error)
{
    errorOut = error;
    if (!chooseBuild()) return false;
    QJsonObject single;
    if (!readBuildInfo(&single)) return false;
    QJsonObject profile;
    if (!readProfile(&profile)) return false;
    if (!collectLibraries(single, profile,
                          single.value(QStringLiteral("launcherMeta")).toObject()))
        return false;
    if (build) *build = result;
    if (error) error->clear();
    return true;
}

} // namespace

LoaderCatalog legacyFabricLoaderCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                                        const CatalogCache &cache)
{
    LoaderCatalog catalog;
    catalog.kind = LoaderKind::LegacyFabric;
    catalog.gameVersion = gameVersion;
    catalog.familyName = loaderKindName(LoaderKind::LegacyFabric);
    if (gameVersion.trimmed().isEmpty()) {
        catalog.error = i18n::text("loaders.legacy_fabric.catalog.missing_game_version");
        return catalog;
    }

    const auto listUrl = metaUrl(gameVersion, {}, {});
    const auto cacheFile = cache.directory.isEmpty()
        ? QString()
        : cache.directory + QStringLiteral("/legacyfabric/loaders-") + cacheKey(gameVersion)
            + QStringLiteral(".json");
    QByteArray body;
    QString fetchError;
    bool fromCache = false;
    if (!fetchJson(listUrl, fetch, &body, &fetchError)) {
        if (!cacheFile.isEmpty() && readBody(cacheFile, &body)) {
            fromCache = true;
            catalog.notes << i18n::text("loaders.legacy_fabric.catalog.using_cached_release_list");
        } else if (isUnsupportedResponse(fetchError)) {
            // 未支持的游戏版本没有发行版：保留玩家选择并说明原因。
            catalog.error = i18n::text("loaders.legacy_fabric.catalog.no_release_for_version")
                                .arg(gameVersion);
            return catalog;
        } else {
            catalog.error = i18n::text("loaders.legacy_fabric.catalog.fetch_failed").arg(fetchError);
            return catalog;
        }
    }

    const auto document = QJsonDocument::fromJson(body);
    if (!document.isArray()) {
        catalog.error = i18n::text("loaders.legacy_fabric.catalog.invalid_response");
        return catalog;
    }
    if (!fromCache && !cacheFile.isEmpty() && !writeBody(cacheFile, body))
        catalog.notes << i18n::text("loaders.legacy_fabric.catalog.cache_write_failed");

    catalog.fromCache = fromCache;
    catalog.loaded = true;
    for (const auto &entry : document.array()) {
        const auto object = entry.toObject();
        const auto loader = object.value(QStringLiteral("loader")).toObject();
        const auto loaderVersion = loader.value(QStringLiteral("version")).toString();
        if (loaderVersion.isEmpty() || catalog.entry(loaderVersion)) continue;
        if (!mcmeta::safeRelative(loaderVersion) || loaderVersion.contains('/')) continue;
        const auto loaderMaven = loader.value(QStringLiteral("maven")).toString();
        if (!loaderMaven.isEmpty() && loaderMaven != legacyFabricLoaderPrefix + loaderVersion)
            continue;
        const auto intermediary =
            object.value(QStringLiteral("intermediary")).toObject().value(QStringLiteral("maven"))
                .toString();
        if (intermediary != legacyIntermediaryPrefix + gameVersion) continue;
        LoaderCatalogEntry parsed;
        parsed.build = loaderVersion;
        parsed.stable = loader.value(QStringLiteral("stable")).toBool();
        parsed.requiredJavaMajor =
            object.value(QStringLiteral("launcherMeta")).toObject()
                .value(QStringLiteral("min_java_version")).toInt();
        catalog.entries.append(parsed);
    }
    if (catalog.entries.isEmpty()) {
        catalog.error = i18n::text("loaders.legacy_fabric.catalog.no_usable_release")
                            .arg(gameVersion);
        return catalog;
    }
    if (auto *stable = const_cast<LoaderCatalogEntry *>(catalog.latestStable()))
        stable->recommended = true;
    else
        catalog.notes << i18n::text("loaders.legacy_fabric.catalog.no_stable_release");
    return catalog;
}

bool resolveLegacyFabricLoaderBuild(const LoaderSelection &selection,
                                    const CatalogVersion &baseVersion, const CatalogFetch &fetch,
                                    const CatalogCache &cache, const QString &gameRoot,
                                    const QString &reuseRoot, InstallPlan *plan,
                                    LoaderBuild *build, QString *error)
{
    auto failNow = [build, error](const QString &message) {
        if (build) {
            build->error = message;
            build->kind = LoaderKind::None;
        }
        if (error) *error = message;
        return false;
    };
    if (!selection.valid())
        return failNow(i18n::text("loaders.common.no_loader_selected"));
    if (selection.kind != LoaderKind::LegacyFabric)
        return failNow(i18n::text("loaders.legacy_fabric.build.wrong_loader_kind").arg(loaderKindName(selection.kind)));
    if (baseVersion.id.isEmpty() || !mcmeta::safeRelative(baseVersion.id)
        || baseVersion.id.contains('/')) {
        return failNow(i18n::text("loaders.common.unsafe_version_path").arg(baseVersion.id));
    }
    if (gameRoot.isEmpty()) return failNow(i18n::text("loaders.common.no_game_root"));
    if (!fetch) return failNow(i18n::text("loaders.common.fetch_not_configured"));

    LegacyFabricPlan runner(selection, baseVersion, fetch, cache, gameRoot, reuseRoot, plan,
                            build);
    return runner.run(error);
}
