#pragma once

#include "download.h"
#include "install.h"
#include "optifinemeta.h"
#include "optifineprocess.h"

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>
#include <functional>

// 一个可自动获取官方 OptiFine 安装包的固定来源。默认没有登记任何来源：
// OptiFine 官方下载需要经过发布方页面，版权说明又禁止未经许可的公开再分发，
// 因此只有调用方在拿到发布方明确许可后登记了地址、SHA1 与大小，才自动获取。
struct OptiFineAutoSource {
    QUrl url;
    QString sha1;        // 40 位十六进制；运行安装器前必须核对
    qint64 size = -1;    // 必须给出：既用于校验，也在清单里显示待下载量
    QString publisher;   // 发布方或许可依据说明；必须登记，空值会被拒绝

    bool isEmpty() const
    {
        return url.isEmpty() && sha1.trimmed().isEmpty() && size < 0
            && publisher.trimmed().isEmpty();
    }
};

// 来源必须是 HTTPS、指向所选发行的官方文件名，并带有完整的 SHA1 与大小。
bool validateOptiFineAutoSource(const OptiFineAutoSource &source, const OptiFineBuild &build,
                                QString *error = nullptr);

// 安装前对安装包本身的检查结果：只读，不执行安装包，不写任何文件。
struct OptiFinePackage {
    QString path;
    qint64 size = -1;
    QString sha1;
    QString optiFineVersion;   // 内嵌版本，例如 OptiFine_1.20.1_HD_U_I6
    QString gameVersion;       // 内嵌版本对应的游戏版本
    QString build;             // 内嵌版本去掉游戏版本后的构建标识，例如 HD_U_I6
    QString fullId;            // 例如 1.20.1-OptiFine_HD_U_I6
    QString manifestMainClass; // 官方清单 Main-Class，例如 optifine.InstallerFrame
    QString installerClass;    // 无界面运行使用的入口类，例如 optifine.Installer
    QString launchwrapperVersion; // launchwrapper-of.txt，例如 2.3
    int patchEntries = 0;      // patch/ 下的 .xdelta 补丁数
    // 官方 JAR 也带有 Forge 模组入口：META-INF/mods.toml（modLoader javafml、modId optifine）、
    // ITransformationService 服务声明与清单里的 OptiFineForgeTweaker。组合安装时
    // 据此确认这份安装包能被 Forge 作为模组加载；独立安装不依赖这些条目。
    bool forgeMod = false;
    QString forgeModLoader;    // META-INF/mods.toml 里的 modLoader，例如 javafml
    bool supported = false;
    QString error;
    QStringList issues;
};

// 检查本地文件是否是受支持格式的官方 OptiFine 安装包，并读出内嵌版本与元数据。
// 文件不存在、损坏、不是 JAR、缺少安装器结构或版本标记时返回 false 并说明原因。
bool inspectOptiFinePackage(const QString &packagePath, OptiFinePackage *package,
                            QString *error = nullptr);

// 核对安装包是否正好是已确认的发行版：游戏版本与构建标识都必须一致。
// 选错游戏版本或 OptiFine 构建时在写入/执行前拒绝，并说明实际版本。
bool optiFinePackageMatches(const OptiFinePackage &package, const OptiFineBuild &expected,
                            QString *error = nullptr);

struct OptiFinePlanRequest {
    QString gameRoot;               // 启动器管理的游戏目录；原版游戏需已准备好
    OptiFineBuild build;            // 已选中的兼容发行版
    OptiFineAutoSource autoSource;  // 为空表示没有可自动获取的许可来源
    QString cacheDirectory;         // 留空时使用 <gameRoot>/.launcher/cache
    QString stagingRoot;            // 留空时使用 <gameRoot>/.launcher/optifine-staging/<fullId>
};

