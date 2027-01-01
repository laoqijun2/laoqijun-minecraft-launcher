#pragma once

#include "catalog.h"
#include "download.h"
#include "forgeinstall.h"
#include "gameruntime.h"
#include "java.h"
#include "loader.h"
#include "optifinecompat.h"
#include "optifineprocess.h"

#include <QByteArray>
#include <QFuture>
#include "i18n.h"
#include <QMutex>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>
#include <memory>

// 安装界面与自动化测试共用的配置。fetch 读取版本描述与资源索引（带缓存），
// download 下载文件；gameRoot 是启动器管理的游戏根目录，现有游戏目录只读复用。
struct InstallSetup {
    CatalogFetch fetch;
    DownloadFetch download;
    DownloadSourcePolicy source;  // 自动换源或锁定单个来源
    QString gameRoot;
    QString javaRoot;
    QString systemJava;  // 本机已有的可复用 Java（可执行文件或运行时目录）
    // Forge 官方安装器的运行接缝；界面测试注入可控安装器，真实启动器留空使用进程实现。
    ForgeInstallerRunner forgeInstaller;

    bool canInstall() const { return static_cast<bool>(download) && !gameRoot.isEmpty(); }
};

struct InstallCategory {
    QString name;
    int count = 0;
    qint64 bytes = 0;
    int reusable = 0;
    qint64 reusableBytes = 0;
};

// 锁定来源无法提供安装所需的元数据（版本描述、资源索引或 Java 运行时清单）时，
// 安装在此暂停：清单保留已经确认的信息，并列出锁定来源、失败原因与可执行动作，
// 不猜测缺失的版本内容，也不向未授权来源发出请求。
struct InstallGate {
    bool active = false;
    QString category;
    DownloadSource locked = DownloadSource::Official;
    DownloadSource alternative = DownloadSource::BmclApi;
    QString attemptedUrl;
    QString error;
    QStringList recovery;
};

// 安装清单：确认安装前列出的全部文件与可复用内容（只读取，不写游戏文件）。
struct InstallPlan {
    bool loaded = false;
    QString error;
    QString versionId;
    QString versionType;
    QString versionDirectory;
    int javaMajor = 0;
    QString javaComponent;
    // 游戏运行架构：Java、依赖库与原生库都按它准备（见 ADR 0002）。
    QString gameArchitecture;
    bool translated = false;
    QString runtimeChoice;  // 原生 / 兼容库 / 转译 / 不可用
    QStringList runtimeNotes;
    QVector<InstallCategory> categories;
    QVector<DownloadItem> files;
    qint64 totalBytes = 0;
    qint64 reusableBytes = 0;
    int reusableFiles = 0;
    int unknownSizes = 0;
    qint64 downloadBytes() const
    {
        return totalBytes > reusableBytes ? totalBytes - reusableBytes : 0;
    }
    QStringList notes;

    // 版本描述与资源索引原文：安装时写入目标目录，不属于下载项。
    QByteArray versionBody;
    QByteArray indexBody;
    QString assetIndexId;
    QString clientPath;
    InstallGate gate;

    const InstallCategory *category(const QString &name) const;
};

// 安装开始前并行预取的元数据（版本描述、Java 运行时清单等无依赖请求）。
// 预取命中时 buildInstallPlan 不再重复向来源请求版本描述；缺省为空时保持原行为。
struct InstallMetadataPrefetch {
    bool hasVersion = false;
    DownloadMetadata version;
    bool hasJavaManifest = false;
    DownloadMetadata javaManifest;
};

// 读取版本描述与资源索引，列出全部安装项。来源缺项时返回 false 并说明原因；
// 不写入 gameRoot，也不改动现有实例。prefetch 非空时使用其中已预取的版本描述。
bool buildInstallPlan(const CatalogVersion &version, const CatalogFetch &fetch,
                      const CatalogCache &cache, const DownloadSourcePolicy &source,
                      const QString &gameRoot, const QString &reuseRoot, InstallPlan *plan,
                      QString *error = nullptr,
                      const RuntimeEnvironment &environment = RuntimeEnvironment::detected(),
                      bool allowMetadataSourceSwitch = false,
                      const InstallMetadataPrefetch *prefetch = nullptr);

// 后台安装的进度快照：工作线程更新，界面用定时器读取，不需要跨线程信号。
class InstallProgressState {
public:
    void update(const DownloadProgress &progress);
    // 阶段是结构化状态：优先保存稳定键消息（读取时按当前语言渲染）；
    // 子模块回调传入的已渲染文本用 Message::raw 原样直通，不参与错误分类/取消判断。
    void setPhase(const QString &phase);
    void setPhase(const i18n::Message &phase);
    DownloadProgress progress() const;
    QString phase() const;
    i18n::Message phaseMessage() const;

private:
    mutable QMutex mutex;
    DownloadProgress data;
    i18n::Message phaseData;
};

// 安装完成后需要由调用方放入某个实例的模组文件（目前只有 Forge+OptiFine 组合）。
// sourcePath 是任务管理缓存中已核对的官方安装包；不覆盖已有不同内容或其他 OptiFine 模组。
struct ModFilePlacement {
    QString sourcePath;
    QString fileName;
    QString sha1;
    qint64 size = -1;
};

