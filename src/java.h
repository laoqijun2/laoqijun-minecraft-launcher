#pragma once

#include "download.h"

#include <QByteArray>
#include <QFuture>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>
#include <functional>

namespace i18n { class Message; }

// Mojang 发布的 Java 运行时清单（all.json）。与游戏文件分开获取，运行环境与游戏版本
// 相互独立：游戏声明主版本与组件，这里只负责选出符合本机平台的运行时。
QString javaRuntimesUrl();

// 平台键把本机系统与架构映射到 all.json 的顶层键。
// 官方未提供的组合返回空字符串：例如 Linux ARM64 没有原生运行时（见工单 19）。
QString javaPlatformKey(const QString &platform, const QString &architecture,
                        QString *error = nullptr);

// 从运行时版本名解析 Java 主版本："17.0.21.1-1" -> 17，"1.8.0_202" -> 8，"8u202" -> 8。
int javaMajorFromVersion(const QString &version);

struct JavaRuntimeEntry {
    QString component;   // java-runtime-gamma
    QString platformKey; // linux / mac-os-arm64 / windows-x64 ...
    QString version;     // 17.0.21.1-1
    int major = 0;
    QUrl manifestUrl;
    qint64 manifestSize = -1;
    QString manifestSha1;
    bool available = true;

    bool isValid() const { return !component.isEmpty() && manifestUrl.isValid(); }
};

// 解析 all.json 中某个平台键下的运行时条目。平台键不存在或没有条目时返回空列表并说明原因。
QVector<JavaRuntimeEntry> parseJavaRuntimes(const QByteArray &allJson, const QString &platformKey,
                                            QString *error = nullptr);

// 选择运行时：游戏声明的 component 且主版本匹配时优先使用它；否则按主版本取可用条目。
// 找不到时返回 false 并说明缺少的组合。
bool chooseJavaRuntime(const QVector<JavaRuntimeEntry> &entries, const QString &component,
                       int major, JavaRuntimeEntry *chosen, QString *error = nullptr);

// 一个可用的 Java 运行时：可执行文件、主版本、架构与来源（启动器管理或本机自带）。
struct JavaRuntime {
    QString component;
    int major = 0;
    QString version;
    // 生效架构：优先取 release 的 OS_ARCH，缺失时从可执行文件头（ELF/PE/Mach-O）
    // 识别。空表示两处都无法识别，界面按「架构未核验」显示，不当作已核对。
    QString architecture;
    QString architectureSource;  // release / executable；空表示无法识别
    QString directory;
    QString executable;
    QString source;  // managed / system

    bool isValid() const { return !executable.isEmpty() && major > 0; }
};

// 读取一个 Java 可执行文件或运行时目录（release 文件里的 JAVA_VERSION 与 OS_ARCH）。
JavaRuntime inspectJava(const QString &path, QString *error = nullptr,
                        i18n::Message *errorMessage = nullptr);

// 从可执行文件的平台元数据识别处理器架构：ELF（Linux）、PE（Windows）、Mach-O
// （macOS）。release 文件没有 OS_ARCH 时使用（Mojang 的官方 Java 17 Linux 运行时
// 就没有该行）。无法识别时返回空字符串，表示架构未核验。
QString executableArchitecture(const QString &executable);

// Java 8 游戏要求 Java 8 本身；16 及以上的游戏也接受更新的运行时（与现有检查一致）。
bool javaSatisfies(const JavaRuntime &runtime, int requiredMajor);

// 一个游戏版本对 Java 运行时的要求：版本描述声明的组件与主版本，以及游戏运行架构。
// 玩家为实例手动指定的运行时必须同时满足这两项才能生效。
struct JavaRequirement {
    int major = 0;
    QString component;    // 游戏声明的运行时组件，例如 java-runtime-gamma
    // 游戏运行架构（游戏进程使用的架构），默认本机架构；ARM64 上整套转译启动时
    // 由运行架构选择提供（工单 19）。空表示无法确定，此时只核对主版本。
    QString architecture;
    // 主版本是否来自版本描述的 javaVersion 声明。false 表示需要旧版兜底依据
    // （工单 14 的 legacy::javaFallback）；界面据此提示「未声明，按兜底依据处理」。
    bool declared = true;
    QString basis;  // 要求来自哪里，例如「版本描述 javaVersion」
};

