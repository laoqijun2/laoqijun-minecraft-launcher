#include "loader.h"

#include "install.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

namespace {

constexpr qint64 kMaxBodyBytes = 64LL * 1024 * 1024;
const QString fabricMetaRoot = QStringLiteral("https://meta.fabricmc.net");
const QString fabricMavenRoot = QStringLiteral("https://maven.fabricmc.net/");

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
    url.setHost(QStringLiteral("meta.fabricmc.net"));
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
    if (fileMatches(QDir(gameRoot).filePath(item.relativePath), item.sha1, item.size, item.md5))
        return true;
    return !reuseRoot.isEmpty()
        && fileMatches(QDir(reuseRoot).filePath(item.relativePath), item.sha1, item.size,
                       item.md5);
}

} // namespace

QString loaderKindKey(LoaderKind kind)
{
    switch (kind) {
    case LoaderKind::Forge: return QStringLiteral("forge");
    case LoaderKind::NeoForge: return QStringLiteral("neoforge");
    case LoaderKind::Fabric: return QStringLiteral("fabric");
    case LoaderKind::Quilt: return QStringLiteral("quilt");
    case LoaderKind::LegacyFabric: return QStringLiteral("legacyfabric");
    case LoaderKind::LiteLoader: return QStringLiteral("liteloader");
    case LoaderKind::None: break;
    }
    return {};
}

QString loaderKindName(LoaderKind kind)
{
    switch (kind) {
    case LoaderKind::Forge: return QStringLiteral("Forge");
    case LoaderKind::NeoForge: return QStringLiteral("NeoForge");
    case LoaderKind::Fabric: return QStringLiteral("Fabric Loader");
    case LoaderKind::Quilt: return QStringLiteral("Quilt Loader");
    case LoaderKind::LegacyFabric: return QStringLiteral("Legacy Fabric");
    case LoaderKind::LiteLoader: return QStringLiteral("LiteLoader");
    case LoaderKind::None: break;
    }
    return {};
}

bool parseLoaderKind(const QString &key, LoaderKind *kind)
{
    const auto value = key.trimmed().toLower();
    if (value == QStringLiteral("forge")) *kind = LoaderKind::Forge;
    else if (value == QStringLiteral("neoforge")) *kind = LoaderKind::NeoForge;
    else if (value == QStringLiteral("fabric")) *kind = LoaderKind::Fabric;
    else if (value == QStringLiteral("quilt")) *kind = LoaderKind::Quilt;
    else if (value == QStringLiteral("legacyfabric") || value == QStringLiteral("legacy-fabric"))
        *kind = LoaderKind::LegacyFabric;
    else if (value == QStringLiteral("liteloader")) *kind = LoaderKind::LiteLoader;
    else if (value == QStringLiteral("vanilla") || value == QStringLiteral("none")) {
        if (kind) *kind = LoaderKind::None;
        return true;
    } else {
        return false;
    }
    return true;
}

bool loaderMavenArtifact(const QString &name, const QString &baseUrl, QString *path,
                         QUrl *url)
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
    auto root = baseUrl;
    if (root.isEmpty()) root = fabricMavenRoot;
    if (!root.endsWith('/')) root += '/';
    if (path) *path = relative;
    if (url) *url = QUrl(root + relative);
    return true;
}

const LoaderCatalogEntry *LoaderCatalog::entry(const QString &build) const
{
    for (const auto &candidate : entries) {
        if (candidate.build == build) return &candidate;
    }
    return nullptr;
}

const LoaderCatalogEntry *LoaderCatalog::latestStable() const
{
    for (const auto &candidate : entries) {
        if (candidate.stable) return &candidate;
    }
    return nullptr;
}