// 安装清单：确认前展示对应的游戏、OptiFine 版本、Java 与待下载量，不写游戏文件。
struct OptiFineInstallPlan {
    bool loaded = false;
    QString error;
    QString gameVersion;
    OptiFineBuild build;
    QString optiFineVersion;   // OptiFine_1.20.1_HD_U_I6
    QString fullId;            // 1.20.1-OptiFine_HD_U_I6
    QString gameRoot;
    QString stagingDirectory;
    QString cacheDirectory;
    int requiredJavaMajor = 0;
    QString javaComponent;
    QString javaText;          // 例如「Java 17（java-runtime-gamma）」
    qint64 packageBytes = -1;  // 安装包大小；手动取得前未知
    qint64 downloadBytes = 0;  // 启动器需要下载的字节数
    qint64 reusableBytes = 0;  // 原版文件与已缓存安装包可复用的字节数
    qint64 totalBytes = 0;
    bool manualPackageRequired = false; // 需玩家从官网取得安装包
    bool automaticAvailable = false;
    bool packageCached = false;
    QString packagePath;       // 缓存中已核对可用的安装包；没有则为空
    OptiFineAutoSource autoSource;
    QUrl officialDownloadsUrl; // 无法自动取得时引导访问的官方下载页
    QString guidance;          // 面向玩家的取得方式说明
    QVector<InstallCategory> categories;
    QStringList notes;
};

// 生成 OptiFine 独立安装计划：核对原版版本与客户端文件、确定 Java 要求、计算待下载量，
// 并决定自动获取还是引导玩家前往官网。不下载、不运行安装器、不写游戏文件。
bool buildOptiFineInstallPlan(const OptiFinePlanRequest &request, OptiFineInstallPlan *plan,
                              QString *error = nullptr);

OptiFineInstallerRunner optiFineProcessRunner();

struct OptiFineInstallSetup {
    QString javaExecutable;  // 运行安装器并满足游戏要求的 Java
    QString packagePath;     // 玩家从官网取得的本地安装包；自动获取时留空
    DownloadFetch download;  // 自动获取安装包时使用；本地安装包不需要
    OptiFineInstallerRunner runInstaller; // 留空时使用 optiFineProcessRunner()
    std::function<void(const QString &)> progress; // 阶段文字回调，可为空
};

struct OptiFineInstallResult {
    bool ok = false;
    QString error;
    QString gameVersion;
    QString optiFineVersion;
    QString fullId;
    QString versionDirectory;
    QString stagingDirectory;
    QString packagePath;       // 本次使用的原始安装包（本地或缓存）
    QString packageSha1;
    qint64 packageBytes = -1;
    bool downloaded = false;
    bool reusedPackage = false;
    QStringList notes;
    QStringList issues;
    QByteArray installerOutput;
    int installerExitCode = -1;
    QStringList generatedFiles; // 相对 gameRoot 的新增/替换产物
};

// 已解析并核对的原始安装包：玩家选择的本地文件优先，否则只使用清单登记的许可来源。
struct OptiFinePackageResolution {
    OptiFinePackage package;
    QString sourcePath;        // 原始本地文件或缓存中的安装包
    bool downloaded = false;
    bool reused = false;
    QStringList issues;
};

// 按清单解析本次要使用的原始官方安装包：本地文件优先；否则从已登记的许可来源
// 获取并核对缓存。不会运行安装器，也不会写游戏目录（自动来源只写任务管理的缓存）。
bool resolveOptiFinePackage(const OptiFineInstallPlan &plan, const OptiFineInstallSetup &setup,
                            OptiFinePackageResolution *resolved, QString *error = nullptr);

// 把已核对的官方安装包复制到任务管理的缓存目录（<cache>/optifine/<文件名>），
// 供组合安装后放入实例模组目录与重试复用。只写这份任务管理的缓存，不碰实例。
bool cacheOptiFinePackage(const QString &sourceJar, const QString &sha1, qint64 size,
                          const QString &cacheDirectory, const QString &fileName,
                          QString *cachedPath = nullptr, QString *error = nullptr);

// 把已核对的官方安装包以 Forge 模组形式放入实例的模组目录。官方 JAR 自带
// META-INF/mods.toml 与 ITransformationService，Forge 直接从 mods/ 加载它；
// 这与独立安装运行 optifine.Installer 是两条不同的正式接入方式。
// 只新增/复用这一个文件：已有不同内容的同名文件或另一个 OptiFine 安装包时
// 在写入前停止，不覆盖、不删除现有模组与存档；成功后核对写入内容与 SHA1。
bool placeOptiFineMod(const QString &sourceJar, const QString &sha1, qint64 size,
                      const QString &modsDirectory, const QString &fileName,
                      QString *placedPath = nullptr, QString *error = nullptr);

