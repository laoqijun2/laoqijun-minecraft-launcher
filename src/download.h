#pragma once

#include "i18n.h"

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>

// 下载源。官方源指相应发布方的服务；BMCLAPI 是镜像源。
// 选源策略（自动换源、锁定来源）属工单 08、09；这里只负责按玩家选择改写地址。
enum class DownloadSource { Official, BmclApi };

QString downloadSourceName(DownloadSource source);
QString downloadSourceKey(DownloadSource source);
bool parseDownloadSource(const QString &value, DownloadSource *source);

// 安装类别的显示名：机器值为跨模块使用的内置简中原值（含动态生成的 Forge/NeoForge
// 安装器与 OptiFine 模组类别）；展示时按当前界面语言映射，未登记的外部名称原样返回。
// 机器值本身不随界面语言变化，分组/来源判断始终按机器值进行。
QString installCategoryDisplayName(const QString &category);

// 协作式取消令牌：下载、安装与元数据取数共用的取消接缝。置位后各层尽快中止在途
// 请求，保留已验证文件与 .part/.part.meta 断点，再次安装可续传。
struct DownloadCancel {
    std::atomic_bool requested{false};
    void cancel() { requested.store(true, std::memory_order_relaxed); }
    bool isCancelled() const { return requested.load(std::memory_order_relaxed); }
};
using DownloadCancelPtr = std::shared_ptr<DownloadCancel>;

// 玩家对下载来源的选择：自动按文件换源，或锁定只用一个来源。
// 锁定后只有玩家显式授权才能为单个文件或单类元数据临时改用另一来源。
enum class DownloadSourceMode {
    Auto,          // 自动：首选来源失败时按文件改用另一来源
    OfficialOnly,  // 仅官方源
    BmclApiOnly,   // 仅 BMCLAPI
};
QString downloadSourceModeKey(DownloadSourceMode mode);
QString downloadSourceModeName(DownloadSourceMode mode);
bool parseDownloadSourceMode(const QString &value, DownloadSourceMode *mode);

// 一次安装或预览使用的来源策略。preferred 在自动模式下是首选来源，
// 锁定后是唯一允许的来源；allowSourceSwitch() 是 DownloadOptions 的等价选择。
struct DownloadSourcePolicy {
    DownloadSourceMode mode = DownloadSourceMode::Auto;
    DownloadSource preferred = DownloadSource::Official;

    DownloadSourcePolicy() = default;
    // 保留「首选来源」的调用方式：用某个来源作为自动模式的首选来源。
    DownloadSourcePolicy(DownloadSource preferred);
    static DownloadSourcePolicy automatic(DownloadSource preferred = DownloadSource::Official);
    static DownloadSourcePolicy locked(DownloadSource source);

    bool locked() const { return mode != DownloadSourceMode::Auto; }
    bool allowsSourceSwitch() const { return mode == DownloadSourceMode::Auto; }
    // 锁定模式下只允许 preferred；自动模式下两个来源都可用。
    bool allows(DownloadSource source) const { return !locked() || source == preferred; }
    QString key() const;
    QString name() const;  // 自动（首选官方源）/ 仅官方源 / 仅 BMCLAPI
};

// 玩家选择的下载来源模式，保存在应用数据目录下的 source.json；重启后沿用。
// 没有文件、内容损坏或版本不符时回落到自动模式，不阻止启动。
class SourcePreferenceStore {
public:
    explicit SourcePreferenceStore(QString filePath = {});

    QString filePath() const { return path; }
    DownloadSourceMode mode() const { return current; }
    bool hasSavedChoice() const { return saved; }
    // 结合默认首选来源（例如 LAUNCHER_SOURCE）得到本次使用的策略。
    DownloadSourcePolicy policy(DownloadSource preferred) const;
    // 读取本地文件；失败时保持自动模式并返回 false。
    bool load();
    bool save(DownloadSourceMode mode, QString *error = nullptr);

private:
    QString path;
    DownloadSourceMode current = DownloadSourceMode::Auto;
    bool saved = false;
};

// 环境变量 LAUNCHER_SOURCE=official|bmclapi 决定默认来源；未设置或无法识别时用官方源。
DownloadSource downloadSourceFromEnvironment();