QString loaderMetadataCategory(const QUrl &url)
{
    const auto host = url.host().toLower();
    if (host.endsWith(QStringLiteral("fabricmc.net"))) return QStringLiteral("Fabric 加载器元数据");
    if (host.endsWith(QStringLiteral("quiltmc.org"))) return QStringLiteral("Quilt 加载器元数据");
    if (host.endsWith(QStringLiteral("minecraftforge.net"))) return QStringLiteral("Forge 加载器元数据");
    if (host.endsWith(QStringLiteral("legacyfabric.net")))
        return QStringLiteral("Legacy Fabric 加载器元数据");
    if (host == QStringLiteral("maven.neoforged.net")
        || host.endsWith(QStringLiteral(".neoforged.net"))) {
        // BMCLAPI 文档给出了 NeoForge Maven 映射，安装器与 .asc 可由镜像提供；
        // 但它没有同步 .sha1/.sha256 校验值，因此校验值单独归类，只让官方源提供。
        const auto path = url.path();
        if (path.endsWith(QStringLiteral(".sha1")) || path.endsWith(QStringLiteral(".sha256")))
            return QStringLiteral("NeoForge 校验值");
        if (path.endsWith(QStringLiteral(".asc")))
            return QStringLiteral("NeoForge 安装器签名");
        return QStringLiteral("NeoForge 加载器元数据");
    }
    return QStringLiteral("加载器元数据");
}

CatalogFetch policyLoaderFetch(const CatalogFetch &fetch, const DownloadSourcePolicy &policy,
                               bool allowMetadataSourceSwitch, bool *gated, QString *gateError)
{
    if (gated) *gated = false;
    if (gateError) gateError->clear();
    if (!fetch) return {};
    return [fetch, policy, allowMetadataSourceSwitch, gated, gateError](
               const QUrl &url, QByteArray *body, QString *error) {
        const auto category = loaderMetadataCategory(url);
        // 锁定官方源时不接受直接给出的镜像地址（例如加载器内部的镜像回退）：
        // 未授权时一个镜像请求也不发；自动模式与锁定 BMCLAPI 不受此限。
        if (policy.locked() && policy.preferred == DownloadSource::Official
            && url.host().toLower().contains(QStringLiteral("bangbang93.com"))) {
            if (gated) *gated = true;
            const auto message =
                QStringLiteral("锁定的官方源不请求 BMCLAPI 镜像（未授权仅为元数据临时换源）：%1")
                    .arg(category);
            if (gateError) *gateError = message;
            if (error) *error = message;
            return false;
        }
        const auto meta = downloadMetadata(url, category, policy, fetch, 0,
                                           allowMetadataSourceSwitch);
        if (!meta.ok) {
            if (meta.gated) {
                if (gated) *gated = true;
                if (gateError) *gateError = meta.error;
            }
            if (error) *error = meta.error;
            return false;
        }
        if (body) *body = meta.body;
        return true;
    };
}

