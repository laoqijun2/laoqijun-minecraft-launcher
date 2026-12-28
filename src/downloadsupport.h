#pragma once

#include "download.h"

#include <QByteArray>
#include <QString>
#include <QVector>

class QNetworkAccessManager;
class QNetworkProxy;

// 代理模式：跟随系统、直连、手动 HTTP 代理或 SOCKS5 代理。
enum class LauncherProxyMode { System, Direct, Http, Socks5 };

// 玩家代理设置。密码只允许出现在内存与 proxy.json 中，绝不写入描述与日志。
struct LauncherProxyConfig {
    LauncherProxyMode mode = LauncherProxyMode::System;
    QString host;
    int port = 0;
    QString user;
    QString 密码;

    bool configured() const;               // Http/Socks5 且主机与端口有效时为 true
    QNetworkProxy toNetworkProxy() const;  // 按模式构造 Qt 代理，带上用户名与密码
    QString redactedDescription() const;   // 可展示描述，绝不包含密码
};

// 代理设置保存在应用数据目录下的 proxy.json；损坏时回落到跟随系统。
QString launcherProxyConfigPath();
LauncherProxyConfig loadLauncherProxyConfig();
bool saveLauncherProxyConfig(const LauncherProxyConfig &config, QString *error = nullptr);

// 解析 KDE kioslaverc 的 [Proxy Settings] 段：
// ProxyType（0=直连，1=手动，2=系统/自动）、httpProxy、httpsProxy、socksProxy；
// 去掉 http:// 与 socks:// 前缀，读取 host:port，忽略 NoProxyFor。没有可用代理时返回 false。
bool parseKdeProxySettings(const QString &kioslaverc, LauncherProxyConfig *out);

// 当前生效的代理：Linux 下 System 模式先读 ~/.config/kioslaverc（尊重 XDG_CONFIG_HOME），
// 否则由 QNetworkProxyFactory::systemProxyForQuery 解析系统代理；手动配置优先。
LauncherProxyConfig effectiveProxyConfig();
void applyLauncherProxy(const LauncherProxyConfig &config, QNetworkAccessManager *manager);

// 进程内按线程复用的 QNetworkAccessManager（keep-alive + 可用时 HTTP/2）：同一线程内
// 的文件下载、重定向、探测与元数据取数共用连接与连接池；代理配置变化时重建。
// 返回的指针由所在线程的 thread_local 持有，只能在调用它的线程内使用，直到线程结束。
QNetworkAccessManager *sharedNetworkManager(const LauncherProxyConfig &config);

// 元数据取数（httpFetch）的线程局部取消令牌：downloadMetadata 在调用阻塞的
// CatalogFetch 前通过 MetadataCancelScope 设置，取数实现检查它并 abort 在途
// QNetworkReply；作用域结束时恢复原值。
inline DownloadCancelPtr &metadataCancelSlot()
{
    static thread_local DownloadCancelPtr slot;
    return slot;
}
inline DownloadCancelPtr currentMetadataCancel()
{
    return metadataCancelSlot();
}
class MetadataCancelScope {
public:
    explicit MetadataCancelScope(const DownloadCancelPtr &cancel)
        : previous(metadataCancelSlot())
    {
        metadataCancelSlot() = cancel;
    }
    ~MetadataCancelScope() { metadataCancelSlot() = previous; }
    MetadataCancelScope(const MetadataCancelScope &) = delete;
    MetadataCancelScope &operator=(const MetadataCancelScope &) = delete;

private:
    DownloadCancelPtr previous;
};

// 一次镜像测速的结果。elapsedMs 为 -1 表示未完成；ok 表示可用。
struct MirrorProbeResult {
    DownloadSource source = DownloadSource::Official;
    int elapsedMs = -1;
    bool ok = false;
};

// 测速缓存保存在应用数据目录下的 mirror-probe.json：全部来源可用时 30 分钟过期；
// 全部失败时只缓存 60 秒便允许重探，避免一次瞬时故障长期压住自动选源。
QString mirrorProbeCachePath();
QVector<MirrorProbeResult> loadMirrorProbeCache();
bool saveMirrorProbeCache(const QVector<MirrorProbeResult> &results);

// 镜像测速共享常量与结果排序（downloadsupport.cpp / downloadsupportnet.cpp 共用）。
constexpr int kMaxProbeRedirects = 3;
constexpr qint64 kProbeMinBytes = 64 * 1024;
constexpr int kDefaultProbeTimeoutMs = 8000;
bool betterProbeResult(const MirrorProbeResult &a, const MirrorProbeResult &b);

// 对官方源与 BMCLAPI 发送真实 HTTP GET 测速（默认 8 秒超时、最多跟随 3 次重定向，
// 读到至少 64KiB 或完整小响应即停止），按用时升序返回可用结果。
// 自动化测试不调用此函数，因此不会联网。
QVector<MirrorProbeResult> probeMirrorSources(int timeoutMs = 8000);

// 自动模式选择首选来源：先用未过期的测速缓存，否则现场测速并写入缓存；
// 无可用结果时回落到 policy.preferred。锁定模式始终返回 policy.preferred。
DownloadSource choosePreferredSource(const DownloadSourcePolicy &policy, bool useProbe = true);

// 分片续传的已完成区间：[start, end)，end 不含在内。
struct ByteRange {
    qint64 start = 0;
    qint64 end = 0;  // 不含
};

// schema 2 的 .part.meta：validator 为 ETag/Last-Modified 原值，completed 为已完成区间。
// schema 1 只有 validator 与 totalSize，读取后统一升级成 schema 2（completed 为空，即 [0,0)）。
struct ChunkMeta {
    int schema = 2;
    QByteArray validator;
    qint64 totalSize = -1;
    QVector<ByteRange> completed;
};

QString chunkMetaPathFor(const QString &finalPath);  // finalPath + ".part.meta"
bool readChunkMeta(const QString &finalPath, ChunkMeta *meta);
bool saveChunkMeta(const QString &finalPath, const ChunkMeta &meta);  // QSaveFile 原子写入
void clearChunkMeta(const QString &finalPath);

void mergeByteRanges(QVector<ByteRange> &ranges, ByteRange added);  // 排序并合并重叠/相邻区间
bool allRangesComplete(const QVector<ByteRange> &ranges, qint64 totalSize);
// 把 [0, totalSize) 内未覆盖的空隙按约 chunkCount 个对齐分片拆开。
QVector<ByteRange> pendingByteRanges(const QVector<ByteRange> &completed, qint64 totalSize,
                                     int chunkCount);
// 服务端返回 200（完整内容而非 206）时清空已完成区间，从头重新分片。
bool shiftCompletedRangesForRestart(ChunkMeta *meta);