// 把官方地址改写为所选来源的地址。路径保持不变，只替换发布方域名或资源根：
// 资源对象 http://resources.download.minecraft.net/xx/<hash> -> <root>/assets/xx/<hash>；
// 依赖库 https://libraries.minecraft.net/<path> -> <root>/maven/<path>；
// 清单、版本描述、客户端、日志配置等 launcher/piston 域名 -> <root><path>。
QUrl sourceUrl(const QUrl &official, DownloadSource source);

// 某类资源是否由该来源提供。官方源提供全部内容；BMCLAPI 镜像版本清单、版本描述、
// 客户端、依赖库、资源索引、资源对象与 Java 运行时，但不提供日志配置
// （实测 piston-data 的 client-1.12.xml 在 BMCLAPI 返回 404）。LiteLoader 的加载器与
// 依赖库由 BMCLAPI 镜像提供（只保存每个游戏版本的最新构建，历史构建按缺项报告）。
bool sourceProvidesCategory(DownloadSource source, const QString &category);

// 自动模式下某类资源的可用来源顺序：首选来源在前，能提供同类内容的其他来源在后。
// 首选来源不提供该类内容时（例如向 BMCLAPI 请求日志配置），顺序里只有实际提供者，
// 因此不会向不提供该内容的来源发请求。
QVector<DownloadSource> downloadSourceOrder(DownloadSource preferred, const QString &category);

// 一次文件请求的来源目标：真正要请求的地址与提供该地址的来源。
// 官方源与镜像对未镜像的发布方会解析成同一个地址：这里只保留一次请求，
// 并把来源标成实际发布方（官方源），不把同一地址重复算成另一个来源。
struct DownloadSourceTarget {
    DownloadSource source = DownloadSource::Official;
    QUrl url;
};
QVector<DownloadSourceTarget> downloadTargets(const QUrl &official, DownloadSource preferred,
                                              const QString &category);

// 断点续传条件：中断留下的 .part 已有多少字节，以及上次响应给出的内容标识。
// validator 非空时请求带 If-Range：内容已被替换的服务端会改为返回完整内容，
// 避免把新旧版本的内容拼成一个无法通过校验的文件。
struct DownloadResume {
    qint64 offset = 0;
    QByteArray validator;  // ETag 或 Last-Modified 原值；空表示无法确认内容标识
    // 真实取数实现可把响应流式写入 .part，避免整文件累积在内存；注入的测试接缝忽略它。
    QString partPath;
    // 单文件分块 Range：[rangeStart, rangeEnd)，rangeEnd 不含；两者都 < 0 表示普通续传。
    qint64 rangeStart = -1;
    qint64 rangeEnd = -1;
    // 协作式取消令牌（来自 DownloadOptions.cancel）；空表示不可取消。
    DownloadCancelPtr cancel;
    // 单连接限速（KB/s）；0 表示不限速（来自 DownloadOptions.rateLimitKBps）。
    int rateLimitKBps = 0;
    // 本次响应已收字节数回调（仅本请求新增的字节，不是全文件累计）。返回 true 表示
    // 请求方要求中止（例如判定来源过慢）；真实取数实现收到数据时调用，测试接缝用它
    // 模拟慢源/取消。
    std::function<bool(qint64 received)> onProgress;
};

// 一次取数的响应。partial 表示服务端按 Range 只返回了 resume.offset 之后的内容；
// 服务端忽略 Range 时返回完整内容并把 partial 置为 false。失败时 body 仍可携带
// 已经收到的内容，下载引擎会把它保留成断点，下次从这里继续。
struct DownloadResponse {
    QByteArray body;
    bool partial = false;
    QByteArray validator;  // 本次响应的 ETag 或 Last-Modified，供下一次续传使用
    qint64 totalSize = -1;  // 完整内容的字节数；无法确定时为 -1
    bool streamed = false;        // 响应已直接写入 resume.partPath，body 为空
    qint64 streamedBytes = 0;     // 本次实际写入 .part 的字节数
    bool cancelled = false;       // 取数被取消令牌或慢源中止
};

// 取数接缝：读取 url 从 resume.offset 字节开始的内容，并按 Range 条件返回标识。
// 自动化测试注入自己的实现，不联网；真实启动器使用 httpDownloadFetch()。
using DownloadFetch = std::function<bool(const QUrl &url, const DownloadResume &resume,
                                         DownloadResponse *response, QString *error)>;