LoaderCatalog loadLoaderCatalog(LoaderKind kind, const QString &gameVersion,
                                const CatalogFetch &fetch, const CatalogCache &cache)
{
    if (kind == LoaderKind::Quilt)
        return quiltLoaderCatalog(gameVersion, fetch, cache);
    if (kind == LoaderKind::LiteLoader)
        return liteloaderCatalog(gameVersion, fetch, cache);
    if (kind == LoaderKind::LegacyFabric)
        return legacyFabricLoaderCatalog(gameVersion, fetch, cache);
    if (kind == LoaderKind::Forge) return forgeLoaderCatalog(gameVersion, fetch, cache);
    if (kind == LoaderKind::NeoForge)
        return neoforgeLoaderCatalog(gameVersion, fetch, cache);
    LoaderCatalog catalog;
    catalog.kind = kind;
    catalog.gameVersion = gameVersion;
    catalog.familyName = loaderKindName(kind);
    if (kind != LoaderKind::Fabric) {
        catalog.error =
            QStringLiteral("%1 的发行版取数尚未接入；当前支持 Fabric Loader、Quilt Loader、"
                           "Legacy Fabric、LiteLoader 与 Forge")
                .arg(loaderKindName(kind));
        return catalog;
    }
    if (gameVersion.trimmed().isEmpty()) {
        catalog.error = QStringLiteral("没有指定游戏版本，无法查找 Fabric Loader");
        return catalog;
    }

    const auto listUrl = metaUrl(gameVersion, {}, {});
    const auto cacheFile = cache.directory.isEmpty()
        ? QString()
        : cache.directory + QStringLiteral("/fabric/loaders-") + cacheKey(gameVersion)
            + QStringLiteral(".json");
    QByteArray body;
    QString fetchError;
    bool fetched = false;
    if (!fetchJson(listUrl, fetch, &body, &fetchError)) {
        if (!cacheFile.isEmpty() && readBody(cacheFile, &body)) {
            catalog.fromCache = true;
            catalog.notes << QStringLiteral("网络不可用，使用上次缓存的 Fabric Loader 发行版列表。");
            fetched = true;
        } else {
            catalog.error = QStringLiteral("无法获取 Fabric Loader 发行版：%1").arg(fetchError);
            return catalog;
        }
    } else {
        fetched = true;
        if (!cacheFile.isEmpty() && !writeBody(cacheFile, body))
            catalog.notes << QStringLiteral("无法把 Fabric Loader 发行版列表写入本地缓存。");
    }
    if (!fetched) return catalog;

    const auto document = QJsonDocument::fromJson(body);
    if (!document.isArray()) {
        catalog.error = QStringLiteral("Fabric Loader 发行版响应不是有效的 JSON 数组");
        return catalog;
    }
    catalog.loaded = true;
    for (const auto &entry : document.array()) {
        const auto loader = entry.toObject().value(QStringLiteral("loader")).toObject();
        LoaderCatalogEntry parsed;
        parsed.build = loader.value(QStringLiteral("version")).toString();
        parsed.stable = loader.value(QStringLiteral("stable")).toBool();
        parsed.requiredJavaMajor = entry.toObject().value(QStringLiteral("launcherMeta"))
                                       .toObject()
                                       .value(QStringLiteral("min_java_version"))
                                       .toInt();
        if (parsed.build.isEmpty() || catalog.entry(parsed.build)) continue;
        if (!mcmeta::safeRelative(parsed.build) || parsed.build.contains('/')) continue;
        catalog.entries.append(parsed);
    }
    if (catalog.entries.isEmpty()) {
        catalog.error = QStringLiteral("Fabric Loader 没有适用于 Minecraft %1 的发行版（上游未返回"
                                       "任何构建）")
                            .arg(gameVersion);
        return catalog;
    }
    if (auto *stable = const_cast<LoaderCatalogEntry *>(catalog.latestStable()))
        stable->recommended = true;
    else
        catalog.notes << QStringLiteral("Fabric Loader 目前没有标记为稳定的构建，界面会列出可选构建。");
    if (catalog.fromCache && !catalog.notes.isEmpty()) {
        // 保留缓存说明；缓存内容已经过 JSON 校验。
    }
    return catalog;
}