struct InstallResult {
    bool ok = false;
    bool cancelled = false;  // 安装被取消（不视为失败；保留 .part/.part.meta 与已完成内容，可续传）
    QString error;
    i18n::Message errorMessage;   // 稳定键消息；外部/子模块文本用 Message::raw 原样直通
    QStringList failures;
    QString sourceKey;
    QString sourceName;
    QString sourceModeKey;         // auto / official-only / bmclapi-only
    QString sourceModeName;        // 自动（首选官方源）/ 仅官方源 / 仅 BMCLAPI
    int switched = 0;              // 实际来源与首选来源不同的文件数
    int local = 0;                 // 由本地补件补齐的文件数
    int paused = 0;                // 锁定来源缺项、等待玩家处理的文件数
    QStringList pausedFiles;       // 暂停文件的名称，供界面列出
    QVector<i18n::Message> pausedFileMessages;
    bool gated = false;            // 元数据被锁定来源卡住，等待玩家选择
    InstallGate gate;
    int downloadedOfficial = 0;
    int downloadedBmclapi = 0;
    QString sourceSummary;         // 实际来源摘要，供界面显示
    QStringList switchedFiles;     // 换源文件的「名称→来源」
    QVector<DownloadFileOutcome> fileOutcomes;  // 每个文件的最终来源与结果
    QString versionId;
    QString versionDirectory;
    int files = 0;
    int downloaded = 0;
    int reused = 0;
    int recovered = 0;             // 上次中断留下的内容经校验后生效或恢复的文件数
    qint64 bytes = 0;
    qint64 downloadedBytes = 0;
    InstallPlan plan;
    // 选定的模组加载器与实际安装结果；loaderInstalled 为 false 时不得当作加载器实例启动。
    LoaderSelection loader;
    LoaderBuild loaderBuild;
    bool loaderInstalled = false;
    int loaderFiles = 0;
    JavaRuntime java;
    QString gameArchitecture;
    bool translated = false;
    bool javaReused = false;
    bool javaDownloaded = false;
    QString javaComponent;
    QStringList notes;
    QVector<i18n::Message> noteMessages;
    // 失败时可直接展示给玩家的恢复操作：已校验内容的复用、重试方式、
    // 以及原有实例与存档未受影响。界面与命令行共用同一份文本。
    QStringList recoveryActions;
    QVector<i18n::Message> recoveryActionMessages;
    QString recoverySummary() const;
    // OptiFine：独立安装或 Forge 组合安装的实际结果；optiFineInstalled 为 false 时
    // 不得把本次安装当作 OptiFine 已生效。
    bool optiFineInstalled = false;
    bool optiFineStandalone = false;
    QString optiFineBuild;
    QString optiFineFullId;
    QString optiFineVersionDirectory;
    QString optiFineModSource;    // 任务管理的缓存中已核对的 OptiFine 库
    QString optiFineModFileName;
    bool optiFineModPlaced = false;
    QString optiFineModPath;
    QString optiFinePackageSha1;
    qint64 optiFinePackageBytes = -1;
    // 仍未放入实例模组目录的组合安装产物；GUI 在建立/选中实例后据此放置。
    QVector<ModFilePlacement> modPlacements;
};

struct InstallRequest {
    CatalogVersion version;
    CatalogCache cache;
    CatalogFetch fetch;
    DownloadFetch download;
    DownloadOptions downloadOptions;
    // 协作式取消令牌；空表示不可取消。取消时尽快返回 cancelled=true，
    // 保留断点与已完成内容；在途元数据与文件请求会被 abort。
    DownloadCancelPtr cancel;
    DownloadSourcePolicy source;
    // 玩家已明确授权：仅为该次安装/预览所需的整组元数据（版本描述/资源索引/Java 清单/
    // 加载器元数据）临时改用另一来源；一次授权同时放开这组元数据，文件下载仍遵守
    // source 的锁定设置，文件内容仍只对玩家选定的文件临时换源。
    bool allowMetadataSourceSwitch = false;
    QString gameRoot;
    QString reuseRoot;
    QString javaRoot;
    QString systemJava;
    // 平台能力与兼容库：默认探测本机，测试注入 ARM64 模拟能力。
    RuntimeEnvironment runtime = RuntimeEnvironment::detected();
    bool installJava = true;
    bool allowJavaDownload = true;
    // 空选择表示只安装原版；非空时在原版安装完成后安装该加载器。
    LoaderSelection loader;
    // 安装器类加载器（Forge/NeoForge）的运行接缝；为空时运行真实的安装器进程。
    // 自动化测试注入自己的实现，统一入口也能覆盖安装器失败与重试。
    ForgeInstallerRunner installerRunner;
    // 安装器官方分离签名的验证接缝；为空时用内置 GnuPG 实现。
    InstallerSignatureVerifier installerSignatureVerifier;
    // OptiFine：独立安装或与 Forge 组合安装。兼容性在写入任何文件前核对。
    OptiFineSelection optifine;
    // Forge+OptiFine 组合放置模组的目标目录（通常是实例的 mods/）；为空时只把已核对
    // 的官方安装包缓存到任务管理目录，由实例创建后放置。
    QString modsDirectory;
    // 测试接缝：留空时使用真实的 Forge 安装器与 OptiFine 安装器进程。
    ForgeInstallerRunner forgeInstaller;
    OptiFineInstallerRunner optifineInstaller;
};

// 完整安装：读清单 → 写入版本描述与资源索引 → 下载并校验客户端、依赖库、原生库、
// 资源与日志配置 → 复用或准备 Java 运行时。失败时不会把安装结果标成成功，
// 已校验的文件保留供重试复用。
QFuture<InstallResult> installVersion(const InstallRequest &request,
                                      std::shared_ptr<InstallProgressState> progress = {});