// 只取整段文本的接缝：版本清单、版本描述、资源索引与 Java 运行时清单使用它。
// 真正的下载文件仍走 DownloadFetch。
using DownloadJsonFetch = std::function<bool(const QUrl &url, QByteArray *body, QString *error)>;

// 按来源策略取一段 JSON 文本。自动模式按来源顺序尝试并在结果中标出实际来源；
// 锁定模式只向锁定来源请求。锁定来源不提供该类内容或请求失败时把 gated 置为真，
// 在 recovery 里给出可执行的恢复动作，并且不向未授权来源发出任何请求。
// allowOtherSource 表示玩家已明确授权「仅为这些元数据」临时改用另一来源。
struct DownloadMetadata {
    bool ok = false;
    QByteArray body;
    DownloadSource source = DownloadSource::Official;
    bool switched = false;  // 实际来源与锁定/首选来源不同
    bool gated = false;     // 锁定来源缺项，等待玩家选择恢复方式
    QString category;
    DownloadSource preferred = DownloadSource::Official;  // 锁定/首选来源
    QString attemptedUrl;
    // error/recovery 为当前语言的可展示文本；errorMessage/recoveryMessages 保存稳定键与
    // 原始参数，供已保存的状态在语言切换后重译。cancelled 是取消的机器状态，
    // 错误分类与取消流程只看它（及取消令牌/结构化失败类型），不依赖译文。
    QString error;
    QStringList recovery;  // 可直接展示的恢复动作
    bool cancelled = false;
    i18n::Message errorMessage;
    QVector<i18n::Message> recoveryMessages;
};
DownloadMetadata downloadMetadata(const QUrl &official, const QString &category,
                                  const DownloadSourcePolicy &policy,
                                  const DownloadJsonFetch &fetch,
                                  qint64 maxBytes = 64LL * 1024 * 1024,
                                  bool allowOtherSource = false,
                                  const DownloadCancelPtr &cancel = {});

// 一项待并行预取的元数据：official 为官方源地址，category 决定来源可用性与锁定语义，
// maxBytes 限制响应体大小，allowOtherSource 仅对这一项授权临时改用另一来源。
struct MetadataPrefetchItem {
    QUrl official;
    QString category;
    qint64 maxBytes = 64LL * 1024 * 1024;
    bool allowOtherSource = false;
};

// 元数据并行预取参数：concurrency 限制同时发出的请求数；retries 是同一来源遇到
// 瞬时错误（429、5xx、超时、网络中断）时的额外重试次数，404/403 等缺项不重试。
struct MetadataPrefetchOptions {
    int concurrency = 4;
    int retries = 2;
    int retryDelayMs = 200;
    int rateLimitDelayMs = 600;
    // 取消令牌：置位后不再发起新请求，在途取数尽快中止，未完成项返回「已取消」
    // 失败原因（不误报为缺项或锁定 gating）。空表示不可取消。
    DownloadCancelPtr cancel;
};

struct MetadataPrefetchResult {
    QVector<DownloadMetadata> items;  // 与请求顺序一致
    bool ok() const;
};

// 并行预取多项相互独立的元数据（版本清单、版本描述、资源索引、Java 运行时清单等）。
// 每一项都沿用 downloadMetadata 的来源策略、锁定 gating、逐项换源与恢复动作语义，
// 只向允许来源发请求；并发受 options.concurrency 限制。
MetadataPrefetchResult downloadMetadataBatch(const QVector<MetadataPrefetchItem> &items,
                                             const DownloadSourcePolicy &policy,
                                             const DownloadJsonFetch &fetch,
                                             const MetadataPrefetchOptions &options = {});

// 一次真实下载请求的组成：公开文件地址、User-Agent 与断点续传需要的 Range。
// 结构里没有身份凭据字段，下载引擎也不会从别处取凭据；地址自身带凭据时拒绝请求。
struct DownloadRequestPlan {
    QUrl url;
    QByteArray userAgent;
    QByteArray range;  // 空表示从文件开头取得
};
DownloadRequestPlan downloadRequestFor(const QUrl &url, qint64 offset);