bool buildLoaderPlan(const LoaderSelection &selection, const CatalogVersion &baseVersion,
                     const CatalogFetch &fetch, const CatalogCache &cache,
                     const QString &gameRoot, const QString &reuseRoot,
                     InstallPlan *plan, LoaderBuild *build, QString *error)
{
    auto fail = [build, error](const QString &message) {
        if (build) {
            build->error = message;
            build->kind = LoaderKind::None;
        }
        if (error) *error = message;
        return false;
    };
    if (!selection.valid()) return fail(QStringLiteral("没有选择模组加载器"));
    if (selection.kind == LoaderKind::Quilt) {
        return resolveQuiltLoaderBuild(selection, baseVersion, fetch, cache, gameRoot, reuseRoot,
                                       plan, build, error);
    }
    if (selection.kind == LoaderKind::LiteLoader) {
        return resolveLiteloaderBuild(selection, baseVersion, fetch, cache, gameRoot, reuseRoot,
                                      plan, build, error);
    }
    if (selection.kind == LoaderKind::LegacyFabric) {
        return resolveLegacyFabricLoaderBuild(selection, baseVersion, fetch, cache, gameRoot,
                                              reuseRoot, plan, build, error);
    }
    if (selection.kind == LoaderKind::Forge)
        return resolveForgeLoaderBuild(selection, baseVersion, fetch, cache, gameRoot, reuseRoot,
                                       plan, build, error);
    if (selection.kind == LoaderKind::NeoForge)
        return resolveNeoForgeLoaderBuild(selection, baseVersion, fetch, cache, gameRoot,
                                          reuseRoot, plan, build, error);
    if (selection.kind != LoaderKind::Fabric) {
        return fail(
            QStringLiteral("%1 的安装清单尚未接入；当前支持 Fabric Loader、Quilt Loader、"
                           "Legacy Fabric、LiteLoader 与 Forge")
                .arg(loaderKindName(selection.kind)));
    }
    if (baseVersion.id.isEmpty() || !mcmeta::safeRelative(baseVersion.id)
        || baseVersion.id.contains('/')) {
        return fail(QStringLiteral("游戏版本标识不能安全地用作路径：%1").arg(baseVersion.id));
    }
    if (gameRoot.isEmpty()) return fail(QStringLiteral("没有指定启动器管理的游戏目录"));
    if (!fetch) return fail(QStringLiteral("未配置取数实现"));

    LoaderBuild result;
    result.kind = LoaderKind::Fabric;
    result.gameVersion = baseVersion.id;

    auto buildVersion = selection.build;
    if (buildVersion.isEmpty()) {
        const auto catalog = loadLoaderCatalog(selection.kind, baseVersion.id, fetch, cache);
        if (!catalog.loaded) return fail(catalog.error);
        const auto *recommended = catalog.latestStable();
        if (!recommended) {
            return fail(catalog.error.isEmpty()
                            ? QStringLiteral("Fabric Loader 没有适用于 Minecraft %1 的稳定发行版")
                                  .arg(baseVersion.id)
                            : catalog.error);
        }
        buildVersion = recommended->build;
    }
    if (!mcmeta::safeRelative(buildVersion) || buildVersion.contains('/'))
        return fail(QStringLiteral("Fabric Loader 构建标识无效：%1").arg(buildVersion));
    result.build = buildVersion;
    if (plan) plan->notes << QStringLiteral("Fabric Loader %1（来自官方 meta.fabricmc.net）")
                                 .arg(buildVersion);

    // 单个构建的元数据：主类与最低 Java 版本。
    QByteArray singleBody;
    QString singleError;
    if (!fetchJson(metaUrl(baseVersion.id, buildVersion, {}), fetch, &singleBody, &singleError))
        return fail(QStringLiteral("无法获取 Fabric Loader %1 的元数据：%2")
                        .arg(buildVersion, singleError));
    const auto single = QJsonDocument::fromJson(singleBody).object();
    const auto loaderObject = single.value(QStringLiteral("loader")).toObject();
    if (loaderObject.value(QStringLiteral("version")).toString() != buildVersion)
        return fail(QStringLiteral("Fabric Loader %1 的元数据与请求的构建不一致")
                        .arg(buildVersion));
    const auto launcherMeta = single.value(QStringLiteral("launcherMeta")).toObject();
    result.requiredJavaMajor =
        launcherMeta.value(QStringLiteral("min_java_version")).toInt();

    // 官方安装器 profile：带 inheritsFrom、主类、JVM 参数与依赖库，是分层启动的依据。
    const auto profileCache = cache.directory.isEmpty()
        ? QString()
        : cache.directory + QStringLiteral("/fabric/profiles-") + cacheKey(baseVersion.id
                                                                           + ':' + buildVersion)
            + QStringLiteral(".json");
    QByteArray profileBody;
    QString profileError;
    bool profileCached = false;
    if (!fetchJson(metaUrl(baseVersion.id, buildVersion, QStringLiteral("/profile/json")), fetch,
                   &profileBody, &profileError)) {
        if (!profileCache.isEmpty() && readBody(profileCache, &profileBody)) {
            profileCached = true;
            result.notes << QStringLiteral("网络不可用，使用上次缓存的 Fabric Loader 配置。");
        } else {
            return fail(QStringLiteral("无法获取 Fabric Loader %1 的安装配置：%2")
                            .arg(buildVersion, profileError));
        }
    } else if (!profileCache.isEmpty() && !writeBody(profileCache, profileBody)) {
        result.notes << QStringLiteral("无法把 Fabric Loader 安装配置写入本地缓存。");
    }
    Q_UNUSED(profileCached);
    const auto profileDocument = QJsonDocument::fromJson(profileBody);
    if (!profileDocument.isObject())
        return fail(QStringLiteral("Fabric Loader %1 的安装配置不是有效的 JSON 对象")
                        .arg(buildVersion));
    const auto profile = profileDocument.object();
    const auto fullId = profile.value(QStringLiteral("id")).toString();
    if (fullId.isEmpty() || !mcmeta::safeRelative(fullId) || fullId.contains('/'))
        return fail(QStringLiteral("Fabric Loader 配置中的版本标识无效：%1").arg(fullId));
    const auto inherits = profile.value(QStringLiteral("inheritsFrom")).toString();
    if (inherits != baseVersion.id) {
        return fail(QStringLiteral("Fabric Loader %1 针对的是 Minecraft %2，而不是 %3")
                        .arg(buildVersion, inherits.isEmpty() ? QStringLiteral("未知") : inherits,
                             baseVersion.id));
    }
    if (profile.value(QStringLiteral("mainClass")).toString().isEmpty())
        return fail(QStringLiteral("Fabric Loader %1 的配置缺少主类").arg(buildVersion));
    if (!profile.value(QStringLiteral("libraries")).isArray())
        return fail(QStringLiteral("Fabric Loader %1 的配置缺少依赖库列表").arg(buildVersion));

    result.fullId = fullId;
    result.versionDirectory = QDir(gameRoot).filePath(QStringLiteral("versions/") + fullId);
    result.layer = profile;
    result.layerBody = QJsonDocument(profile).toJson(QJsonDocument::Indented);

    QSet<QString> seen;
    for (const auto &entry : profile.value(QStringLiteral("libraries")).toArray()) {
        const auto library = entry.toObject();
        const auto name = library.value(QStringLiteral("name")).toString();
        QString path;
        QUrl url;
        if (!loaderMavenArtifact(name, library.value(QStringLiteral("url")).toString(), &path,
                                 &url)) {
            return fail(QStringLiteral("Fabric Loader 依赖库的坐标无效：%1").arg(name));
        }
        if (seen.contains(path)) continue;
        seen.insert(path);
        DownloadItem item;
        item.relativePath = QStringLiteral("libraries/") + path;
        item.label = name;
        item.category = name.startsWith(QStringLiteral("net.fabricmc:fabric-loader:"))
            ? QStringLiteral("Fabric Loader")
            : QStringLiteral("Fabric 依赖库");
        item.url = url;
        item.sha1 = library.value(QStringLiteral("sha1")).toString().trimmed().toLower();
        item.size = library.value(QStringLiteral("size")).toInteger(-1);
        if (item.sha1.isEmpty()) {
            // 官方 profile 对 fabric-loader 与 intermediary 不内联校验值；仓库公开
            // 对应的 .sha1 文件，安装前必须取得它，避免把未校验的内容放进游戏。
            QByteArray hashBody;
            QString hashError;
            if (!fetchJson(QUrl(item.url.toString() + QStringLiteral(".sha1")), fetch, &hashBody,
                           &hashError)) {
                return fail(QStringLiteral("无法取得 Fabric 依赖 %1 的 SHA1 校验值：%2")
                                .arg(name, hashError));
            }
            if (!hashText(hashBody, &item.sha1))
                return fail(QStringLiteral("Fabric 依赖 %1 的 SHA1 校验值无效").arg(name));
        }
        result.files.append(item);
        if (plan) addPlanFile(plan, item, alreadyPresent(gameRoot, reuseRoot, item));
    }

    // 层描述由启动器写入，不从网络下载；单独列为清单项，便于确认与复用。
    if (plan) {
        DownloadItem layerItem;
        layerItem.relativePath = QStringLiteral("versions/") + fullId + '/' + fullId
            + QStringLiteral(".json");
        layerItem.sha1 = QString::fromLatin1(
            QCryptographicHash::hash(result.layerBody, QCryptographicHash::Sha1).toHex());
        layerItem.size = result.layerBody.size();
        layerItem.category = QStringLiteral("加载器描述");
        layerItem.label = fullId + QStringLiteral(".json");
        addPlanFile(plan, layerItem, alreadyPresent(gameRoot, reuseRoot, layerItem));

        // 前置库与加载器分开：Fabric API 不随加载器安装，由模组依赖补齐判断。
        categoryFor(plan, QStringLiteral("Fabric API"));
        result.notes << QStringLiteral(
            "Fabric API 是前置库，不随 Fabric Loader 安装；需要它的模组会在依赖补齐时"
            "单独判断（工单 26）。");
        result.notes << QStringLiteral("Fabric Loader 的依赖库来自官方 Maven"
                                       "（maven.fabricmc.net），不经过镜像改写。");
        plan->notes << result.notes;
    }

    if (build) *build = result;
    if (error) error->clear();
    return true;
}

