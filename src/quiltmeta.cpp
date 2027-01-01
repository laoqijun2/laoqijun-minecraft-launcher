#include "loader.h"

#include "i18n.h"
#include "install.h"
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
#include <algorithm>

// Quilt 的分层安装适配器：只读取 Quilt 官方 Meta 的发行版列表、构建信息与
// 安装配置（profile/json），把它们换成与 Fabric 相同的 LoaderBuild/InstallPlan
// 结构，再交给共享的安装与启动路径。不另行下载或改写原版游戏文件。
namespace {

constexpr qint64 kMaxBodyBytes = 64LL * 1024 * 1024;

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
    url.setHost(QStringLiteral("meta.quiltmc.org"));
    auto path = QStringLiteral("/v3/versions/loader/") + gameVersion;
    if (!build.isEmpty()) path += '/' + build;
    url.setPath(path + suffix);
    return url;
}

// Maven 坐标 group:artifact:version[:classifier] -> 仓库相对路径。
// 与 loader.cpp 的 Fabric 适配器使用同一条推导规则；impl-20 导出共享助手后
// 改为调用 loaderMavenArtifact()。
bool mavenPath(const QString &name, QString *path)
{
    const auto parts = name.split(':');
    if (parts.size() < 3 || parts.size() > 4) return false;
    const auto group = parts.at(0);
    const auto artifact = parts.at(1);
    const auto version = parts.at(2);
    if (group.isEmpty() || artifact.isEmpty() || version.isEmpty()) return false;
    auto relative = group;
    relative.replace('.', '/');
    relative += '/' + artifact + '/' + version + '/' + artifact + '-' + version;
    if (parts.size() == 4 && !parts.at(3).isEmpty()) relative += '-' + parts.at(3);
    relative += QStringLiteral(".jar");
    if (!mcmeta::safeRelative(relative)) return false;
    *path = relative;
    return true;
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

// Quilt 的安装配置只应引用 Quilt 与 Fabric 的官方 Maven；不跟随其他来源，
// 也不改写为 BMCLAPI，避免把加载器依赖交给未声明的位置。
bool allowedQuiltMaven(const QUrl &url)
{
    if (!url.isValid() || url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0)
        return false;
    if (!url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()) return false;
    const auto host = url.host().toLower();
    return host == QStringLiteral("maven.quiltmc.org")
        || host == QStringLiteral("maven.fabricmc.net");
}

// Quilt 版本号形如 0.24.0 或 0.20.0-beta.9 / 0.18.4-pre.2；带连字符的是预发布版。
bool prerelease(const QString &version)
{
    return version.contains('-');
}

QVector<int> numericParts(const QString &text)
{
    QVector<int> parts;
    for (const auto &piece : text.split('.')) parts.append(piece.toInt());
    return parts;
}

int compareNumericParts(const QVector<int> &left, const QVector<int> &right)
{
    const int count = qMax(left.size(), right.size());
    for (int index = 0; index < count; ++index) {
        const int a = index < left.size() ? left.at(index) : 0;
        const int b = index < right.size() ? right.at(index) : 0;
        if (a != b) return a < b ? -1 : 1;
    }
    return 0;
}

int compareTokens(const QStringList &left, const QStringList &right)
{
    const int count = qMax(left.size(), right.size());
    for (int index = 0; index < count; ++index) {
        if (index >= left.size()) return -1;
        if (index >= right.size()) return 1;
        bool leftNumeric = false;
        bool rightNumeric = false;
        const int a = left.at(index).toInt(&leftNumeric);
        const int b = right.at(index).toInt(&rightNumeric);
        if (leftNumeric && rightNumeric) {
            if (a != b) return a < b ? -1 : 1;
            continue;
        }
        const int compare = QString::compare(left.at(index), right.at(index));
        if (compare != 0) return compare < 0 ? -1 : 1;
    }
    return 0;
}

// 新版本在前；同一主版本的稳定版排在预发布版之前。
int compareVersions(const QString &left, const QString &right)
{
    const auto split = [](const QString &value, QString *mainPart, QStringList *prePart) {
        const auto dash = value.indexOf('-');
        *mainPart = dash < 0 ? value : value.left(dash);
        prePart->clear();
        if (dash >= 0) *prePart = value.mid(dash + 1).split('.');
    };
    QString leftMain;
    QString rightMain;
    QStringList leftPre;
    QStringList rightPre;
    split(left, &leftMain, &leftPre);
    split(right, &rightMain, &rightPre);
    const int mainCompare =
        compareNumericParts(numericParts(leftMain), numericParts(rightMain));
    if (mainCompare != 0) return mainCompare;
    if (leftPre.isEmpty() != rightPre.isEmpty()) return leftPre.isEmpty() ? 1 : -1;
    return compareTokens(leftPre, rightPre);
}

bool isNotFound(const QString &error)
{
    return error.contains(QStringLiteral("404"))
        || error.contains(QStringLiteral("Not Found"), Qt::CaseInsensitive);
}

class QuiltPlan {
public:
    explicit QuiltPlan(const LoaderSelection &selection, const CatalogVersion &baseVersion,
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
                          const QJsonObject &launcherMeta, QJsonObject *layer);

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

bool QuiltPlan::chooseBuild()
{
    buildVersion = selection.build;
    if (buildVersion.isEmpty()) {
        const auto catalog = quiltLoaderCatalog(baseVersion.id, fetch, cache);
        if (!catalog.loaded) return fail(catalog.error);
        const auto *recommended = catalog.latestStable();
        if (!recommended) {
            return fail(catalog.error.isEmpty()
                            ? i18n::text("loaders.quilt.build.no_stable_release")
                                  .arg(baseVersion.id)
                            : catalog.error);
        }
        buildVersion = recommended->build;
    }
    if (!mcmeta::safeRelative(buildVersion) || buildVersion.contains('/'))
        return fail(i18n::text("loaders.quilt.build.invalid_build_id").arg(buildVersion));
    result.kind = LoaderKind::Quilt;
    result.gameVersion = baseVersion.id;
    result.build = buildVersion;
    result.notes << i18n::text("loaders.quilt.build.resolved_from_official")
                        .arg(buildVersion);
    return true;
}

bool QuiltPlan::readBuildInfo(QJsonObject *single)
{
    const auto path = cache.directory.isEmpty()
        ? QString()
        : cache.directory + QStringLiteral("/quilt/builds-")
            + cacheKey(baseVersion.id + ':' + buildVersion) + QStringLiteral(".json");
    QByteArray body;
    QString fetchError;
    if (!fetchJson(metaUrl(baseVersion.id, buildVersion, {}), fetch, &body, &fetchError)) {
        if (!path.isEmpty() && readBody(path, &body)) {
            result.notes << i18n::text("loaders.quilt.build.using_cached_build_info");
        } else {
            return fail(i18n::text("loaders.quilt.build.build_info_fetch_failed")
                            .arg(buildVersion, fetchError));
        }
    } else if (!path.isEmpty() && !writeBody(path, body)) {
        result.notes << i18n::text("loaders.quilt.build.build_info_cache_write_failed");
    }
    const auto document = QJsonDocument::fromJson(body);
    if (!document.isObject())
        return fail(i18n::text("loaders.quilt.build.invalid_build_info")
                        .arg(buildVersion));
    *single = document.object();
    const auto loader = single->value(QStringLiteral("loader")).toObject();
    if (loader.value(QStringLiteral("version")).toString() != buildVersion)
        return fail(i18n::text("loaders.quilt.build.build_info_mismatch")
                        .arg(buildVersion));
    const auto launcherMeta = single->value(QStringLiteral("launcherMeta")).toObject();
    result.requiredJavaMajor = launcherMeta.value(QStringLiteral("min_java_version")).toInt();
    return true;
}

bool QuiltPlan::readProfile(QJsonObject *profile)
{
    const auto path = cache.directory.isEmpty()
        ? QString()
        : cache.directory + QStringLiteral("/quilt/profiles-")
            + cacheKey(baseVersion.id + ':' + buildVersion) + QStringLiteral(".json");
    QByteArray body;
    QString fetchError;
    if (!fetchJson(metaUrl(baseVersion.id, buildVersion, QStringLiteral("/profile/json")), fetch,
                   &body, &fetchError)) {
        if (!path.isEmpty() && readBody(path, &body)) {
            result.notes << i18n::text("loaders.quilt.build.using_cached_profile");
        } else {
            return fail(i18n::text("loaders.quilt.build.profile_fetch_failed")
                            .arg(buildVersion, fetchError));
        }
    } else if (!path.isEmpty() && !writeBody(path, body)) {
        result.notes << i18n::text("loaders.quilt.build.profile_cache_write_failed");
    }
    const auto document = QJsonDocument::fromJson(body);
    if (!document.isObject())
        return fail(i18n::text("loaders.quilt.build.invalid_profile")
                        .arg(buildVersion));
    *profile = document.object();
    return true;
}

bool QuiltPlan::collectLibraries(const QJsonObject &single, const QJsonObject &profile,
                                 const QJsonObject &launcherMeta, QJsonObject *layer)
{
    const auto fullId = profile.value(QStringLiteral("id")).toString();
    if (fullId.isEmpty() || !mcmeta::safeRelative(fullId) || fullId.contains('/'))
        return fail(i18n::text("loaders.quilt.build.invalid_profile_version_id").arg(fullId));
    const auto inherits = profile.value(QStringLiteral("inheritsFrom")).toString();
    if (inherits != baseVersion.id) {
        return fail(i18n::text("loaders.quilt.build.minecraft_version_mismatch")
                        .arg(buildVersion,
                             inherits.isEmpty() ? i18n::text("loaders.common.unknown") : inherits,
                             baseVersion.id));
    }
    const auto mainClass = profile.value(QStringLiteral("mainClass")).toString();
    if (mainClass.isEmpty())
        return fail(i18n::text("loaders.quilt.build.profile_missing_main_class").arg(buildVersion));
    const auto declaredMain =
        launcherMeta.value(QStringLiteral("mainClass")).toObject().value(QStringLiteral("client"))
            .toString();
    if (!declaredMain.isEmpty() && mainClass != declaredMain) {
        return fail(i18n::text("loaders.quilt.build.profile_main_class_mismatch")
                        .arg(buildVersion, mainClass, declaredMain));
    }
    if (!profile.value(QStringLiteral("libraries")).isArray())
        return fail(i18n::text("loaders.quilt.build.profile_missing_libraries").arg(buildVersion));

    result.fullId = fullId;
    result.versionDirectory = QDir(gameRoot).filePath(QStringLiteral("versions/") + fullId);
    result.layer = profile;
    layerBody = QJsonDocument(profile).toJson(QJsonDocument::Indented);
    result.layerBody = layerBody;
    *layer = profile;

    // Quilt 构建信息为 loader 与 hashed 声明了 SHA1 与大小；其余依赖从各自官方
    // Maven 的 .sha1 文件取得内容标识。清单只使用通过校验的坐标与地址。
    QHash<QString, QString> metadataSha1;
    QHash<QString, qint64> metadataSize;
    const auto recordHash = [&](const QJsonObject &object) {
        const auto maven = object.value(QStringLiteral("maven")).toString();
        QString sha1;
        if (maven.isEmpty()
            || !hashText(object.value(QStringLiteral("hashes")).toObject()
                             .value(QStringLiteral("sha1")).toString().toLatin1(),
                         &sha1))
            return;
        metadataSha1.insert(maven, sha1);
        metadataSize.insert(maven, object.value(QStringLiteral("file_size")).toInteger(-1));
    };
    recordHash(single.value(QStringLiteral("loader")).toObject());
    recordHash(single.value(QStringLiteral("hashed")).toObject());

    const auto expectedLoader =
        QStringLiteral("org.quiltmc:quilt-loader:") + buildVersion;
    const auto expectedHashed =
        QStringLiteral("org.quiltmc:hashed:") + baseVersion.id;
    bool hasLoader = false;
    bool hasHashed = false;
    QSet<QString> seen;
    for (const auto &entry : profile.value(QStringLiteral("libraries")).toArray()) {
        const auto library = entry.toObject();
        const auto name = library.value(QStringLiteral("name")).toString();
        QString path;
        if (!mavenPath(name, &path))
            return fail(i18n::text("loaders.quilt.build.invalid_library_coordinate").arg(name));
        if (seen.contains(path)) continue;
        seen.insert(path);
        if (name == expectedLoader) hasLoader = true;
        if (name == expectedHashed) hasHashed = true;

        DownloadItem item;
        item.relativePath = QStringLiteral("libraries/") + path;
        item.label = name;
        item.category = name.startsWith(QStringLiteral("org.quiltmc:quilt-loader:"))
            ? i18n::source("loaders.category.quilt_loader")
            : i18n::source("loaders.category.quilt_libraries");
        const auto baseText = library.value(QStringLiteral("url")).toString();
        const QUrl baseUrl(baseText);
        if (!allowedQuiltMaven(baseUrl)) {
            return fail(i18n::text("loaders.quilt.build.library_source_not_allowed")
                            .arg(name, baseText.isEmpty() ? i18n::text("loaders.common.missing_address")
                                                          : baseText));
        }
        auto normalized = baseText;
        if (!normalized.endsWith('/')) normalized += '/';
        item.url = QUrl(normalized + path);
        item.sha1 = metadataSha1.value(name);
        item.size = metadataSize.value(name, -1);
        if (item.sha1.isEmpty()) {
            QByteArray hashBody;
            QString hashError;
            if (!fetchJson(QUrl(item.url.toString() + QStringLiteral(".sha1")), fetch, &hashBody,
                           &hashError)) {
                return fail(i18n::text("loaders.quilt.build.library_sha1_fetch_failed")
                                .arg(name, hashError));
            }
            if (!hashText(hashBody, &item.sha1))
                return fail(i18n::text("loaders.quilt.build.invalid_library_sha1").arg(name));
        }
        result.files.append(item);
        if (plan) addPlanFile(plan, item, alreadyPresent(gameRoot, reuseRoot, item));
    }
    if (result.files.isEmpty())
        return fail(i18n::text("loaders.quilt.build.profile_without_libraries").arg(buildVersion));
    if (!hasLoader) {
        return fail(i18n::text("loaders.quilt.build.profile_missing_loader_dependency")
                        .arg(buildVersion, expectedLoader));
    }
    if (!hasHashed) {
        return fail(i18n::text("loaders.quilt.build.profile_missing_mapping_dependency")
                        .arg(buildVersion, expectedHashed));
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

        result.notes << i18n::text("loaders.quilt.build.note_dependencies_from_official_maven");
        result.notes << i18n::text("loaders.quilt.build.note_checksum_sources");
        result.notes << i18n::text("loaders.quilt.build.note_prerequisite_libraries_not_bundled");
        plan->notes << result.notes;
    }
    return true;
}

bool QuiltPlan::run(QString *error)
{
    errorOut = error;
    if (!chooseBuild()) return false;
    QJsonObject single;
    if (!readBuildInfo(&single)) return false;
    QJsonObject profile;
    if (!readProfile(&profile)) return false;
    QJsonObject layer;
    if (!collectLibraries(single, profile, single.value(QStringLiteral("launcherMeta")).toObject(),
                          &layer))
        return false;
    if (build) *build = result;
    if (error) error->clear();
    return true;
}

} // namespace

LoaderCatalog quiltLoaderCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                                 const CatalogCache &cache)
{
    LoaderCatalog catalog;
    catalog.kind = LoaderKind::Quilt;
    catalog.gameVersion = gameVersion;
    catalog.familyName = loaderKindName(LoaderKind::Quilt);
    if (gameVersion.trimmed().isEmpty()) {
        catalog.error = i18n::text("loaders.quilt.catalog.missing_game_version");
        return catalog;
    }

    const auto listUrl = metaUrl(gameVersion, {}, {});
    const auto cacheFile = cache.directory.isEmpty()
        ? QString()
        : cache.directory + QStringLiteral("/quilt/loaders-") + cacheKey(gameVersion)
            + QStringLiteral(".json");
    QByteArray body;
    QString fetchError;
    bool fromCache = false;
    if (!fetchJson(listUrl, fetch, &body, &fetchError)) {
        if (!cacheFile.isEmpty() && readBody(cacheFile, &body)) {
            fromCache = true;
            catalog.notes << i18n::text("loaders.quilt.catalog.using_cached_release_list");
        } else if (isNotFound(fetchError)) {
            // Quilt Meta 对未收录的游戏版本返回 404：保留玩家选择并说明没有匹配发行版。
            catalog.error = i18n::text("loaders.quilt.catalog.no_release_for_version")
                                .arg(gameVersion);
            return catalog;
        } else {
            catalog.error = i18n::text("loaders.quilt.catalog.fetch_failed").arg(fetchError);
            return catalog;
        }
    }

    const auto document = QJsonDocument::fromJson(body);
    if (!document.isArray()) {
        catalog.error = i18n::text("loaders.quilt.catalog.invalid_response");
        return catalog;
    }
    if (!fromCache && !cacheFile.isEmpty() && !writeBody(cacheFile, body))
        catalog.notes << i18n::text("loaders.quilt.catalog.cache_write_failed");

    catalog.fromCache = fromCache;
    catalog.loaded = true;
    for (const auto &entry : document.array()) {
        const auto object = entry.toObject();
        const auto loader = object.value(QStringLiteral("loader")).toObject();
        LoaderCatalogEntry parsed;
        parsed.build = loader.value(QStringLiteral("version")).toString();
        if (parsed.build.isEmpty() || catalog.entry(parsed.build)) continue;
        if (!mcmeta::safeRelative(parsed.build) || parsed.build.contains('/')) continue;
        parsed.stable = !prerelease(parsed.build);
        parsed.requiredJavaMajor =
            object.value(QStringLiteral("launcherMeta")).toObject()
                .value(QStringLiteral("min_java_version")).toInt();
        catalog.entries.append(parsed);
    }
    std::sort(catalog.entries.begin(), catalog.entries.end(),
              [](const LoaderCatalogEntry &left, const LoaderCatalogEntry &right) {
                  return compareVersions(left.build, right.build) > 0;
              });
    if (catalog.entries.isEmpty()) {
        catalog.error = i18n::text("loaders.quilt.catalog.no_release_from_upstream")
                            .arg(gameVersion);
        return catalog;
    }
    if (auto *stable = const_cast<LoaderCatalogEntry *>(catalog.latestStable()))
        stable->recommended = true;
    else
        catalog.notes << i18n::text("loaders.quilt.catalog.no_stable_release");
    return catalog;
}

bool resolveQuiltLoaderBuild(const LoaderSelection &selection, const CatalogVersion &baseVersion,
                             const CatalogFetch &fetch, const CatalogCache &cache,
                             const QString &gameRoot, const QString &reuseRoot,
                             InstallPlan *plan, LoaderBuild *build, QString *error)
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
    if (selection.kind != LoaderKind::Quilt)
        return failNow(i18n::text("loaders.quilt.build.wrong_loader_kind").arg(loaderKindName(selection.kind)));
    if (baseVersion.id.isEmpty() || !mcmeta::safeRelative(baseVersion.id)
        || baseVersion.id.contains('/')) {
        return failNow(i18n::text("loaders.common.unsafe_version_path").arg(baseVersion.id));
    }
    if (gameRoot.isEmpty()) return failNow(i18n::text("loaders.common.no_game_root"));
    if (!fetch) return failNow(i18n::text("loaders.common.fetch_not_configured"));

    QuiltPlan runner(selection, baseVersion, fetch, cache, gameRoot, reuseRoot, plan, build);
    return runner.run(error);
}