// 默认取数实现：用 Qt Network 做 HTTP(S) GET，offset > 0 时发送 Range 请求头。
// 单独放在 downloadfetch.cpp，只有真实启动器与命令行工具链接它。
DownloadFetch httpDownloadFetch();

// 一个待下载文件。url 保存官方源地址，实际请求由 downloadFiles 按来源改写。
struct DownloadItem {
    QString relativePath;  // 相对下载根的落盘路径，例如 libraries/com/example/a.jar
    QUrl url;
    QString sha1;
    // 发布方声明的 MD5（LiteLoader 历史发行清单只给 MD5）。sha1 与 md5 至少给一个
    // 才能确认内容标识并允许自动换源；两者同时给出时都要通过校验。
    QString md5;
    qint64 size = -1;  // -1 表示来源未声明大小
    QString category;  // 客户端 / 依赖库 / 资源对象 / ...
    QString label;     // 可展示的名称，留空时用 relativePath
};

// 锁定来源缺项时玩家可以选择的恢复方式。Retry 仍使用原锁定来源；
// LocalFile 采用经 SHA1/大小校验的本地补件；OtherSource 仅为这一项临时换源。
enum class DownloadRecovery {
    Retry,
    LocalFile,
    OtherSource,
};
QString downloadRecoveryKey(DownloadRecovery recovery);
QString downloadRecoveryName(DownloadRecovery recovery);

// 玩家为某个文件选择的恢复方式。只影响这一个文件，其他文件与之后的安装
// 继续遵守原来的锁定设置。
struct DownloadItemRecovery {
    bool allowOtherSource = false;  // 仅为该文件临时改用另一提供者
    QString localFile;              // 通过 SHA1/大小校验的本地补件
};

struct DownloadProgress {
    bool finished = false;
    int total = 0;
    int completed = 0;  // 已处理的项目（复用 + 下载成功）
    int reused = 0;
    int downloaded = 0;
    int recovered = 0;  // 上次中断留下的内容经校验后生效或旧文件被恢复的项目数
    int local = 0;    // 由玩家提供的本地补件补齐的文件数
    int paused = 0;   // 锁定来源缺项、等待玩家选择恢复方式的文件数
    int failed = 0;
    int switched = 0;  // 实际来源与首选来源不同的文件数
    int downloadedOfficial = 0;
    int downloadedBmclapi = 0;
    qint64 totalBytes = 0;       // 声明大小合计，未声明大小的项目不计入
    qint64 completedBytes = 0;   // 已完成项目的大小合计
    qint64 reusableBytes = 0;
    qint64 inFlightBytes = 0;    // 在途已收字节（未完成文件）；完成时并入 completedBytes，不重复计数
    QString current;             // 最近完成的项目
    QString currentSource;       // 最近完成项目的实际来源名称
    QString currentFile;         // 正在下载/最近处理的项目相对路径
    bool cancelled = false;      // 本次下载已被取消（保留已完成内容与断点）
};

// 下载档位。平衡档是默认值；低占用档降低并发与分块；高速档提高并发与分块。
// 档位写入设置文件（DownloadTuningStore），由调用方在构造 DownloadOptions 时填入。
enum class DownloadProfile { Balanced, LowFootprint, Fast };
QString downloadProfileKey(DownloadProfile profile);
QString downloadProfileName(DownloadProfile profile);
bool parseDownloadProfile(const QString &value, DownloadProfile *profile);

// 默认档位的并发参数：文件 10 路、分块 4 路、≥4 MB 才分块；全局在途连接预算 32。
constexpr int kDownloadConnectionBudget = 32;
constexpr int kBalancedFileConcurrency = 10;
constexpr int kBalancedChunkConcurrency = 4;
constexpr qint64 kBalancedChunkThresholdBytes = 4LL * 1024 * 1024;
constexpr int kLowFootprintFileConcurrency = 4;
constexpr int kLowFootprintChunkConcurrency = 2;
constexpr int kFastFileConcurrency = 16;
constexpr int kFastChunkConcurrency = 8;

