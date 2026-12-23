#pragma once

#include "catalog.h"
#include "download.h"
#include "installerrun.h"
#include "loaderkind.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>
#include <functional>

struct InstallPlan;

QString loaderKindKey(LoaderKind kind);
QString loaderKindName(LoaderKind kind);
bool parseLoaderKind(const QString &key, LoaderKind *kind);

// 把 Maven 坐标 group:artifact:version[:classifier] 解析为仓库相对路径与下载地址。
// 加载器模块（Fabric/Quilt/Legacy Fabric）共用，避免各自推导路径。
bool loaderMavenArtifact(const QString &name, const QString &baseUrl, QString *path,
                         QUrl *url);

// 玩家选择的加载器：家族 + 具体构建；build 为空时由应用接口选用上游最新稳定版。
struct LoaderSelection {
    LoaderKind kind = LoaderKind::None;
    QString build;

    bool valid() const { return kind != LoaderKind::None; }
};

struct LoaderCatalogEntry {
    QString build;
    bool stable = false;
    int requiredJavaMajor = 0;
    bool recommended = false;
};

// 一种加载器对某个游戏版本可用的构建。loaded 表示上游取数成功；没有构建时
// error 说明为什么没有兼容发行版，界面据此解释而不是给出空列表。
struct LoaderCatalog {
    LoaderKind kind = LoaderKind::None;
    QString gameVersion;
    QString familyName;
    bool loaded = false;
    QString error;
    bool fromCache = false;
    QStringList notes;
    QVector<LoaderCatalogEntry> entries;

    const LoaderCatalogEntry *entry(const QString &build) const;
    const LoaderCatalogEntry *latestStable() const;
};

// 读取某种加载器对指定游戏版本的可用构建。Fabric 使用官方的
// meta.fabricmc.net/v2/versions/loader/<游戏版本>，Quilt 使用官方的
// meta.quiltmc.org/v3/versions/loader/<游戏版本>；取数失败时回落到缓存。
LoaderCatalog loadLoaderCatalog(LoaderKind kind, const QString &gameVersion,
                                const CatalogFetch &fetch, const CatalogCache &cache);

// Quilt 的分层安装适配器（src/quiltmeta.cpp）：读取 Quilt 官方 Meta 的发行版
// 列表、构建信息与安装配置，生成与 Fabric 相同的 LoaderBuild/InstallPlan。
// Quilt Meta 未收录该游戏版本或没有稳定版时保留选择并说明原因。
LoaderCatalog quiltLoaderCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                                 const CatalogCache &cache);

// LiteLoader 的历史发行适配器（src/liteloadermeta.cpp）：读取发布方发行清单
// versions.json（官方主机不可用时回落到文档列出的 BMCLAPI 镜像并注明），列出
// 每个游戏版本的 release / SNAPSHOT 构建；只支持到 1.12.2，使用旧启动参数、
// launchwrapper 与 --tweakClass。清单缺失或没有该游戏版本时保留选择并说明原因。
LoaderCatalog liteloaderCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                                const CatalogCache &cache);

// Legacy Fabric 的分层安装适配器（src/legacyfabricmeta.cpp）：只读取 Legacy Fabric
// 官方 Meta（meta.legacyfabric.net）的发行版列表、构建信息与安装配置，生成与
// Fabric 相同的 LoaderBuild/InstallPlan。加载器工件仍是 net.fabricmc:fabric-loader，
// 但映射必须来自 net.legacyfabric:intermediary；不会回落到现代 Fabric Meta。
LoaderCatalog legacyFabricLoaderCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                                        const CatalogCache &cache);