bool installLoaderBuild(const LoaderBuild &build, const LoaderInstallContext &context,
                        LoaderInstallResult *result, QString *error)
{
    LoaderInstallResult local;
    if (!result) result = &local;
    *result = LoaderInstallResult{};
    result->build = build;
    auto fail = [result, error](const QString &message) {
        result->ok = false;
        result->error = message;
        if (error) *error = message;
        return false;
    };
    if (!build.valid()) {
        return fail(build.error.isEmpty() ? QStringLiteral("加载器构建无效") : build.error);
    }
    if (build.kind == LoaderKind::Forge || build.kind == LoaderKind::NeoForge)
        return installForgeLoaderBuild(build, context, result, error);
    const auto familyName = loaderKindName(build.kind);
    // 分层加载器（Fabric/Quilt/Legacy Fabric）共用同一条安装路径；安装器类加载器
    // （Forge/NeoForge）由各自模块提供 install*LoaderBuild，不经过这里。
    if (build.layer.isEmpty() || !build.installerUrl.isEmpty()) {
        return fail(QStringLiteral("%1 的安装路径尚未接入").arg(familyName));
    }
    if (!context.download)
        return fail(QStringLiteral("未配置下载实现，无法安装 %1").arg(familyName));
    if (context.gameRoot.isEmpty())
        return fail(QStringLiteral("没有指定启动器管理的游戏目录"));

    DownloadOptions options = context.downloadOptions;
    options.allowSourceSwitch = context.source.allowsSourceSwitch();
    const auto downloads = downloadFiles(build.files, context.gameRoot, context.download,
                                         context.source.preferred, context.progress, options);
    result->files = build.files.size();
    result->downloaded = downloads.downloaded;
    result->reused = downloads.reused;
    result->bytes = downloads.reusedBytes + downloads.downloadedBytes;
    result->downloadedBytes = downloads.downloadedBytes;
    result->switched = downloads.switched;
    result->downloadedOfficial = downloads.downloadedOfficial;
    result->downloadedBmclapi = downloads.downloadedBmclapi;
    result->local = downloads.local;
    result->paused = downloads.paused;
    result->recovered = downloads.recovered;
    result->sourceSummary = downloads.sourceSummary();
    result->fileOutcomes = downloads.files;
    result->failures = downloads.failures;
    if (!downloads.ok()) {
        if (downloads.paused > 0) {
            QStringList paused;
            for (const auto &file : downloads.files) {
                if (file.paused)
                    paused << QStringLiteral("%1（%2）").arg(file.label, file.relativePath);
            }
            return fail(QStringLiteral("%1 有 %2 个文件因锁定来源缺项暂停：%3。已通过校验的文件保留；"
                                       "可重试、为暂停文件选择经 SHA1 校验的本地补件，"
                                       "或仅为该文件临时改用另一来源；其他文件与之后的安装仍遵守%4锁定")
                            .arg(familyName)
                            .arg(downloads.paused)
                            .arg(paused.join(QStringLiteral("，")))
                            .arg(context.source.name()));
        }
        return fail(QStringLiteral("%1 有 %2 个文件未能安装：%3")
                        .arg(familyName)
                        .arg(downloads.failures.size())
                        .arg(downloads.failures.join(QStringLiteral("；"))));
    }

    // 依赖库全部通过校验后才写入加载器层；失败不会留下可被当成已安装的版本描述。
    const auto directory = build.versionDirectory;
    const auto target = directory + '/' + build.fullId + QStringLiteral(".json");
    bool reusedLayer = false;
    if (QFileInfo(target).isFile()) {
        QFile existing(target);
        if (existing.open(QIODevice::ReadOnly)) reusedLayer = existing.readAll() == build.layerBody;
    }
    if (!reusedLayer) {
        if (!QDir().mkpath(directory))
            return fail(QStringLiteral("无法建立加载器版本目录 %1").arg(directory));
        QSaveFile file(target);
        if (!file.open(QIODevice::WriteOnly) || file.write(build.layerBody) != build.layerBody.size()
            || !file.commit())
            return fail(QStringLiteral("无法写入加载器版本描述 %1：%2")
                            .arg(target, file.errorString()));
    }
    ++result->files;
    if (reusedLayer) ++result->reused;
    else ++result->downloaded;
    result->bytes += build.layerBody.size();
    result->versionDirectory = directory;
    result->notes << build.notes;
    result->notes << QStringLiteral("%1 %2 已安装到 %3")
                         .arg(familyName, build.build, directory);
    result->ok = true;
    if (error) error->clear();
    return true;
}
