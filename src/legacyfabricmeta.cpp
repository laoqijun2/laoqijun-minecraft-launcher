#include "loader.h"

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
const QString fabricLoaderCategory = QStringLiteral("Legacy Fabric Loader");
const QString fabricDependencyCategory = QStringLiteral("Legacy Fabric 依赖库");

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
        *error = QStringLiteral("未配置取数实现");
        return false;
    }
    QString failure;
    if (!fetch(url, body, &failure)) {
        *error = failure.isEmpty() ? QStringLiteral("取数失败") : failure;
        return false;
    }
    if (body->size() > kMaxBodyBytes) {
        *error = QStringLiteral("响应过大");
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
        plan->notes << QStringLiteral("%1 未声明大小，预计下载量未包含它").arg(item.label);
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
                            ? QStringLiteral("Legacy Fabric 没有适用于 Minecraft %1 的稳定发行版，"
                                             "请明确选择一个构建")
                                  .arg(baseVersion.id)
                            : catalog.error);
        }
        buildVersion = recommended->build;
    }
    if (!mcmeta::safeRelative(buildVersion) || buildVersion.contains('/'))
        return fail(QStringLiteral("Legacy Fabric 构建标识无效：%1").arg(buildVersion));
    result.kind = LoaderKind::LegacyFabric;
    result.gameVersion = baseVersion.id;
    result.build = buildVersion;
    result.notes << QStringLiteral("Legacy Fabric %1（来自官方 meta.legacyfabric.net）")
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
            result.notes << QStringLiteral(
                "网络不可用，使用上次缓存的 Legacy Fabric 构建信息。");
        } else {
            return fail(QStringLiteral("无法获取 Legacy Fabric %1 的构建信息：%2")
                            .arg(buildVersion, fetchError));
        }
    } else if (!path.isEmpty() && !writeBody(path, body)) {
        result.notes << QStringLiteral("无法把 Legacy Fabric 构建信息写入本地缓存。");
    }
    const auto document = QJsonDocument::fromJson(body);
    if (!document.isObject())
        return fail(QStringLiteral("Legacy Fabric %1 的构建信息不是有效的 JSON 对象")
                        .arg(buildVersion));
    *single = document.object();
    const auto loader = single->value(QStringLiteral("loader")).toObject();
    if (loader.value(QStringLiteral("version")).toString() != buildVersion)
        return fail(QStringLiteral("Legacy Fabric %1 的构建信息与请求的构建不一致")
                        .arg(buildVersion));
    const auto loaderMaven = loader.value(QStringLiteral("maven")).toString();
    if (loaderMaven != legacyFabricLoaderPrefix + buildVersion) {
        return fail(QStringLiteral("Legacy Fabric %1 的构建信息没有指向预期的加载器工件"
                                   "（%2），发现 %3")
                        .arg(buildVersion, legacyFabricLoaderPrefix + buildVersion,
                             loaderMaven.isEmpty() ? QStringLiteral("空") : loaderMaven));
    }
    // 映射必须是 Legacy Fabric 的 intermediary；出现现代 Fabric 的映射即拒绝。
    const auto intermediary = single->value(QStringLiteral("intermediary")).toObject();
    const auto intermediaryMaven = intermediary.value(QStringLiteral("maven")).toString();
    if (intermediaryMaven.startsWith(QStringLiteral("net.fabricmc:intermediary:"))) {
        return fail(QStringLiteral("Legacy Fabric %1 的构建信息给出了现代 Fabric 的映射 %2；"
                                   "不会按现代 Fabric 安装")
                        .arg(buildVersion, intermediaryMaven));
    }
    if (intermediaryMaven != legacyIntermediaryPrefix + baseVersion.id) {
        return fail(QStringLiteral("Legacy Fabric %1 的构建信息缺少 Legacy Fabric 映射"
                                   "（net.legacyfabric:intermediary:%2），发现 %3")
                        .arg(buildVersion, baseVersion.id,
                             intermediaryMaven.isEmpty() ? QStringLiteral("空") : intermediaryMaven));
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
            result.notes << QStringLiteral(
                "网络不可用，使用上次缓存的 Legacy Fabric 配置。");
        } else {
            return fail(QStringLiteral("无法获取 Legacy Fabric %1 的安装配置：%2")
                            .arg(buildVersion, fetchError));
        }
    } else if (!path.isEmpty() && !writeBody(path, body)) {
        result.notes << QStringLiteral("无法把 Legacy Fabric 安装配置写入本地缓存。");
    }
    const auto document = QJsonDocument::fromJson(body);
    if (!document.isObject())
        return fail(QStringLiteral("Legacy Fabric %1 的安装配置不是有效的 JSON 对象")
                        .arg(buildVersion));
    *profile = document.object();
    return true;
}