// 从版本目录里的版本描述读取 Java 要求。版本描述缺失、无法解析或没有
// javaVersion.majorVersion 声明时返回 false，并说明原因；2013 年那批旧格式版本
// 由工单 14 的 Java 8 兜底依据处理，此时返回 true 且 declared=false。
// 默认按本机架构核对；显式指定游戏运行架构时使用带 architecture 参数的重载。
// 旧版格式的 Java 8 兜底依据由工单 14 提供（legacy::javaFallback），合并后由
// 集成时在该函数的未声明分支调用，07 不自行猜测旧版本要求。
bool readJavaRequirement(const QString &versionDirectory, JavaRequirement *requirement,
                         QString *error = nullptr);
bool readJavaRequirement(const QString &versionDirectory, const QString &gameArchitecture,
                         JavaRequirement *requirement, QString *error = nullptr);

// 手动指定的运行时为什么不能用于这个游戏版本。
enum class JavaProblem {
    None,
    Missing,              // 可执行文件或 release 信息已不存在
    Unreadable,           // 存在但无法识别版本
    VersionMismatch,      // 主版本不满足游戏声明
    ArchitectureMismatch, // 运行时架构与本机不一致
};

struct JavaVerification {
    bool ok = false;
    JavaRuntime runtime;  // 文件可识别时返回实际版本与架构，即使不满足要求
    JavaProblem problem = JavaProblem::None;
    QString message;      // 给玩家看的具体问题
    // 架构是否真的核对过：release 与可执行文件都无法识别架构时为 false，
    // 界面必须显示「架构未核验」，不能按已核验处理。
    bool architectureVerified = false;

    bool isValid() const { return ok; }
};

// 校验玩家手动选择的运行时：识别实际版本与架构，并按与文件检查相同的规则
// （Java 8 精确、16+ 接受更新版本、架构必须一致）核对游戏版本的要求。
JavaVerification verifyJavaRuntime(const QString &path, const JavaRequirement &requirement);

// 列出可用于该要求的运行时：先按给定候选路径（例如本轮检查的 Java），再扫描
// 启动器管理的目录（javaRoot）。只保留通过同一套版本与架构核对的项，按可执行
// 文件去重；没有兼容项时返回空列表。
QVector<JavaRuntime> compatibleJavaRuntimes(const QString &javaRoot,
                                            const QStringList &candidates,
                                            const JavaRequirement &requirement);

// 运行时的玩家可读说明，例如 "Java 17.0.21.1（x86_64，启动器管理）"。
QString describeJavaRuntime(const JavaRuntime &runtime);

// 在启动器管理的 Java 目录中查找已准备且满足主版本的运行时；没有时返回无效值。
JavaRuntime findManagedJava(const QString &javaRoot, const QString &component, int major);

// 启动器管理的 Java 运行时默认目录与游戏文件默认目录。
QString defaultJavaRoot();
QString defaultGameRoot();

struct JavaInstallRequest {
    JavaRuntimeEntry runtime;
    QString javaRoot;  // 运行时安装到 <javaRoot>/<component>-<platformKey>/
    DownloadSourcePolicy source;  // 自动换源或锁定单个来源
    DownloadFetch fetch;
    QByteArray manifestBody;  // 已有清单内容时可跳过取数
    // 玩家已明确授权：仅为 Java 运行时清单临时改用另一来源；文件仍遵守锁定。
    bool allowMetadataSourceSwitch = false;
    // 下载档位/限速/取消与全局连接预算由调用方传入；取消保留断点，cancelled 为真。
    DownloadOptions downloadOptions;
};

struct JavaInstallResult {
    QString error;
    bool cancelled = false;  // 被取消（不视为失败；保留断点，再次安装可续传）
    JavaRuntime runtime;
    bool reused = false;
    int files = 0;
    int downloaded = 0;
    int localReused = 0;
    qint64 bytes = 0;
    qint64 downloadedBytes = 0;
    int local = 0;
    int paused = 0;  // 锁定来源缺项的 Java 文件数
    QVector<DownloadFileOutcome> fileOutcomes;
    bool gated = false;  // 锁定来源未能提供运行时清单
    QString gateCategory;
    QString gateError;
    QStringList gateRecovery;
    QStringList notes;

    bool ok() const { return error.isEmpty() && runtime.isValid(); }
};

// 下载并准备一个运行时：先复用已安装且校验通过的运行时，否则按清单下载原始文件、
// 建立目录与符号链接并恢复可执行位。progress 只报告文件下载阶段。
QFuture<JavaInstallResult> installJavaRuntime(
    const JavaInstallRequest &request,
    const std::function<void(const DownloadProgress &)> &progress = {});