struct DownloadOptions {
    int concurrency = kBalancedFileConcurrency;  // 文件并发上限，至少 1
    int retries = 3;      // 单个文件在同一个来源失败后的额外重试次数
    int retryDelayMs = 200;
    int rateLimitDelayMs = 600;    // HTTP 429 的退避基数，按尝试次数递增
    int sourceSwitchDelayMs = 100; // 换到另一来源前的短暂等待
    bool allowSourceSwitch = true; // 自动模式按文件换源；锁定来源时只允许首选来源
    bool chunked = true;                     // 大文件启用多连接 Range 分块
    qint64 chunkThresholdBytes = kBalancedChunkThresholdBytes; // 小于该阈值保持单连接
    int chunkCount = kBalancedChunkConcurrency; // 单文件分块数（与文件并发共同限制总连接数）
    // 下载档位：LowFootprint/Fast 在 concurrency/chunkCount 仍为平衡档默认值时才替换，
    // 显式设置的并发值优先，便于测试与调用方精确控制。
    DownloadProfile profile = DownloadProfile::Balanced;
    int rateLimitKBps = 0;  // 单连接限速（KB/s）；0 表示不限速
    // 自动模式下按慢换源：首 slowSourceWindowMs 内平均吞吐低于 slowSourceMinBytesPerSec
    // 就中止当前来源并换到另一来源（锁定来源、无校验值或已是最后一个来源时不换）。
    int slowSourceWindowMs = 1500;
    qint64 slowSourceMinBytesPerSec = 160LL * 1024;
    bool slowSourceSwitch = true;
    // 协作式取消令牌；空表示不可取消。取消后保留 .part/.part.meta 与已完成内容。
    DownloadCancelPtr cancel;
    // 玩家为单个文件选择的恢复方式，键为 relativePath。恢复只影响这一项：
    // 其余文件和之后的安装继续遵守原来的锁定设置。
    QHash<QString, DownloadItemRecovery> recoveries;
};

// 把档位对应的并发/分块默认值写入 options（只覆盖仍为平衡档默认值的字段）。
void applyDownloadProfile(DownloadProfile profile, DownloadOptions *options);

// 玩家下载档位与限速设置，保存在应用数据目录下的 download.json；
// 没有文件或内容损坏时回落到平衡档、不限速，不阻止启动。
struct DownloadTuning {
    DownloadProfile profile = DownloadProfile::Balanced;
    int rateLimitKBps = 0;
};
class DownloadTuningStore {
public:
    explicit DownloadTuningStore(QString filePath = {});

    QString filePath() const { return path; }
    DownloadTuning tuning() const { return current; }
    bool load();
    bool save(const DownloadTuning &tuning, QString *error = nullptr);

private:
    QString path;
    DownloadTuning current;
};

// 清空进程内的来源健康度记录；自动化测试在用例之间调用以保证隔离。
void resetDownloadSourceHealth();

enum class DownloadFailureKind {
    None,
    Missing,      // 缺包：404 / 文件中不存在
    Timeout,      // 超时或短暂网络错误
    RateLimited,  // 429，请求过于频繁
    Checksum,     // SHA1 或大小校验未通过
    Incomplete,   // 只取得部分内容
    Io,           // 本地写入、移动或读取失败
    Rejected,     // 路径或地址非法
    Cancelled,    // 用户取消（不属于失败）
    Unknown,
};
QString downloadFailureKindKey(DownloadFailureKind kind);

// 一个下载项的实际结果。source 是内容真正来自的来源，switched 表示与首选来源不同。
struct DownloadFileOutcome {
    QString relativePath;
    QString label;
    DownloadSource source = DownloadSource::Official;
    QString resolvedUrl;  // 实际请求成功的地址；失败时是最后尝试的地址
    bool reused = false;
    bool downloaded = false;
    bool recovered = false;  // 上次中断留下的内容经校验后生效或旧文件被恢复
    bool local = false;   // 内容来自玩家提供的本地补件，没有向来源请求
    bool paused = false;  // 锁定来源缺项：停下来等待玩家选择恢复方式
    bool cancelled = false;  // 因取消而中止（保留断点，不计为失败）
    bool switched = false;
    bool identityKnown = false;  // 清单声明了 SHA1 或 MD5，可确认内容标识
    int attempts = 0;
    qint64 bytes = 0;
    DownloadFailureKind failureKind = DownloadFailureKind::None;
    QString failure;
    // 暂停项的恢复选择：按当前状态实际可用，不包含无法验证或未授权的动作。
    QVector<DownloadRecovery> recoveryOptions;
    QString recoveryHint;  // 可直接展示给玩家的恢复说明
    // 稳定键消息：failure/recoveryHint 在创建时按当时语言渲染；已保存的结果在语言切换后
    // 用这两个消息重译，外部错误用 Message::raw 原样直通。
    i18n::Message failureMessage;
    i18n::Message recoveryHintMessage;
};