bool LegacyFabricPlan::collectLibraries(const QJsonObject &single, const QJsonObject &profile,
                                        const QJsonObject &launcherMeta)
{
    const auto fullId = profile.value(QStringLiteral("id")).toString();
    if (fullId.isEmpty() || !mcmeta::safeRelative(fullId) || fullId.contains('/'))
        return fail(QStringLiteral("Legacy Fabric 配置中的版本标识无效：%1").arg(fullId));
    const auto inherits = profile.value(QStringLiteral("inheritsFrom")).toString();
    if (inherits != baseVersion.id) {
        return fail(QStringLiteral("Legacy Fabric %1 针对的是 Minecraft %2，而不是 %3")
                        .arg(buildVersion,
                             inherits.isEmpty() ? QStringLiteral("未知") : inherits,
                             baseVersion.id));
    }
    const auto mainClass = profile.value(QStringLiteral("mainClass")).toString();
    if (mainClass.isEmpty())
        return fail(QStringLiteral("Legacy Fabric %1 的配置缺少主类").arg(buildVersion));
    const auto declaredMain =
        launcherMeta.value(QStringLiteral("mainClass")).toObject().value(QStringLiteral("client"))
            .toString();
    if (!declaredMain.isEmpty() && mainClass != declaredMain) {
        return fail(QStringLiteral("Legacy Fabric %1 的安装配置主类（%2）与构建信息（%3）不一致")
                        .arg(buildVersion, mainClass, declaredMain));
    }
    if (!profile.value(QStringLiteral("libraries")).isArray())
        return fail(QStringLiteral("Legacy Fabric %1 的配置缺少依赖库列表").arg(buildVersion));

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
            return fail(QStringLiteral("Legacy Fabric 配置引用了现代 Fabric 的映射依赖 %1；"
                                       "不会按现代 Fabric 安装")
                            .arg(name));
        }
        if (name == expectedLoader) hasLoader = true;
        if (name == expectedIntermediary) hasIntermediary = true;

        const auto baseText = library.value(QStringLiteral("url")).toString();
        const QUrl baseUrl(baseText);
        if (!allowedLegacyMaven(baseUrl)) {
            return fail(QStringLiteral("Legacy Fabric 依赖库 %1 的来源不在允许的官方 Maven 内：%2")
                            .arg(name, baseText.isEmpty() ? QStringLiteral("缺少地址")
                                                          : baseText));
        }
        // 加载器层条目可能只声明 natives 映射（LWJGL 2 兼容库）：没有 downloads，
        // 按目标平台的 classifier 推导仓库文件；其他条目按 Maven 坐标取主工件。
        QString artifactName = name;
        if (library.contains(QStringLiteral("natives"))) {
            const auto classifier =
                legacy::nativeClassifier(library, targetPlatform, targetArch);
            if (classifier.isEmpty()) {
                return fail(QStringLiteral("Legacy Fabric 依赖库 %1 没有适用于当前平台"
                                           "（%2/%3）的原生库")
                                .arg(name, targetPlatform, targetArch));
            }
            artifactName += ':' + classifier;
        }
        QString path;
        QUrl url;
        if (!loaderMavenArtifact(artifactName, baseText, &path, &url))
            return fail(QStringLiteral("Legacy Fabric 依赖库的坐标无效：%1").arg(name));
        if (seen.contains(path)) continue;
        seen.insert(path);

        DownloadItem item;
        item.relativePath = QStringLiteral("libraries/") + path;
        item.label = artifactName == name ? name : name + QLatin1Char(':')
                + artifactName.section(':', -1);
        item.category =
            name.startsWith(legacyFabricLoaderPrefix) ? fabricLoaderCategory
                                                      : fabricDependencyCategory;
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
                return fail(QStringLiteral("无法取得 Legacy Fabric 依赖 %1 的 SHA1 校验值：%2")
                                .arg(item.label, hashError));
            }
            if (!hashText(hashBody, &item.sha1))
                return fail(QStringLiteral("Legacy Fabric 依赖 %1 的 SHA1 校验值无效")
                                .arg(item.label));
        }
        result.files.append(item);
        if (plan) addPlanFile(plan, item, alreadyPresent(gameRoot, reuseRoot, item));
    }
    if (result.files.isEmpty())
        return fail(QStringLiteral("Legacy Fabric %1 的配置没有依赖库").arg(buildVersion));
    if (!hasLoader) {
        return fail(QStringLiteral("Legacy Fabric %1 的安装配置没有引用对应的加载器依赖 %2")
                        .arg(buildVersion, expectedLoader));
    }
    if (!hasIntermediary) {
        return fail(QStringLiteral("Legacy Fabric %1 的安装配置没有引用 Legacy 映射依赖 %2；"
                                   "不会按现代 Fabric 安装")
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
        layerItem.category = QStringLiteral("加载器描述");
        layerItem.label = fullId + QStringLiteral(".json");
        addPlanFile(plan, layerItem, alreadyPresent(gameRoot, reuseRoot, layerItem));

        result.notes << QStringLiteral(
            "Legacy Fabric 依赖库来自 Fabric 官方 Maven（maven.fabricmc.net）与 "
            "Legacy Fabric 官方 Maven（maven.legacyfabric.net，由官方跳转到 "
            "repo.legacyfabric.net）；BMCLAPI 未镜像这些路径，Legacy Fabric 资源只从"
            "发布方的官方来源取得，不经过镜像改写。");
        result.notes << QStringLiteral(
            "加载器工件仍是 net.fabricmc:fabric-loader:%1（Legacy Fabric 官方发行），"
            "映射与 LWJGL 2 兼容库使用 net.legacyfabric:intermediary:%2；没有使用现代 "
            "Fabric 的 net.fabricmc:intermediary，也没有回落到 meta.fabricmc.net。")
                            .arg(buildVersion, baseVersion.id);
        result.notes << QStringLiteral(
            "Legacy Fabric 的配置通过 inheritsFrom 继承 Minecraft %1；启动流程按该版本"
            "描述选择 Java 与启动参数（1.12.2 为旧版启动参数、旧资源布局与 Java 8）。")
                            .arg(baseVersion.id);
        result.notes << QStringLiteral(
            "Legacy Fabric API 是前置库，不随 Legacy Fabric 安装；需要它的模组会在依赖"
            "补齐时单独判断（工单 26）。");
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
        catalog.error = QStringLiteral("没有指定游戏版本，无法查找 Legacy Fabric");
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
            catalog.notes << QStringLiteral(
                "网络不可用，使用上次缓存的 Legacy Fabric 发行版列表。");
        } else if (isUnsupportedResponse(fetchError)) {
            // 未支持的游戏版本没有发行版：保留玩家选择并说明原因。
            catalog.error = QStringLiteral("Legacy Fabric 没有适用于 Minecraft %1 的发行版"
                                           "（Legacy Fabric Meta 未收录该游戏版本）")
                                .arg(gameVersion);
            return catalog;
        } else {
            catalog.error = QStringLiteral("无法获取 Legacy Fabric 发行版：%1").arg(fetchError);
            return catalog;
        }
    }

    const auto document = QJsonDocument::fromJson(body);
    if (!document.isArray()) {
        catalog.error = QStringLiteral("Legacy Fabric 发行版响应不是有效的 JSON 数组");
        return catalog;
    }
    if (!fromCache && !cacheFile.isEmpty() && !writeBody(cacheFile, body))
        catalog.notes << QStringLiteral("无法把 Legacy Fabric 发行版列表写入本地缓存。");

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
        catalog.error = QStringLiteral("Legacy Fabric 没有适用于 Minecraft %1 的发行版"
                                       "（上游未返回可用的构建）")
                            .arg(gameVersion);
        return catalog;
    }
    if (auto *stable = const_cast<LoaderCatalogEntry *>(catalog.latestStable()))
        stable->recommended = true;
    else
        catalog.notes << QStringLiteral(
            "Legacy Fabric 目前没有标记为稳定的构建，界面会列出可选构建。");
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
        return failNow(QStringLiteral("没有选择模组加载器"));
    if (selection.kind != LoaderKind::LegacyFabric)
        return failNow(QStringLiteral("%1 不是 Legacy Fabric").arg(loaderKindName(selection.kind)));
    if (baseVersion.id.isEmpty() || !mcmeta::safeRelative(baseVersion.id)
        || baseVersion.id.contains('/')) {
        return failNow(QStringLiteral("游戏版本标识不能安全地用作路径：%1").arg(baseVersion.id));
    }
    if (gameRoot.isEmpty()) return failNow(QStringLiteral("没有指定启动器管理的游戏目录"));
    if (!fetch) return failNow(QStringLiteral("未配置取数实现"));

    LegacyFabricPlan runner(selection, baseVersion, fetch, cache, gameRoot, reuseRoot, plan,
                            build);
    return runner.run(error);
}