// 一个已解析的加载器构建：要写入的版本描述层、需要下载的加载器依赖库，以及
// 安装器类加载器（Forge）所需的官方安装器信息。不使用安装器的加载器 layer 非空。
struct LoaderBuild {
    LoaderKind kind = LoaderKind::None;
    QString gameVersion;
    QString build;
    QString mavenVersion;       // 安装器类加载器的 Maven 版本：1.20.1-47.4.32 或 21.1.209
    QString fullId;             // 完整版本标识，例如 fabric-loader-0.20.1-1.20.1
    QString versionDirectory;   // <gameRoot>/versions/<fullId>
    int requiredJavaMajor = 0;
    QJsonObject layer;          // 要写入 versions/<fullId>/<fullId>.json 的加载器层
    QByteArray layerBody;       // 层原文，用于复用判断与写入
    QVector<DownloadItem> files; // 加载器依赖库，路径相对 gameRoot
    QUrl installerUrl;          // 需要运行官方安装器的加载器使用
    QString installerSha1;
    qint64 installerSize = -1;
    QStringList notes;
    QString error;

    bool valid() const
    {
        return kind != LoaderKind::None && !fullId.isEmpty() && error.isEmpty();
    }
};

// 生成加载器安装清单：解析上游构建、列出层描述与依赖库、标记可复用内容，
// 并把加载器相关分类、大小与说明追加到 plan。不下载、不写文件。
bool buildLoaderPlan(const LoaderSelection &selection, const CatalogVersion &baseVersion,
                     const CatalogFetch &fetch, const CatalogCache &cache,
                     const QString &gameRoot, const QString &reuseRoot,
                     InstallPlan *plan, LoaderBuild *build, QString *error = nullptr);

// Quilt 的构建解析：读取 Quilt 官方 Meta 的构建信息与安装配置，生成对应的
// LoaderBuild 并把清单项追加到 plan。无匹配或配置不一致时说明原因。
bool resolveQuiltLoaderBuild(const LoaderSelection &selection, const CatalogVersion &baseVersion,
                             const CatalogFetch &fetch, const CatalogCache &cache,
                             const QString &gameRoot, const QString &reuseRoot,
                             InstallPlan *plan, LoaderBuild *build, QString *error = nullptr);

// LiteLoader 的构建解析：读取发行清单与对应原版版本描述，生成 launchwrapper
// 分层配置（原版 minecraftArguments + --tweakClass）与加载器/依赖库清单。
// 清单缺失、构建不存在、元数据不一致或依赖校验值取不到时说明原因，不写文件。
bool resolveLiteloaderBuild(const LoaderSelection &selection, const CatalogVersion &baseVersion,
                            const CatalogFetch &fetch, const CatalogCache &cache,
                            const QString &gameRoot, const QString &reuseRoot,
                            InstallPlan *plan, LoaderBuild *build, QString *error = nullptr);

// Legacy Fabric 的构建解析：核对官方 profile 的 inheritsFrom、主类、加载器与
// Legacy 映射坐标、官方 Maven 来源与校验值，再交给共享的分层安装路径。
bool resolveLegacyFabricLoaderBuild(const LoaderSelection &selection,
                                    const CatalogVersion &baseVersion, const CatalogFetch &fetch,
                                    const CatalogCache &cache, const QString &gameRoot,
                                    const QString &reuseRoot, InstallPlan *plan,
                                    LoaderBuild *build, QString *error = nullptr);

struct LoaderInstallContext {
    CatalogFetch fetch;
    DownloadFetch download;
    // 工单 09/10：加载器依赖库与安装器下载遵守下载来源策略（锁定来源缺项时暂停，
    // 玩家可为单个文件提供经校验的本地补件或授权临时换源；其他文件保持锁定）。
    DownloadSourcePolicy source;
    DownloadOptions downloadOptions;
    QString gameRoot;
    QString stagingRoot;    // 安装器类加载器使用的隔离暂存目录
    QString javaRoot;
    QString javaExecutable;
    int javaMajor = 0;      // 已选中运行时的实际主版本；0 时由安装器检查可执行文件
    std::function<void(const DownloadProgress &)> progress;
    // 安装器类加载器的进程与官方签名验证接缝；为空时使用真实实现。
    ForgeInstallerRunner runInstaller;
    InstallerSignatureVerifier verifyInstallerSignature;
    // 安装器类加载器（Forge）的文本阶段回调；Fabric 依赖库下载使用 progress。
    std::function<void(const QString &)> phase;
    // 测试接缝：留空时运行真实官方安装器进程。
    ForgeInstallerRunner forgeRunner;
    // 29 的 Forge 安装入口测试经 forgeInstaller 注入；与上面两个接缝等价。
    ForgeInstallerRunner forgeInstaller;
};