// Forge + OptiFine 组合安装请求：在 Forge 已安装、原版 1.20.1 文件可用之后使用。
// 先用官方安装器（隔离运行）生成已打补丁的 OptiFine 库，再把该库作为 Forge 模组
// 放入实例 mods/。实测把下载到的安装器包直接放进 mods/ 时，Forge 会把它排除出模组
// 扫描且补丁缺少已打补丁的基类（见 docs/evidence/28-optifine-combinations.md）；
// 官方安装器产出的 OptiFine 库才带齐 Forge 需要的已补丁资源，OptiFine 界面与 Forge 同时生效。
struct OptiFineForgeInstallRequest {
    QString gameRoot;
    QString modsDirectory;     // 目标实例的模组目录；为空时只缓存，由实例创建后放置
    QString javaExecutable;    // 运行 OptiFine 安装器并满足游戏要求的 Java
    QString loaderName;        // 组合使用的 Forge 兼容加载器名；空表示 Forge
    OptiFineBuild build;
    OptiFineAutoSource autoSource;
    QString cacheDirectory;
    QString packagePath;       // 玩家从官网取得的本地安装包；自动来源时留空
    DownloadFetch download;
    OptiFineInstallerRunner runInstaller;  // 测试接缝；留空时运行真实官方安装器
    std::function<void(const QString &)> progress;
};

struct OptiFineForgeInstallResult {
    bool ok = false;
    QString error;
    QString gameVersion;
    QString build;
    QString fullId;            // 例如 1.20.1-OptiFine_HD_U_I6
    QString versionDirectory;  // 官方安装器生成的独立 OptiFine 版本目录（组合不启动它）
    QString installerPackagePath; // 本次使用的原始官方安装包
    QString installerPackageSha1;
    QString libraryPath;       // 官方安装器生成的 OptiFine 库（已打补丁）
    QString packagePath;       // 任务管理的缓存中已核对的 OptiFine 库（组合模组来源）
    QString packageSha1;       // 该 OptiFine 库的 SHA1
    qint64 packageBytes = -1;
    bool downloaded = false;   // 原始安装包是否从许可来源下载
    bool reusedPackage = false;
    bool placed = false;       // 是否已把 OptiFine 库放入模组目录
    QString modPath;           // 放入模组目录后的路径；未放置时为缓存路径
    QString fileName;          // 放入模组目录的文件名，例如 OptiFine-1.20.1_HD_U_I6.jar
    QStringList notes;
    QStringList issues;
    QStringList generatedFiles;
};

// 组合安装 OptiFine（Forge）：核对原版/Java 要求、解析并核对安装包、隔离运行官方
// 安装器生成 OptiFine 库，核对 Forge 模组入口后缓存并按请求放入实例模组目录。
// 任何一步失败都不改动已有实例；成功后原实例的存档、配置与其他模组保持不变。
bool installOptiFineForForge(const OptiFineForgeInstallRequest &request,
                             OptiFineForgeInstallResult *result, QString *error = nullptr);

// 按已确认的清单安装：自动下载（仅当清单带许可来源）或使用玩家选择的本地安装包；
// 先检查安装包类型、版本与 Java，再把原始安装包放进隔离目录，用官方安装器安装；
// 核对全部产物后才发布到游戏目录。任何一步失败都不改动已有实例与存档。
bool installOptiFine(const OptiFineInstallPlan &plan, const OptiFineInstallSetup &setup,
                     OptiFineInstallResult *result, QString *error = nullptr);

// 检查一个 OptiFine 版本目录是否完整可用（描述、复制的客户端、OptiFine 库与
// launchwrapper 库都在，且没有未完成的发布标记）。供启动前检查与测试使用。
bool optiFineProfileReady(const QString &gameRoot, const QString &fullId,
                          QStringList *issues = nullptr, QString *error = nullptr);

// 隔离路径：官方安装器在 Linux 上写 <user.home>/.minecraft，在 macOS 上写
// <user.home>/Library/Application Support/minecraft，在 Windows 上优先写
// %APPDATA%/.minecraft。两者都指向任务管理的暂存目录，不碰玩家的真实目录。
QString optiFineIsolatedUserHome(const QString &stagingRoot);
QString optiFineIsolatedMinecraftDirectory(const QString &stagingRoot);
QString defaultOptiFineStagingRoot(const QString &gameRoot, const QString &fullId);