// 实际来源摘要：例如「官方源 7 个，BMCLAPI 1 个，复用 2 个，1 个文件已换源」。
// local 与 paused 为 0 时保持工单 08 的文本不变。
QString downloadSourceSummary(int reused, int downloadedOfficial, int downloadedBmclapi,
                              int switched, int local = 0, int paused = 0);

struct DownloadResult {
    QString error;       // 整体错误（例如未配置取数实现）
    QStringList failures;
    int total = 0;
    int reused = 0;
    int downloaded = 0;
    int recovered = 0;   // 上次中断留下的内容经校验后生效或旧文件被恢复的文件数
    int local = 0;       // 本地补件补齐的文件数
    int paused = 0;      // 锁定来源缺项、等待玩家处理的文件数
    int failed = 0;
    int cancelledCount = 0;  // 因取消而中止的项目数（不计入 failed）
    bool cancelled = false;  // 本次下载被取消（保留已完成内容与断点）
    int switched = 0;
    int downloadedOfficial = 0;
    int downloadedBmclapi = 0;
    qint64 reusedBytes = 0;
    qint64 downloadedBytes = 0;
    QVector<DownloadFileOutcome> files;  // 每个有效下载项的实际来源与结果

    bool ok() const { return error.isEmpty() && failures.isEmpty(); }
    QString sourceSummary() const;
    // 暂停项摘要：例如「2 个文件已暂停」；没有暂停项时为空。
    QString pauseSummary() const;
};

// 校验单个文件的大小、SHA1 与 MD5；sha1/md5 为空时跳过对应校验，size 为负时不核对大小。
bool fileMatches(const QString &path, const QString &sha1, qint64 size,
                 const QString &md5 = QString());

// 上次安装被中断时留下的产物：<目标>.part（未完成内容）与 <目标>.old（替换前的旧文件）。
// 恢复在重新下载前执行：只用能通过校验的内容；旧文件在能确认身份时恢复成目标，
// 其余残留清理掉。绝不删除唯一可能可用的副本，也不改动其他文件。
struct DownloadRecoveryOutcome {
    QString relativePath;
    bool restored = false;   // 旧文件已恢复成目标
    bool activated = false;  // 未完成内容已通过校验并生效
    bool discarded = false;  // 清理了失效残留
    QString note;            // 可直接展示的说明
};
DownloadRecoveryOutcome recoverDownloadTarget(const QString &root, const DownloadItem &item);

// 把已通过校验的暂存文件原子替换成目标文件：已有目标先改名成 .old，新内容就位
// 后才删除备份；改名失败时恢复原目标。暂存文件与目标不在同一文件系统时先复制到
// 目标目录再替换，因此不会出现「原目标已删除、新内容没到位」的窗口。
bool activateStagedFile(const QString &stagedPath, const QString &finalPath,
                        QString *error = nullptr);

// 按文件下载、校验并落盘到 root：
// - 已存在且校验通过的文件直接复用；
// - 中断留下的 <目标>.part 在来源支持 Range 时继续，否则从头重下；
// - 校验失败的内容不会被发布成目标文件；
// - 并发数受限，失败项按重试次数重试，最终逐项报告。
// - 已有目标文件不会在网络取数前被删除：只有通过校验的新内容才会替换它；
//   下载或校验失败时原文件保持原样（崩溃遗留在 <目标>.old 的恢复属工单 10）。
// - options.cancel 置位时中止在途请求并尽快返回：已完成与已验证内容保留，
//   未完成的 .part/.part.meta 断点保留，result.cancelled 为真。
// progress 在控制线程中被周期调用（约 100 ms 节流，可能为空）；含已完成字节、
// 在途已收字节、当前文件与取消状态。测试通过它观察进度与来源无关的行为。
DownloadResult downloadFiles(const QVector<DownloadItem> &items, const QString &root,
                             const DownloadFetch &fetch, DownloadSource source,
                             const std::function<void(const DownloadProgress &)> &progress = {},
                             const DownloadOptions &options = {});