struct LoaderInstallResult {
    bool ok = false;
    QString error;
    QString versionDirectory;
    LoaderBuild build;
    QStringList failures;
    QStringList notes;
    QString installerOutput;
    int installerExitCode = -1;
    int files = 0;
    int downloaded = 0;
    int reused = 0;
    qint64 bytes = 0;
    qint64 downloadedBytes = 0;
    // 加载器依赖库的逐文件来源，供安装结果汇总实际来源与换源文件。
    int switched = 0;
    int downloadedOfficial = 0;
    int downloadedBmclapi = 0;
    int local = 0;
    int paused = 0;
    int recovered = 0;
    QString sourceSummary;
    QVector<DownloadFileOutcome> fileOutcomes;
};

// 安装已解析的加载器构建。适用于分层加载器（layer 非空且不使用安装器）：
// 先下载并校验依赖库，全部成功后才写入加载器版本描述层；失败时不会留下
// 可被当成已安装的层。安装器类加载器由各自模块的 install*LoaderBuild 处理。
bool installLoaderBuild(const LoaderBuild &build, const LoaderInstallContext &context,
                        LoaderInstallResult *result, QString *error = nullptr);

// 加载器元数据（Meta/Maven 目录、构建与配置描述、安装器校验值）的来源分类。
// 这些内容不在 BMCLAPI 镜像范围内：锁定 BMCLAPI 时按工单 09 的规则暂停并说明，
// 不向官方来源静默发出请求；只有玩家明确授权才为元数据临时改用官方来源。
QString loaderMetadataCategory(const QUrl &url);

// 用下载来源策略包装加载器元数据取数：锁定来源不提供该类内容时拦下并说明，
// 自动模式与锁定官方源照常取数；gated 置位表示失败来自来源锁定而非网络错误。
CatalogFetch policyLoaderFetch(const CatalogFetch &fetch, const DownloadSourcePolicy &policy,
                               bool allowMetadataSourceSwitch, bool *gated = nullptr,
                               QString *gateError = nullptr);

// 其他加载器模块的显式入口。它们由对应工单的源文件实现，并接入上面的分派；
// 未接入时调用方会得到说明性错误，不会静默按原版启动。
LoaderCatalog forgeLoaderCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                                 const CatalogCache &cache);
bool resolveForgeLoaderBuild(const LoaderSelection &selection, const CatalogVersion &baseVersion,
                             const CatalogFetch &fetch, const CatalogCache &cache,
                             const QString &gameRoot, const QString &reuseRoot,
                             InstallPlan *plan, LoaderBuild *build, QString *error = nullptr);

// NeoForge 的官方 Maven 入口（src/neoforgemeta.cpp 与 src/neoforgeinstall.cpp）：
// 1.20.1 使用 net.neoforged:forge（1.20.1-47.1.x），1.20.2 及以后使用
// net.neoforged:neoforge（版本号前两段对应 Minecraft 次版本与补丁版本）。
// 与 Forge 共用安装器暂存、产物核对与发布流程，但主机、版本配对与 Java 要求各自核对，
// 不会把 Forge 的构建或安装器当成 NeoForge。
LoaderCatalog neoforgeLoaderCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                                    const CatalogCache &cache);
bool resolveNeoForgeLoaderBuild(const LoaderSelection &selection, const CatalogVersion &baseVersion,
                                const CatalogFetch &fetch, const CatalogCache &cache,
                                const QString &gameRoot, const QString &reuseRoot,
                                InstallPlan *plan, LoaderBuild *build, QString *error = nullptr);

// 安装器类加载器入口：按 build.kind 分派到 Forge 或 NeoForge 安装器流程。
bool installForgeLoaderBuild(const LoaderBuild &build, const LoaderInstallContext &context,
                             LoaderInstallResult *result, QString *error = nullptr);
