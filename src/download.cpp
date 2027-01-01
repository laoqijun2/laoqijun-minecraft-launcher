#include "download.h"
#include "downloadsupport.h"
#include "i18n.h"

#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFuture>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <QThreadPool>
#include <QWaitCondition>
#include <QtConcurrentRun>

#include <atomic>

namespace {

constexpr qint64 kChunkSize = 256 * 1024;

// ---- 取消、全局连接预算与来源健康度 ----------------------------------------
bool cancelledNow(const DownloadCancelPtr &cancel)
{
    return cancel && cancel->isCancelled();
}

// 可取消的等待：每 20 ms 检查一次取消令牌；返回 false 表示等待期间已取消。
bool sleepCancellable(int ms, const DownloadCancelPtr &cancel)
{
    for (int waited = 0; waited < ms; waited += 20) {
        if (cancelledNow(cancel)) return false;
        QThread::msleep(static_cast<unsigned long>(qMin(20, ms - waited)));
    }
    return !cancelledNow(cancel);
}

// 进程级全局在途连接预算：文件下载、分块与元数据请求共用一个上限，
// 安装阶段 Java 与游戏文件并发下载时也不会突破总连接数。
class ConnectionLimiter {
public:
    static ConnectionLimiter &instance()
    {
        static ConnectionLimiter limiter;
        return limiter;
    }
    // 取得一个在途连接名额；取消时返回 false，不无限等待。
    bool acquire(const DownloadCancelPtr &cancel)
    {
        QMutexLocker lock(&mutex);
        for (;;) {
            if (active < kDownloadConnectionBudget) {
                ++active;
                return true;
            }
            if (cancelledNow(cancel)) return false;
            wait.wait(&mutex, 20);
        }
    }
    void release()
    {
        QMutexLocker lock(&mutex);
        if (active > 0) --active;
        wait.wakeOne();
    }

private:
    QMutex mutex;
    QWaitCondition wait;
    int active = 0;
};

struct ConnectionPermit {
    explicit ConnectionPermit(const DownloadCancelPtr &cancel)
        : held(ConnectionLimiter::instance().acquire(cancel))
    {}
    ~ConnectionPermit()
    {
        if (held) ConnectionLimiter::instance().release();
    }
    ConnectionPermit(const ConnectionPermit &) = delete;
    ConnectionPermit &operator=(const ConnectionPermit &) = delete;
    bool held = false;
};

// 来源健康度：慢源进入冷却期，后续文件优先健康源；429 只记录并退避，不据此换源。
constexpr qint64 kSlowSourceCooldownMs = 10 * 60 * 1000;

struct SourceHealthEntry {
    qint64 slowUntilMs = 0;
    int slowCount = 0;
    int successes = 0;
    int failures = 0;
    int rateLimited = 0;
};

struct SourceHealthState {
    QMutex mutex;
    SourceHealthEntry entries[2];
};

SourceHealthState &sourceHealthState()
{
    static SourceHealthState state;
    return state;
}

int sourceHealthIndex(DownloadSource source)
{
    return source == DownloadSource::BmclApi ? 1 : 0;
}

void markSourceSlow(DownloadSource source)
{
    auto &state = sourceHealthState();
    QMutexLocker lock(&state.mutex);
    auto &entry = state.entries[sourceHealthIndex(source)];
    entry.slowUntilMs = QDateTime::currentMSecsSinceEpoch() + kSlowSourceCooldownMs;
    ++entry.slowCount;
}

void markSourceRateLimited(DownloadSource source)
{
    auto &state = sourceHealthState();
    QMutexLocker lock(&state.mutex);
    ++state.entries[sourceHealthIndex(source)].rateLimited;
}

void markSourceSucceeded(DownloadSource source)
{
    auto &state = sourceHealthState();
    QMutexLocker lock(&state.mutex);
    auto &entry = state.entries[sourceHealthIndex(source)];
    entry.slowUntilMs = 0;
    ++entry.successes;
}

void markSourceFailed(DownloadSource source)
{
    auto &state = sourceHealthState();
    QMutexLocker lock(&state.mutex);
    ++state.entries[sourceHealthIndex(source)].failures;
}

bool sourceIsSlow(DownloadSource source)
{
    auto &state = sourceHealthState();
    QMutexLocker lock(&state.mutex);
    return state.entries[sourceHealthIndex(source)].slowUntilMs
        > QDateTime::currentMSecsSinceEpoch();
}

// 健康来源优先：慢源冷却中的来源排到后面，其余保持原顺序（首选来源仍在前）。
QVector<DownloadSourceTarget> orderedTargets(const QVector<DownloadSourceTarget> &targets)
{
    QVector<DownloadSourceTarget> healthy;
    QVector<DownloadSourceTarget> slow;
    for (const auto &target : targets) {
        if (sourceIsSlow(target.source)) slow.append(target);
        else healthy.append(target);
    }
    healthy += slow;
    return healthy;
}

QString bmclapiRoot()
{
    return QStringLiteral("https://bmclapi2.bangbang93.com");
}

// 429 表示来源要求降低请求频率：先退避重试，仍失败时按文件换到另一来源。
bool rateLimited(const QString &error)
{
    return error.contains(QStringLiteral("429"))
        || error.contains(QStringLiteral("Too Many Requests"), Qt::CaseInsensitive);
}

// 错误分类不能依赖可被外置语言覆盖的译文：只匹配稳定的英文技术词与内置简中原值
// （i18n::source 不受外置 .lang 影响）。
bool errorMentions(const QString &error, const char *key)
{
    return error.contains(i18n::source(key));
}

DownloadFailureKind classifyFetchError(const QString &error)
{
    if (error.contains(QStringLiteral("429"))
        || error.contains(QStringLiteral("Too Many Requests"), Qt::CaseInsensitive))
        return DownloadFailureKind::RateLimited;
    if (error.contains(QStringLiteral("404"))
        || error.contains(QStringLiteral("Not Found"), Qt::CaseInsensitive))
        return DownloadFailureKind::Missing;
    if (error.contains(QStringLiteral("416"))) return DownloadFailureKind::Incomplete;
    if (errorMentions(error, "fetch.match.timeout") || errorMentions(error, "fetch.match.network")
        || errorMentions(error, "fetch.match.connection")
        || error.contains(QStringLiteral("timeout"), Qt::CaseInsensitive)
        || error.contains(QStringLiteral("timed out"), Qt::CaseInsensitive)
        || error.contains(QStringLiteral("network"), Qt::CaseInsensitive)
        || error.contains(QStringLiteral("connection"), Qt::CaseInsensitive))
        return DownloadFailureKind::Timeout;
    return DownloadFailureKind::Unknown;
}

bool digestOf(const QString &path, QCryptographicHash::Algorithm algorithm, QString *hex)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    QCryptographicHash digest(algorithm);
    if (!digest.addData(&file)) return false;
    *hex = QString::fromLatin1(digest.result().toHex());
    return true;
}

bool sha1Of(const QString &path, QString *hex)
{
    return digestOf(path, QCryptographicHash::Sha1, hex);
}

bool md5Of(const QString &path, QString *hex)
{
    return digestOf(path, QCryptographicHash::Md5, hex);
}

bool validItem(const DownloadItem &item)
{
    return !item.relativePath.isEmpty() && mcmeta::safeRelative(item.relativePath)
        && item.url.isValid() && !item.url.host().isEmpty();
}

// 单项下载的状态：放入 QVector 后按索引访问，每个工作线程只写自己那一项。
struct ItemOutcome {
    bool reused = false;
    bool downloaded = false;
    bool recovered = false;
    bool local = false;
    bool paused = false;
    DownloadSource source = DownloadSource::Official;
    bool switched = false;
    QString resolvedUrl;
    bool identityKnown = false;
    int attempts = 0;
    DownloadFailureKind failureKind = DownloadFailureKind::None;
    QString failure;
    i18n::Message failureMessage;
    QVector<DownloadRecovery> recoveryOptions;
    QString recoveryHint;
    i18n::Message recoveryHintMessage;
    qint64 bytes = 0;
    bool cancelled = false;
    qint64 reportedBytes = 0;  // 本次运行已上报的在途字节（供完工时从在途计数中扣除）
};

struct Counters {
    std::atomic<int> next{0};
    std::atomic<int> completed{0};
    std::atomic<int> reused{0};
    std::atomic<int> downloaded{0};
    std::atomic<int> recovered{0};
    std::atomic<int> local{0};
    std::atomic<int> paused{0};
    std::atomic<int> failed{0};
    std::atomic<int> switched{0};
    std::atomic<int> downloadedOfficial{0};
    std::atomic<int> downloadedBmclapi{0};
    std::atomic<qint64> completedBytes{0};
    std::atomic<qint64> reusedBytes{0};
    std::atomic<qint64> localBytes{0};
    std::atomic<qint64> inFlightBytes{0};
    std::atomic<int> cancelled{0};
};

struct SharedState {
    QMutex mutex;
    QString current;
    QString currentSource;
    QString currentFile;
};

DownloadProgress snapshot(const QVector<DownloadItem> &items, Counters &counters,
                          SharedState &shared, bool finished, bool cancelled = false)
{
    DownloadProgress progress;
    progress.finished = finished;
    progress.cancelled = cancelled;
    progress.total = items.size();
    progress.completed = counters.completed.load();
    progress.reused = counters.reused.load();
    progress.downloaded = counters.downloaded.load();
    progress.recovered = counters.recovered.load();
    progress.local = counters.local.load();
    progress.paused = counters.paused.load();
    progress.failed = counters.failed.load();
    progress.switched = counters.switched.load();
    progress.downloadedOfficial = counters.downloadedOfficial.load();
    progress.downloadedBmclapi = counters.downloadedBmclapi.load();
    progress.completedBytes = counters.completedBytes.load();
    progress.reusableBytes = counters.reusedBytes.load();
    progress.inFlightBytes = counters.inFlightBytes.load();
    for (const auto &item : items) {
        if (item.size > 0) progress.totalBytes += item.size;
    }
    QMutexLocker lock(&shared.mutex);
    progress.current = shared.current;
    progress.currentSource = shared.currentSource;
    progress.currentFile = shared.currentFile;
    return progress;
}

// 续传状态以 .part 的实际字节数为准：崩溃时文件里只有真正写入的部分，
// 标识与总长度来自随内容一起落盘的 sidecar。
struct TransferState {
    qint64 offset = 0;
    QByteArray validator;
    qint64 totalSize = -1;
};

bool readTransferMeta(const QString &finalPath, QByteArray *validator, qint64 *totalSize)
{
    ChunkMeta meta;
    if (!readChunkMeta(finalPath, &meta)) return false;
    *validator = meta.validator;
    *totalSize = meta.totalSize;
    return !meta.validator.isEmpty() || meta.totalSize >= 0;
}

// 记录断点标识。写入用 QSaveFile：崩溃时 sidecar 要么是旧内容，要么是新内容，
// 不会留下半个 JSON。
bool saveTransferState(const QString &finalPath, const TransferState &state)
{
    if (state.validator.isEmpty() && state.totalSize < 0) {
        clearChunkMeta(finalPath);
        return true;
    }
    ChunkMeta meta;
    meta.validator = state.validator;
    meta.totalSize = state.totalSize;
    if (state.offset > 0) meta.completed.append(ByteRange{0, state.offset});
    return saveChunkMeta(finalPath, meta);
}

// 清理一个目标文件的全部下载残留。只在内容已经生效、或被确认无法使用时调用。
void clearTransferState(const QString &finalPath)
{
    QFile::remove(finalPath + QStringLiteral(".part"));
    clearChunkMeta(finalPath);
}

// 把 body 写入 .part：append 为真时追加，否则覆盖。返回值表示写入是否完整。
bool writePart(const QString &partPath, const QByteArray &body, bool append, QString *error)
{
    QDir().mkpath(QFileInfo(partPath).absolutePath());
    QFile file(partPath);
    const auto mode = append ? (QIODevice::WriteOnly | QIODevice::Append)
                             : (QIODevice::WriteOnly | QIODevice::Truncate);
    if (!file.open(mode)) {
        *error = i18n::text("fetch.download.error.write_failed").arg(partPath, file.errorString());
        return false;
    }
    if (file.write(body) != body.size()) {
        *error = i18n::text("fetch.download.error.write_interrupted").arg(partPath, file.errorString());
        return false;
    }
    return true;
}

bool verifyStagedFile(const QString &path, const DownloadItem &item, QString *error,
                      DownloadFailureKind *failureKind = nullptr)
{
    if (failureKind) *failureKind = DownloadFailureKind::Checksum;
    const auto label = item.label.isEmpty() ? item.relativePath : item.label;
    const auto size = QFileInfo(path).size();
    if (item.size >= 0 && size != item.size) {
        *error = i18n::text("fetch.download.error.size_mismatch")
                     .arg(label, QString::number(size), QString::number(item.size));
        return false;
    }
    if (!item.sha1.isEmpty()) {
        QString actual;
        if (!sha1Of(path, &actual)) {
            *error = i18n::text("fetch.download.error.read_for_verify").arg(item.relativePath);
            return false;
        }
        if (actual.compare(item.sha1, Qt::CaseInsensitive) != 0) {
            *error = i18n::text("fetch.download.error.sha1_mismatch").arg(label);
            return false;
        }
    }
    if (!item.md5.isEmpty()) {
        QString actual;
        if (!md5Of(path, &actual)) {
            *error = i18n::text("fetch.download.error.read_for_verify").arg(item.relativePath);
            return false;
        }
        if (actual.compare(item.md5, Qt::CaseInsensitive) != 0) {
            *error = i18n::text("fetch.download.error.md5_mismatch").arg(label);
            return false;
        }
    }
    return true;
}

// 校验已完整的 .part，通过后替换目标文件。
// 已有目标文件先改名到 <目标>.old 暂存，新内容改名成目标成功后才删除它；
// 改名失败时恢复原文件。这样下载或校验失败不会破坏已经存在的目标文件，
// 崩溃在两步之间时由 recoverDownloadTarget() 继续或回滚。
bool publishPart(const QString &partPath, const QString &finalPath, const DownloadItem &item,
                  QString *error, DownloadFailureKind *failureKind = nullptr)
{
    if (!verifyStagedFile(partPath, item, error, failureKind)) {
        QFile::remove(partPath);
        return false;
    }
    // 校验已通过；之后的改名/替换失败属于本地 I/O 失败，不是内容校验失败。
    if (failureKind) *failureKind = DownloadFailureKind::Io;
    if (!activateStagedFile(partPath, finalPath, error)) return false;
    clearChunkMeta(finalPath);
    return true;
}

enum class ChunkAttempt { Success, Degrade, Cancelled };

// 大文件多连接 Range 分块：只请求未完成区间，每个区间独立重试且不清空已完成区间。
// 来源返回 429 或无视 Range（非 206）时只降级该文件为单连接顺序下载；自动模式下
// 某个分块在观测窗口内过慢则中止该来源并换到下一来源，已完成区间保留。
ChunkAttempt fetchChunked(const QString &partPath, const QString &finalPath,
                          const QVector<DownloadSourceTarget> &targets,
                          const QByteArray &validator, qint64 totalSize,
                          const DownloadFetch &fetch, const DownloadOptions &options,
                          ItemOutcome *outcome, const std::function<void(qint64)> &inFlightDelta,
                          DownloadSource *successSource, QUrl *successUrl, QString *error)
{
    if (totalSize <= 0 || options.chunkCount < 2) return ChunkAttempt::Degrade;
    if (targets.isEmpty()) return ChunkAttempt::Degrade;
    if (!QDir().mkpath(QFileInfo(partPath).absolutePath())) return ChunkAttempt::Degrade;
    QFile part(partPath);
    if (!part.open(QIODevice::ReadWrite)) {
        *error = part.errorString();
        return ChunkAttempt::Degrade;
    }
    if (part.size() < totalSize && !part.resize(totalSize)) {
        *error = part.errorString();
        return ChunkAttempt::Degrade;
    }
    part.close();

    ChunkMeta meta;
    if (!readChunkMeta(finalPath, &meta) || meta.validator != validator
        || meta.totalSize != totalSize) {
        meta = ChunkMeta{};
        meta.validator = validator;
        meta.totalSize = totalSize;
    }
    QMutex metaMutex;
    QMutex errorMutex;
    QByteArray currentValidator = meta.validator;
    QString roundError;
    bool slowSeenAny = false;
    bool exhaustedAny = false;
    bool rangeIgnoredAny = false;
    bool rateLimitedAny = false;
    const DownloadCancelPtr cancel = options.cancel;
    auto cancelled = [&cancel]() { return cancelledNow(cancel); };
    const int attemptsPerSource = qMax(1, options.retries + 1);

    for (int targetIndex = 0; targetIndex < targets.size(); ++targetIndex) {
        if (cancelled()) return ChunkAttempt::Cancelled;
        QVector<ByteRange> pending;
        {
            QMutexLocker lock(&metaMutex);
            pending = pendingByteRanges(meta.completed, totalSize, options.chunkCount);
            if (pending.isEmpty()) {
                if (allRangesComplete(meta.completed, totalSize)) {
                    if (successSource) *successSource = targets.at(targetIndex).source;
                    if (successUrl) *successUrl = targets.at(targetIndex).url;
                    return ChunkAttempt::Success;
                }
                return ChunkAttempt::Degrade;
            }
        }
        const auto source = targets.at(targetIndex).source;
        const auto url = targets.at(targetIndex).url;
        if (targetIndex > 0) {
            // 换源后不再沿用上一来源的 ETag/Last-Modified 做 If-Range：不同镜像的
            // 校验头可能不同，返回 200 会被误判为不支持 Range；内容最终仍由 SHA1 判定。
            QMutexLocker lock(&metaMutex);
            currentValidator.clear();
            meta.validator.clear();
            saveChunkMeta(finalPath, meta);
        }
        const qint64 minSlowBytes =
            options.slowSourceMinBytesPerSec * options.slowSourceWindowMs / 1000;
        const bool slowEligible = options.slowSourceSwitch && options.slowSourceWindowMs > 0
            && options.slowSourceMinBytesPerSec > 0 && options.rateLimitKBps <= 0
            && targetIndex + 1 < targets.size() && !cancelled();
        const int workers = qBound(1, options.chunkCount, pending.size());
        std::atomic<int> nextIndex{0};
        std::atomic<bool> stopRound{false};
        std::atomic<bool> slowSeen{false};
        std::atomic<bool> cancelSeen{false};
        std::atomic<bool> rangeIgnored{false};
        std::atomic<bool> rateLimitedSeen{false};
        std::atomic<bool> exhausted{false};
        std::atomic<int> chunkAttempts{0};
        QThreadPool pool;
        pool.setMaxThreadCount(workers);
        QVector<QFuture<void>> futures;
        futures.reserve(workers);
        for (int worker = 0; worker < workers; ++worker) {
            futures.append(QtConcurrent::run(&pool, [&] {
                for (;;) {
                    if (stopRound.load() || cancelled()) {
                        if (cancelled()) cancelSeen.store(true);
                        return;
                    }
                    const int index = nextIndex.fetch_add(1);
                    if (index >= pending.size()) return;
                    const auto range = pending.at(index);
                    // 小于观测窗口内阈值字节数的区间不参与慢源判定：小数据块不应因
                    // 首字节延迟被误判为慢源。
                    const bool rangeSlowEligible =
                        slowEligible && (range.end - range.start) > minSlowBytes;
                    bool done = false;
                    bool lastWasRateLimit = false;
                    for (int attempt = 0; attempt < attemptsPerSource; ++attempt) {
                        if (stopRound.load() || cancelled()) {
                            if (cancelled()) cancelSeen.store(true);
                            return;
                        }
                        if (attempt > 0) {
                            const int delay = lastWasRateLimit ? options.rateLimitDelayMs * attempt
                                                              : options.retryDelayMs;
                            if (delay > 0 && !sleepCancellable(delay, cancel)) {
                                cancelSeen.store(true);
                                return;
                            }
                        }
                        DownloadResume resume;
                        resume.offset = range.start;
                        {
                            QMutexLocker lock(&metaMutex);
                            resume.validator = currentValidator;
                        }
                        resume.partPath = partPath;
                        resume.rangeStart = range.start;
                        resume.rangeEnd = range.end;
                        resume.cancel = cancel;
                        resume.rateLimitKBps = options.rateLimitKBps;
                        QElapsedTimer timer;
                        timer.start();
                        qint64 attemptReceived = 0;
                        bool slowThisAttempt = false;
                        resume.onProgress = [&](qint64 received) -> bool {
                            if (cancelled()) return true;
                            if (received > attemptReceived) {
                                const qint64 delta = received - attemptReceived;
                                attemptReceived = received;
                                if (inFlightDelta) inFlightDelta(delta);
                            }
                            if (!rangeSlowEligible) return false;
                            const qint64 elapsed = timer.elapsed();
                            if (elapsed >= options.slowSourceWindowMs
                                && attemptReceived * 1000
                                    < options.slowSourceMinBytesPerSec * elapsed) {
                                slowThisAttempt = true;
                                return true;
                            }
                            return false;
                        };
                        DownloadResponse response;
                        QString chunkError;
                        chunkAttempts.fetch_add(1);
                        bool ok = false;
                        {
                            // 全局连接预算：每次分块请求占用一个名额，完成后立即归还。
                            ConnectionPermit permit(cancel);
                            if (!permit.held) {
                                cancelSeen.store(true);
                                stopRound.store(true);
                                return;
                            }
                            ok = fetch(url, resume, &response, &chunkError);
                        }
                        if (cancelled() || response.cancelled) {
                            cancelSeen.store(true);
                            stopRound.store(true);
                            return;
                        }
                        if (slowThisAttempt) {
                            slowSeen.store(true);
                            stopRound.store(true);
                            QMutexLocker lock(&errorMutex);
                            if (roundError.isEmpty())
                                roundError = i18n::text("fetch.download.chunk.slow_aborted");
                            return;
                        }
                        if (!ok) {
                            lastWasRateLimit = rateLimited(chunkError);
                            QMutexLocker lock(&errorMutex);
                            if (roundError.isEmpty())
                                roundError = chunkError.isEmpty()
                                    ? i18n::text("fetch.download.chunk.fetch_failed") : chunkError;
                            if (lastWasRateLimit) {
                                // 429 只降级该文件：不重试分块，交给单连接顺序下载按退避处理。
                                rateLimitedSeen.store(true);
                                stopRound.store(true);
                                return;
                            }
                            continue;  // 只重试这一区间，不影响已完成区间
                        }
                        if (!response.partial) {
                            rangeIgnored.store(true);
                            stopRound.store(true);
                            QMutexLocker lock(&errorMutex);
                            if (roundError.isEmpty())
                                roundError = i18n::text("fetch.download.chunk.range_unsupported");
                            return;
                        }
                        if (!response.streamed) {
                            // 注入的测试接缝仍返回 body：按分块偏移写入 .part。
                            QFile writer(partPath);
                            if (!writer.open(QIODevice::ReadWrite) || !writer.seek(range.start)
                                || writer.write(response.body) != response.body.size()) {
                                QMutexLocker lock(&errorMutex);
                                if (roundError.isEmpty())
                                    roundError = i18n::text("fetch.download.chunk.write_failed")
                                                     .arg(range.start).arg(range.end);
                                exhausted.store(true);
                                stopRound.store(true);
                                return;
                            }
                        }
                        const qint64 got = response.streamed ? response.streamedBytes
                                                             : response.body.size();
                        if (got != range.end - range.start) {
                            QMutexLocker lock(&errorMutex);
                            if (roundError.isEmpty())
                                roundError = i18n::text("fetch.download.chunk.partial_bytes")
                                                 .arg(range.start).arg(range.end).arg(got);
                            continue;  // 只重试本区间
                        }
                        {
                            QMutexLocker lock(&metaMutex);
                            if (currentValidator.isEmpty())
                                currentValidator = response.validator;
                            mergeByteRanges(meta.completed, range);
                            saveChunkMeta(finalPath, meta);
                        }
                        done = true;
                        break;
                    }
                    if (!done && !stopRound.load() && !cancelled()) {
                        // 本区间在当前来源重试耗尽：保留已完成区间，换下一来源重试剩余区间；
                        // 没有其他来源时才降级为单连接。
                        exhausted.store(true);
                        stopRound.store(true);
                        return;
                    }
                }
            }));
        }
        for (auto &future : futures) future.waitForFinished();
        pool.waitForDone();
        outcome->attempts += chunkAttempts.load();
        if (cancelled() || cancelSeen.load()) return ChunkAttempt::Cancelled;
        if (slowSeen.load()) {
            markSourceSlow(source);
            slowSeenAny = true;
            QMutexLocker lock(&errorMutex);
            if (roundError.isEmpty())
                roundError = i18n::text("fetch.download.chunk.slow_aborted");
            continue;  // 换下一来源，已完成区间保留
        }
        if (exhausted.load()) {
            markSourceFailed(source);
            exhaustedAny = true;
            continue;  // 换下一来源重试剩余区间
        }
        if (rateLimitedSeen.load()) {
            markSourceRateLimited(source);
            rateLimitedAny = true;
            break;  // 只降级该文件为单连接，由顺序下载按 429 退避处理
        }
        if (rangeIgnored.load()) {
            markSourceFailed(source);
            rangeIgnoredAny = true;
            break;  // 服务端忽略 Range：按现有语义从 0 单连接重下
        }
        bool complete = false;
        {
            QMutexLocker lock(&metaMutex);
            complete = allRangesComplete(meta.completed, totalSize);
        }
        if (complete) {
            markSourceSucceeded(source);
            if (successSource) *successSource = source;
            if (successUrl) *successUrl = url;
            return ChunkAttempt::Success;
        }
    }
    // 所有来源都未能完成分块：说明原因并降级为单连接顺序下载。
    QMutexLocker lock(&errorMutex);
    if (!roundError.isEmpty()) *error = roundError;
    else if (rateLimitedAny) *error = i18n::text("fetch.download.chunk.rate_limited");
    else if (rangeIgnoredAny) *error = i18n::text("fetch.download.chunk.range_unsupported");
    else if (slowSeenAny) *error = i18n::text("fetch.download.chunk.slow_aborted");
    else if (exhaustedAny) *error = i18n::text("fetch.download.chunk.retries_exhausted");
    return ChunkAttempt::Degrade;
}

// 下载一项：处理复用、上次中断的恢复、续传、重试、按来源退避与换源，以及校验。
// 每一个可用来源都按各自的重试次数尝试；同一来源收到 429 时先退避重试，
// 仍失败才换到下一个提供该内容的来源。返回是否成功，实际来源通过 outcome 带出。
bool fetchItem(const DownloadItem &item, const QString &root, const DownloadFetch &fetch,
               DownloadSource preferred, const DownloadOptions &options, ItemOutcome *outcome,
               const std::function<void(qint64)> &inFlightDelta)
{
    const auto label = item.label.isEmpty() ? item.relativePath : item.label;
    const QString finalPath = QDir(root).filePath(item.relativePath);
    const QString partPath = finalPath + QStringLiteral(".part");
    const DownloadCancelPtr cancel = options.cancel;
    auto cancelled = [&cancel]() { return cancelledNow(cancel); };
    // 本次运行已收字节（含失败重试与换源），完工时由调用方从在途计数里扣除。
    std::atomic<qint64> reportedThisRun{0};
    struct ReportGuard {
        std::atomic<qint64> &reported;
        ItemOutcome *outcome;
        ~ReportGuard() { outcome->reportedBytes = reported.load(); }
    } reportGuard{reportedThisRun, outcome};
    auto addReceived = [&](qint64 delta) {
        if (delta <= 0) return;
        reportedThisRun.fetch_add(delta);
        if (inFlightDelta) inFlightDelta(delta);
    };
    if (cancelled()) {
        outcome->cancelled = true;
        outcome->failureKind = DownloadFailureKind::Cancelled;
        outcome->failureMessage = i18n::message("fetch.cancelled");
        outcome->failure = outcome->failureMessage.render();
        return false;
    }

    outcome->identityKnown = !item.sha1.isEmpty() || !item.md5.isEmpty();
    const auto other = preferred == DownloadSource::Official ? DownloadSource::BmclApi
                                                             : DownloadSource::Official;
    const auto recovery = options.recoveries.value(item.relativePath);
    // 锁定来源缺项时停下这一项，列出玩家实际可用的恢复方式：
    // 重试原来源、提供经 SHA1/大小校验的本地补件、或仅为这一项临时换源。
    auto pauseForLock = [&](DownloadFailureKind kind, const QString &reason) {
        outcome->failureKind = kind;
        outcome->paused = true;
        outcome->recoveryOptions = {DownloadRecovery::Retry};
        if (outcome->identityKnown) {
            outcome->recoveryOptions << DownloadRecovery::LocalFile;
            if (sourceProvidesCategory(other, item.category))
                outcome->recoveryOptions << DownloadRecovery::OtherSource;
        }
        QStringList actions;
        for (const auto action : outcome->recoveryOptions) {
            if (action == DownloadRecovery::OtherSource)
                actions << i18n::text("fetch.download.recovery.other_source_action")
                               .arg(downloadSourceName(other));
            else
                actions << downloadRecoveryName(action);
        }
        outcome->recoveryHintMessage = i18n::message(
            "fetch.download.recovery.locked_hint",
            {actions.join(i18n::text("fetch.list.ideographic_comma"))});
        outcome->recoveryHint = outcome->recoveryHintMessage.render();
        outcome->failureMessage = i18n::message(
            "fetch.download.failure.with_recovery",
            {label, item.relativePath, reason, outcome->recoveryHint});
        outcome->failure = outcome->failureMessage.render();
    };

    // 玩家提供的本地补件：只核对清单声明的内容标识，不向任何来源发出请求。
    if (!recovery.localFile.isEmpty()) {
        if (!outcome->identityKnown) {
            outcome->failureKind = DownloadFailureKind::Checksum;
            outcome->paused = true;
            outcome->recoveryOptions = {DownloadRecovery::LocalFile, DownloadRecovery::Retry};
            outcome->recoveryHintMessage =
                i18n::message("fetch.download.local.no_identity");
            outcome->recoveryHint = outcome->recoveryHintMessage.render();
            outcome->failureMessage = i18n::message(
                "fetch.download.local.no_identity_failure",
                {label, item.relativePath, outcome->recoveryHint});
            outcome->failure = outcome->failureMessage.render();
            return false;
        }
        if (!fileMatches(recovery.localFile, item.sha1, item.size, item.md5)) {
            outcome->failureKind = DownloadFailureKind::Checksum;
            outcome->paused = true;
            outcome->recoveryOptions = {DownloadRecovery::LocalFile, DownloadRecovery::Retry};
            if (sourceProvidesCategory(other, item.category))
                outcome->recoveryOptions << DownloadRecovery::OtherSource;
            outcome->recoveryHintMessage = i18n::message(
                "fetch.download.local.mismatch_hint", {downloadSourceName(preferred)});
            outcome->recoveryHint = outcome->recoveryHintMessage.render();
            outcome->failureMessage = i18n::message(
                "fetch.download.local.mismatch_failure",
                {label, item.relativePath, outcome->recoveryHint});
            outcome->failure = outcome->failureMessage.render();
            return false;
        }
        QFile::remove(partPath);
        if (!QDir().mkpath(QFileInfo(partPath).absolutePath())
            || !QFile::copy(recovery.localFile, partPath)) {
            outcome->failureKind = DownloadFailureKind::Io;
            outcome->paused = true;
            outcome->recoveryOptions = {DownloadRecovery::LocalFile, DownloadRecovery::Retry};
            outcome->recoveryHintMessage = i18n::message("fetch.download.local.copy_failed");
            outcome->recoveryHint = outcome->recoveryHintMessage.render();
            outcome->failureMessage = i18n::message(
                "fetch.download.failure.plain",
                {label, item.relativePath, outcome->recoveryHint});
            outcome->failure = outcome->failureMessage.render();
            return false;
        }
        QString localError;
        DownloadFailureKind localErrorKind = DownloadFailureKind::Io;
        if (!publishPart(partPath, finalPath, item, &localError, &localErrorKind)) {
            QFile::remove(partPath);
            outcome->failureKind = localErrorKind;
            outcome->paused = true;
            outcome->recoveryOptions = {DownloadRecovery::LocalFile, DownloadRecovery::Retry};
            outcome->recoveryHintMessage = i18n::message("fetch.download.local.retry_hint");
            outcome->recoveryHint = outcome->recoveryHintMessage.render();
            outcome->failureMessage = i18n::message(
                "fetch.download.local.publish_failed",
                {label, item.relativePath, localError, outcome->recoveryHint});
            outcome->failure = outcome->failureMessage.render();
            return false;
        }
        outcome->downloaded = true;
        outcome->local = true;
        outcome->source = preferred;
        outcome->bytes = item.size >= 0 ? item.size : QFileInfo(finalPath).size();
        return true;
    }

    // 再处理上次安装被中断留下的 <目标>.old/.part：能用通过校验的内容就直接完成生效，
    // 否则保留可继续的内容，不把坏文件当成可用资源。
    const auto leftover = recoverDownloadTarget(root, item);
    if (leftover.activated || leftover.restored) outcome->recovered = true;
    if (fileMatches(finalPath, item.sha1, item.size, item.md5)) {
        outcome->reused = true;
        outcome->bytes = QFileInfo(finalPath).size();
        clearTransferState(finalPath);
        return true;
    }

    TransferState state;
    {
        const QFileInfo partInfo(partPath);
        if (partInfo.isFile() && partInfo.size() > 0) {
            state.offset = partInfo.size();
            readTransferMeta(finalPath, &state.validator, &state.totalSize);
        }
        // 只有能确认内容标识（清单 SHA1 或来源给出的 ETag/Last-Modified）时才敢
        // 拼接断点；否则不能保证新旧内容一致，重新取得该文件更安全。
        if (state.offset > 0
            && (item.size < 0
                || state.offset > item.size
                || (item.sha1.isEmpty() && item.md5.isEmpty() && state.validator.isEmpty()))) {
            clearTransferState(finalPath);
            state = TransferState{};
        }
        if (state.offset > 0 && item.size >= 0 && state.offset == item.size) {
            // 内容已经完整，只是上次没来得及生效：先校验再生效，不重新下载。
            QString publishError;
            if (publishPart(partPath, finalPath, item, &publishError)) {
                outcome->downloaded = true;
                outcome->recovered = true;
                outcome->bytes = item.size;
                return true;
            }
            state = TransferState{};
        }
    }
    qint64 offset = state.offset;
    QByteArray validator = state.validator;

    auto targets = downloadTargets(item.url, preferred, item.category);
    const bool allowSwitch = options.allowSourceSwitch || recovery.allowOtherSource;
    // 换源前必须能确认内容标识（清单声明的 SHA1）。没有可验证标识时不向另一来源
    // 请求，避免把无法校验的内容当成可用文件。
    if (!allowSwitch) {
        // 锁定来源：只允许首选来源提供该文件，未授权的来源一个请求也不发。
        QVector<DownloadSourceTarget> limited;
        for (const auto &target : targets) {
            if (target.source == preferred) limited.append(target);
        }
        targets = limited;
        if (targets.isEmpty()) {
            pauseForLock(DownloadFailureKind::Missing,
                         i18n::text("fetch.download.locked.unavailable")
                             .arg(downloadSourceName(preferred),
                                  item.category.isEmpty() ? label : installCategoryDisplayName(item.category)));
            return false;
        }
    }
    if (!outcome->identityKnown && targets.size() > 1)
        targets = targets.mid(0, 1);
    // 后续文件优先健康源：慢源冷却中的来源排到后面，其余保持首选在前。
    targets = orderedTargets(targets);
    const auto preferredUrl = sourceUrl(item.url, preferred);
    const int attemptsPerSource = qMax(1, options.retries + 1);
    QString lastError;
    bool lastErrorWasRateLimit = false;
    DownloadFailureKind lastFailureKind = DownloadFailureKind::Unknown;
    QString lastAttemptedUrl;
    // 大文件且清单声明了内容标识时先尝试 Range 分块；不支持 206、429 或分块中断时
    // 清理分块残留并继续走下面的单连接顺序下载，不改校验与锁定源语义。
    // 上次分块中断时 .part.meta 会记录已完成区间：即使 .part 尚未达到完整大小，
    // 也优先按区间续传，而不是把 .part 当成单连接断点。
    bool stopAll = false;
    ChunkMeta existing;
    // 分块只在允许换源（非锁定单源）、≥ 阈值、有校验值、非锁定时启用。
    // 只有本次确实会走 Range 分块的大文件，才把 .part.meta 的已完成区间当作分块断点；
    // 单连接续传同样把已完成前缀写进 meta，不能因此把 offset 归零（否则小文件取消后
    // 再次安装会从头下载而不是续传）。
    const bool chunkEligible = allowSwitch && options.chunked
        && item.size >= options.chunkThresholdBytes && outcome->identityKnown
        && !targets.isEmpty();
    const bool hasChunkRanges = chunkEligible && readChunkMeta(finalPath, &existing)
        && !existing.completed.isEmpty() && existing.totalSize == item.size;
    if (hasChunkRanges) offset = 0;
    if (chunkEligible && offset == 0) {
        if (hasChunkRanges) validator = existing.validator;
        QString chunkError;
        DownloadSource chunkSource = targets.first().source;
        QUrl chunkUrl = targets.first().url;
        lastAttemptedUrl = chunkUrl.toString();
        const auto attempt = fetchChunked(partPath, finalPath, targets, validator, item.size,
                                          fetch, options, outcome, inFlightDelta, &chunkSource,
                                          &chunkUrl, &chunkError);
        if (attempt == ChunkAttempt::Success) {
            QString publishError;
            DownloadFailureKind publishErrorKind = DownloadFailureKind::Io;
            if (publishPart(partPath, finalPath, item, &publishError, &publishErrorKind)) {
                outcome->downloaded = true;
                outcome->source = chunkSource;
                outcome->switched = chunkSource != preferred && chunkUrl != preferredUrl;
                outcome->resolvedUrl = chunkUrl.toString();
                outcome->bytes = item.size;
                return true;
            }
            lastError = publishError;
            lastFailureKind = publishErrorKind;
            clearTransferState(finalPath);
        } else if (attempt == ChunkAttempt::Cancelled) {
            outcome->cancelled = true;
            lastError = i18n::text("fetch.cancelled");
            lastFailureKind = DownloadFailureKind::Cancelled;
            stopAll = true;
        } else {
            lastError = chunkError.isEmpty() ? i18n::text("fetch.download.chunk.fetch_failed") : chunkError;
            lastFailureKind = classifyFetchError(lastError);
            clearTransferState(finalPath);
            // 分块阶段若已判定慢源，健康度已更新：顺序下载按健康顺序重排来源。
            targets = orderedTargets(targets);
            offset = 0;
            validator.clear();
        }
    }
    // 慢源中止后先换到另一来源；若另一来源也失败，再给慢源一次不被中止的机会，
    // 避免一次瞬时慢启动把原本可完成的文件判死。
    QVector<DownloadSourceTarget> slowAbortedTargets;
    bool disableSlow = false;
    for (int pass = 0; pass < 2 && !stopAll; ++pass) {
        if (pass == 1) {
            if (slowAbortedTargets.isEmpty() || cancelled()) break;
            targets = slowAbortedTargets;
            slowAbortedTargets.clear();
            disableSlow = true;
        }
        for (int index = 0; index < targets.size() && !stopAll; ++index) {
        if (cancelled()) {
            outcome->cancelled = true;
            lastError = i18n::text("fetch.cancelled");
            lastFailureKind = DownloadFailureKind::Cancelled;
            break;
        }
        const auto source = targets.at(index).source;
        const auto url = targets.at(index).url;
        lastAttemptedUrl = url.toString();
        if (index > 0 && options.sourceSwitchDelayMs > 0
            && !sleepCancellable(options.sourceSwitchDelayMs, cancel)) {
            outcome->cancelled = true;
            lastError = i18n::text("fetch.cancelled");
            lastFailureKind = DownloadFailureKind::Cancelled;
            break;
        }
        for (int attempt = 0; attempt < attemptsPerSource; ++attempt) {
            if (cancelled()) {
                outcome->cancelled = true;
                lastError = i18n::text("fetch.cancelled");
                lastFailureKind = DownloadFailureKind::Cancelled;
                stopAll = true;
                break;
            }
            if (attempt > 0) {
                const int delay = lastErrorWasRateLimit ? options.rateLimitDelayMs * attempt
                                                        : options.retryDelayMs;
                if (delay > 0 && !sleepCancellable(delay, cancel)) {
                    outcome->cancelled = true;
                    lastError = i18n::text("fetch.cancelled");
                    lastFailureKind = DownloadFailureKind::Cancelled;
                    stopAll = true;
                    break;
                }
            }
            ++outcome->attempts;
            lastErrorWasRateLimit = false;
            const qint64 round = offset;
            // 内容已经完整（上次校验通过但没来得及生效，或生效失败后重试）：
            // 先重试生效，不再向来源要一遍同样的内容。
            const qint64 completeSize = item.size >= 0 ? item.size : state.totalSize;
            if (round > 0 && completeSize >= 0 && round == completeSize) {
                QString publishError;
                DownloadFailureKind publishErrorKind = DownloadFailureKind::Io;
                if (publishPart(partPath, finalPath, item, &publishError, &publishErrorKind)) {
                    outcome->downloaded = true;
                    outcome->source = source;
                    outcome->switched = source != preferred && url != preferredUrl;
                    outcome->resolvedUrl = lastAttemptedUrl;
                    outcome->bytes = completeSize;
                    return true;
                }
                lastError = publishError;
                lastFailureKind = publishErrorKind;
                if (QFileInfo(partPath).isFile()) {
                    offset = QFileInfo(partPath).size();
                    saveTransferState(finalPath,
                                      TransferState{offset, validator, state.totalSize});
                } else {
                    offset = 0;
                    validator.clear();
                }
                continue;
            }
            DownloadResume resume;
            resume.offset = round;
            resume.validator = validator;
            resume.partPath = partPath;
            resume.cancel = cancel;
            resume.rateLimitKBps = options.rateLimitKBps;
            // 自动模式按慢换源：观测窗口内吞吐低于阈值时中止本来源并换到下一来源。
            // 锁定来源（只剩一个目标）、无校验值（已截断为单目标）、限速下载不触发。
            // 小于观测窗口内阈值字节数的文件不参与慢源判定：小文件不应因首字节延迟
            // 被误判为慢源而换源（换到另一个来源反而更慢或触发超时）。
            const qint64 minSlowBytes =
                options.slowSourceMinBytesPerSec * options.slowSourceWindowMs / 1000;
            const bool slowEligible = options.slowSourceSwitch && options.slowSourceWindowMs > 0
                && options.slowSourceMinBytesPerSec > 0 && options.rateLimitKBps <= 0
                && !disableSlow && (item.size < 0 || item.size > minSlowBytes)
                && index + 1 < targets.size() && !cancelled();
            QElapsedTimer attemptTimer;
            attemptTimer.start();
            qint64 attemptReceived = 0;
            bool slowThisAttempt = false;
            resume.onProgress = [&](qint64 received) -> bool {
                if (cancelled()) return true;
                if (received > attemptReceived) {
                    const qint64 delta = received - attemptReceived;
                    attemptReceived = received;
                    addReceived(delta);
                }
                if (!slowEligible) return false;
                const qint64 elapsed = attemptTimer.elapsed();
                if (elapsed >= options.slowSourceWindowMs
                    && attemptReceived * 1000 < options.slowSourceMinBytesPerSec * elapsed) {
                    slowThisAttempt = true;
                    return true;
                }
                return false;
            };
            DownloadResponse response;
            QString error;
            bool fetched = false;
            {
                // 全局连接预算：每次文件/续传请求占用一个名额，完成后立即归还。
                ConnectionPermit permit(cancel);
                if (!permit.held) {
                    outcome->cancelled = true;
                    lastError = i18n::text("fetch.cancelled");
                    lastFailureKind = DownloadFailureKind::Cancelled;
                    stopAll = true;
                    break;
                }
                fetched = fetch(url, resume, &response, &error);
            }
            if (!fetched) {
                lastError = error.isEmpty() ? i18n::text("fetch.download.fetch_failed") : error;
                lastErrorWasRateLimit = rateLimited(lastError);
                lastFailureKind = classifyFetchError(lastError);
                // 真实中断时取数实现可能已经收到部分内容：把它落成断点，下一轮从这里继续。
                const qint64 received = response.streamed ? response.streamedBytes
                                                           : response.body.size();
                if (received > 0) {
                    const bool append = round > 0 && response.partial;
                    QString writeError;
                    if (response.streamed || writePart(partPath, response.body, append, &writeError)) {
                        offset = QFileInfo(partPath).size();
                        if (!response.validator.isEmpty()) {
                            if (round > 0 && !validator.isEmpty()
                                && validator != response.validator) {
                                // 同一次续传里内容标识变了：拼接的内容不可信，重新取得该文件。
                                clearTransferState(finalPath);
                                offset = 0;
                                validator.clear();
                            } else {
                                validator = response.validator;
                            }
                        }
                        saveTransferState(finalPath, TransferState{offset, validator,
                                                                   response.totalSize});
                    } else {
                        lastError = writeError;
                        lastFailureKind = DownloadFailureKind::Io;
                    }
                }
                // 断点已失效（例如文件在服务端被替换）：丢掉 .part，下一轮从头开始。
                if (round > 0 && lastError.contains(QStringLiteral("416"))) {
                    clearTransferState(finalPath);
                    offset = 0;
                    validator.clear();
                }
                if (cancelled() || response.cancelled) {
                    // 取消：保留已写入的 .part/.part.meta 断点，不计为失败。
                    outcome->cancelled = true;
                    lastError = i18n::text("fetch.cancelled");
                    lastFailureKind = DownloadFailureKind::Cancelled;
                    stopAll = true;
                    break;
                }
                if (slowThisAttempt) {
                    // 慢源：已收字节已落成断点，标记来源不健康并立即换到下一来源。
                    slowAbortedTargets.append(DownloadSourceTarget{source, url});
                    markSourceSlow(source);
                    lastError = i18n::text("fetch.download.slow_switched")
                                    .arg(downloadSourceName(source));
                    lastFailureKind = DownloadFailureKind::Timeout;
                    ++outcome->attempts;
                    break;
                }
                continue;
            }
            // 服务端忽略 Range（200 返回完整内容）：从头写入，不把完整内容追加到断点后面。
            bool append = round > 0 && response.partial;
            if (round > 0 && !response.partial) {
                lastFailureKind = DownloadFailureKind::None;
                append = false;
                offset = 0;
                validator.clear();
            } else if (round > 0 && !validator.isEmpty() && !response.validator.isEmpty()
                       && validator != response.validator) {
                // 来源内容已变化：旧断点与新内容不能拼接，重新取得这个文件。
                clearTransferState(finalPath);
                offset = 0;
                validator.clear();
                lastFailureKind = DownloadFailureKind::Incomplete;
                lastError = i18n::text("fetch.download.content_changed").arg(label);
                continue;
            }
            QString writeError;
            if (!response.streamed && !writePart(partPath, response.body, append, &writeError)) {
                lastError = writeError;
                lastFailureKind = DownloadFailureKind::Io;
                continue;
            }
            offset = QFileInfo(partPath).size();
            if (!response.validator.isEmpty()) validator = response.validator;
            const qint64 expected = item.size >= 0 ? item.size : response.totalSize;
            if (expected >= 0 && offset < expected) {
                saveTransferState(finalPath,
                                  TransferState{offset, validator, response.totalSize});
                lastError = i18n::text("fetch.download.incomplete_bytes")
                                .arg(item.relativePath, QString::number(offset),
                                     QString::number(expected));
                lastFailureKind = DownloadFailureKind::Incomplete;
                continue;
            }
            if (item.size < 0 && response.partial && response.totalSize < 0) {
                lastError = i18n::text("fetch.download.incomplete").arg(item.relativePath);
                lastFailureKind = DownloadFailureKind::Incomplete;
                saveTransferState(finalPath,
                                  TransferState{offset, validator, response.totalSize});
                continue;
            }
            QString publishError;
            DownloadFailureKind publishErrorKind = DownloadFailureKind::Io;
            if (publishPart(partPath, finalPath, item, &publishError, &publishErrorKind)) {
                outcome->downloaded = true;
                outcome->source = source;
                // 仅当地址确实换了来源才算换源：未镜像发布方的两个来源解析成同一地址。
                outcome->switched = source != preferred && url != preferredUrl;
                outcome->resolvedUrl = url.toString();
                outcome->bytes = item.size >= 0 ? item.size : QFileInfo(finalPath).size();
                markSourceSucceeded(source);
                return true;
            }
            // 校验失败的内容已被删除，下一轮从零开始；生效失败时保留已下载的内容，
            // 下一轮先重试生效，不必重新消耗流量。
            lastError = publishError;
            lastFailureKind = publishErrorKind;
            if (QFileInfo(partPath).isFile()) {
                offset = QFileInfo(partPath).size();
                saveTransferState(finalPath,
                                  TransferState{offset, validator, response.totalSize});
            } else {
                offset = 0;
                validator.clear();
            }
        }
        // 本来源的尝试全部失败：记录健康度（429 单独记录并已按退避重试，不据此换源）。
        if (!(cancelled() || outcome->cancelled)) {
            if (lastErrorWasRateLimit) markSourceRateLimited(source);
            else markSourceFailed(source);
        }
        }
    }
    // 失败收尾：上次中断把原目标挪成了 <目标>.old，若还没能生效，就把它放回去，
    // 保证原有可用文件不会因为一次失败而丢失；断点内容保留给下一次继续。
    const auto backupPath = finalPath + QStringLiteral(".old");
    if (!QFileInfo::exists(finalPath) && QFileInfo(backupPath).isFile())
        QFile::rename(backupPath, finalPath);
    QStringList sourceNames;
    for (const auto &target : targets) sourceNames << downloadSourceName(target.source);
    outcome->failureKind = lastFailureKind;
    outcome->resolvedUrl = lastAttemptedUrl;
    if (outcome->cancelled) {
        outcome->failureKind = DownloadFailureKind::Cancelled;
        outcome->failureMessage = i18n::message("fetch.cancelled");
        outcome->failure = outcome->failureMessage.render();
        return false;
    }
    const auto failureText = lastError.isEmpty() ? i18n::text("fetch.common.unknown_error") : lastError;
    if (!options.allowSourceSwitch && !recovery.allowOtherSource) {
        pauseForLock(lastFailureKind,
                     i18n::text("fetch.download.locked.verify_failed")
                         .arg(downloadSourceName(preferred), failureText));
        return false;
    }
    const auto action = sourceNames.size() > 1
        ? i18n::text("fetch.download.sources.both").arg(sourceNames.first(), sourceNames.last())
        : sourceNames.first();
    outcome->failureMessage = i18n::message(
        "fetch.download.failure.verified_failed",
        {label, item.relativePath, action, failureText});
    outcome->failure = outcome->failureMessage.render();
    return false;
}

} // namespace

QString installCategoryDisplayName(const QString &category)
{
    if (category.isEmpty()) return category;
    // 静态类别：机器值是内置简中原值，展示时按稳定键译为当前语言。
    static const char *const keys[] = {
        "install.category.manifest",
        "install.category.versionBody",
        "install.category.client",
        "install.category.libraries",
        "install.category.assetIndex",
        "install.category.assets",
        "install.category.logging",
        "install.category.javaRuntime",
        "install.category.javaRuntimeManifest",
        "install.category.loaderMetadata",
        "install.category.loaderDescription",
        "install.category.fabricApi",
        "install.category.optifinePackage",
        "install.category.optifineProduct",
        "install.category.optifineModPlaced",
        "loaders.category.fabric_api",
        "loaders.category.fabric_libraries",
        "loaders.category.fabric_loader",
        "loaders.category.legacy_fabric_libraries",
        "loaders.category.legacy_fabric_loader",
        "loaders.category.liteloader_libraries",
        "loaders.category.liteloader_loader",
        "loaders.category.loader_description",
        "loaders.category.quilt_libraries",
        "loaders.category.quilt_loader",
        "loaders.meta_category.fabric",
        "loaders.meta_category.forge",
        "loaders.meta_category.generic",
        "loaders.meta_category.legacy_fabric",
        "loaders.meta_category.neoforge",
        "loaders.meta_category.neoforge_checksum",
        "loaders.meta_category.neoforge_installer_signature",
        "loaders.meta_category.quilt",
        "opti.install.category.base_game_reuse",
        "opti.install.category.package",
        "opti.install.category.artifacts",
        "forge.neoforge.install.category.installer_deps",
    };
    for (const char *key : keys) {
        if (category == i18n::source(key)) return i18n::text(key);
    }
    // 动态类别：Forge/NeoForge 安装器与 OptiFine 模组安装包。机器值由同一模板与加载器名
    // 生成，展示时用当前语言的模板重算，加载器名原样保留。
    static const char *const families[] = {"Forge", "NeoForge"};
    for (const char *family : families) {
        const QString loader = QString::fromLatin1(family);
        if (category == i18n::source("forge.category.installer").arg(loader))
            return i18n::text("forge.category.installer").arg(loader);
        if (category == i18n::source("install.category.optifinePackageMod").arg(loader))
            return i18n::text("install.category.optifinePackageMod").arg(loader);
    }
    return category;
}

bool activateStagedFile(const QString &stagedPath, const QString &finalPath, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (!QFileInfo(stagedPath).isFile())
        return fail(i18n::text("fetch.download.activate.staged_missing").arg(stagedPath));
    if (!QDir().mkpath(QFileInfo(finalPath).absolutePath()))
        return fail(i18n::text("fetch.download.activate.mkdir_failed")
                        .arg(QFileInfo(finalPath).absolutePath()));

    // 暂存文件与目标不在同一文件系统时，先把内容复制到目标目录内的临时文件，
    // 最后一步永远是同一目录里的改名，不会出现「原目标已删除、新内容没到位」。
    QString incoming = stagedPath;
    bool copied = false;
    if (QFileInfo(stagedPath).absolutePath() != QFileInfo(finalPath).absolutePath()) {
        incoming = finalPath + QStringLiteral(".incoming");
        QFile::remove(incoming);
        if (!QFile::copy(stagedPath, incoming))
            return fail(i18n::text("fetch.download.activate.copy_failed")
                            .arg(QFileInfo(finalPath).absolutePath()));
        copied = true;
    }

    const auto backupPath = finalPath + QStringLiteral(".old");
    const bool hadTarget = QFileInfo::exists(finalPath);
    if (hadTarget) {
        // 上一次生效留下的备份只有在目标仍然存在时才是多余的；清理失败就停下来，
        // 不冒险动目标文件。
        if (QFileInfo::exists(backupPath) && !QFile::remove(backupPath)) {
            if (copied) QFile::remove(incoming);
            return fail(i18n::text("fetch.download.activate.cleanup_backup_failed").arg(backupPath));
        }
        if (!QFile::rename(finalPath, backupPath)) {
            if (copied) QFile::remove(incoming);
            return fail(i18n::text("fetch.download.activate.backup_failed").arg(finalPath));
        }
    }
    if (!QFile::rename(incoming, finalPath)) {
        if (hadTarget) QFile::rename(backupPath, finalPath);
        if (copied) QFile::remove(incoming);
        return fail(i18n::text("fetch.download.activate.move_failed").arg(stagedPath));
    }
    // 生效后遗留的备份（不论目标原本是否存在）都已被新内容取代。
    QFile::remove(backupPath);
    if (copied) QFile::remove(stagedPath);
    return true;
}

DownloadRecoveryOutcome recoverDownloadTarget(const QString &root, const DownloadItem &item)
{
    DownloadRecoveryOutcome outcome;
    outcome.relativePath = item.relativePath;
    if (root.isEmpty() || item.relativePath.isEmpty() || !mcmeta::safeRelative(item.relativePath))
        return outcome;
    const QString finalPath = QDir(root).filePath(item.relativePath);
    const QString partPath = finalPath + QStringLiteral(".part");
    const QString backupPath = finalPath + QStringLiteral(".old");
    const bool hasFinal = QFileInfo(finalPath).isFile();
    const bool hasPart = QFileInfo(partPath).isFile();
    const bool hasBackup = QFileInfo::exists(backupPath);

    if (hasFinal) {
        if (hasBackup) {
            if (fileMatches(finalPath, item.sha1, item.size, item.md5)) {
                // 生效已完成，只是上次没来得及删除备份。
                if (QFile::remove(backupPath)) {
                    outcome.discarded = true;
                    outcome.note = i18n::text("fetch.download.recover.cleaned_backup")
                                       .arg(item.relativePath);
                }
            } else if (fileMatches(backupPath, item.sha1, item.size, item.md5)) {
                // 目标不是声明的可用内容，备份才是：恢复上次仍在的可用文件。
                QFile::remove(finalPath);
                if (QFile::rename(backupPath, finalPath)) {
                    outcome.restored = true;
                    outcome.note = i18n::text("fetch.download.recover.restored")
                                       .arg(item.relativePath);
                }
            } else {
                QFile::remove(backupPath);
                outcome.discarded = true;
            }
        }
        if (hasPart && fileMatches(finalPath, item.sha1, item.size, item.md5)) {
            // 目标已是声明的可用内容：未完成内容是上次中断的残留，不能拼到目标上。
            clearTransferState(finalPath);
            outcome.discarded = true;
        }
        return outcome;
    }

    if (hasPart) {
        // 上次在「旧目标已挪开、新内容尚未生效」之间中断：未完成内容通过校验时直接
        // 完成生效；没下完的内容保留，下一次从断点继续。
        const auto partSize = QFileInfo(partPath).size();
        const bool complete = item.size >= 0
            ? partSize == item.size
            : (!item.sha1.isEmpty() || !item.md5.isEmpty())
                && fileMatches(partPath, item.sha1, -1, item.md5);
        if (complete) {
            QString publishError;
            if (publishPart(partPath, finalPath, item, &publishError)) {
                outcome.activated = true;
                outcome.note = i18n::text("fetch.download.recover.activated")
                                   .arg(item.relativePath);
                return outcome;
            }
        }
    }
    if (hasBackup) {
        if (fileMatches(backupPath, item.sha1, item.size, item.md5)) {
            if (QFile::rename(backupPath, finalPath)) {
                outcome.restored = true;
                outcome.note = i18n::text("fetch.download.recover.restored")
                                   .arg(item.relativePath);
            }
        } else if (!hasPart) {
            QFile::remove(backupPath);
            outcome.discarded = true;
        }
        // 仍有未完成内容时保留备份：续传可能失败，那时备份是唯一可恢复的旧文件。
    }
    return outcome;
}

QString downloadSourceName(DownloadSource source)
{
    return source == DownloadSource::BmclApi ? QStringLiteral("BMCLAPI")
                                             : i18n::text("fetch.source.official");
}

QString downloadSourceKey(DownloadSource source)
{
    return source == DownloadSource::BmclApi ? QStringLiteral("bmclapi")
                                             : QStringLiteral("official");
}

QString downloadSourceModeKey(DownloadSourceMode mode)
{
    switch (mode) {
    case DownloadSourceMode::Auto: return QStringLiteral("auto");
    case DownloadSourceMode::OfficialOnly: return QStringLiteral("official-only");
    case DownloadSourceMode::BmclApiOnly: return QStringLiteral("bmclapi-only");
    }
    return QStringLiteral("auto");
}

QString downloadSourceModeName(DownloadSourceMode mode)
{
    switch (mode) {
    case DownloadSourceMode::Auto: return i18n::text("fetch.source.mode.auto");
    case DownloadSourceMode::OfficialOnly: return i18n::text("fetch.source.mode.official_only");
    case DownloadSourceMode::BmclApiOnly: return i18n::text("fetch.source.mode.bmclapi_only");
    }
    return i18n::text("fetch.source.mode.auto");
}

bool parseDownloadSourceMode(const QString &value, DownloadSourceMode *mode)
{
    const auto key = value.trimmed().toLower();
    if (key == QStringLiteral("auto")) *mode = DownloadSourceMode::Auto;
    else if (key == QStringLiteral("official") || key == QStringLiteral("official-only"))
        *mode = DownloadSourceMode::OfficialOnly;
    else if (key == QStringLiteral("bmclapi") || key == QStringLiteral("bmclapi-only"))
        *mode = DownloadSourceMode::BmclApiOnly;
    else return false;
    return true;
}

DownloadSourcePolicy::DownloadSourcePolicy(DownloadSource preferred) : preferred(preferred)
{
}

DownloadSourcePolicy DownloadSourcePolicy::automatic(DownloadSource preferred)
{
    DownloadSourcePolicy policy;
    policy.mode = DownloadSourceMode::Auto;
    policy.preferred = preferred;
    return policy;
}

DownloadSourcePolicy DownloadSourcePolicy::locked(DownloadSource source)
{
    DownloadSourcePolicy policy;
    policy.preferred = source;
    policy.mode = source == DownloadSource::BmclApi ? DownloadSourceMode::BmclApiOnly
                                                    : DownloadSourceMode::OfficialOnly;
    return policy;
}

QString DownloadSourcePolicy::key() const
{
    return downloadSourceModeKey(mode);
}

QString DownloadSourcePolicy::name() const
{
    switch (mode) {
    case DownloadSourceMode::Auto:
        return i18n::text("fetch.source.mode.auto_preferred").arg(downloadSourceName(preferred));
    case DownloadSourceMode::OfficialOnly:
        return i18n::text("fetch.source.mode.official_only");
    case DownloadSourceMode::BmclApiOnly:
        return i18n::text("fetch.source.mode.bmclapi_only");
    }
    return downloadSourceModeName(mode);
}

bool parseDownloadSource(const QString &value, DownloadSource *source)
{
    const auto key = value.trimmed().toLower();
    if (key == QStringLiteral("official") || key == QStringLiteral("mojang")) {
        *source = DownloadSource::Official;
        return true;
    }
    if (key == QStringLiteral("bmclapi")) {
        *source = DownloadSource::BmclApi;
        return true;
    }
    return false;
}

DownloadSource downloadSourceFromEnvironment()
{
    DownloadSource source = DownloadSource::Official;
    const auto value = qEnvironmentVariable("LAUNCHER_SOURCE").trimmed();
    if (!value.isEmpty() && !parseDownloadSource(value, &source)) {
        return DownloadSource::Official;
    }
    return source;
}

namespace {

constexpr int kSourcePreferenceSchema = 1;

QString defaultSourcePreferenceFile()
{
    auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) base = QDir::home().filePath(QStringLiteral(".local-launcher"));
    return base + QStringLiteral("/source.json");
}

} // namespace

SourcePreferenceStore::SourcePreferenceStore(QString filePath)
    : path(filePath.isEmpty() ? defaultSourcePreferenceFile() : filePath)
{
    load();
}

DownloadSourcePolicy SourcePreferenceStore::policy(DownloadSource preferred) const
{
    switch (current) {
    case DownloadSourceMode::Auto:
        return DownloadSourcePolicy::automatic(preferred);
    case DownloadSourceMode::OfficialOnly:
        return DownloadSourcePolicy::locked(DownloadSource::Official);
    case DownloadSourceMode::BmclApiOnly:
        return DownloadSourcePolicy::locked(DownloadSource::BmclApi);
    }
    return DownloadSourcePolicy::automatic(preferred);
}

bool SourcePreferenceStore::load()
{
    current = DownloadSourceMode::Auto;
    saved = false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject()) return false;
    const auto root = document.object();
    if (root.value(QStringLiteral("schema")).toInt() != kSourcePreferenceSchema) return false;
    DownloadSourceMode loaded = DownloadSourceMode::Auto;
    if (!parseDownloadSourceMode(root.value(QStringLiteral("mode")).toString(), &loaded))
        return false;
    current = loaded;
    saved = true;
    return true;
}

bool SourcePreferenceStore::save(DownloadSourceMode mode, QString *error)
{
    const QJsonObject root{{QStringLiteral("schema"), kSourcePreferenceSchema},
                           {QStringLiteral("mode"), downloadSourceModeKey(mode)}};
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        if (error) *error = i18n::text("fetch.download.error.mkdir_failed").arg(info.absolutePath());
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = i18n::text("fetch.source.store.write_failed").arg(path);
        return false;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (error) *error = i18n::text("fetch.source.store.save_failed").arg(path);
        return false;
    }
    current = mode;
    saved = true;
    return true;
}

QString downloadProfileKey(DownloadProfile profile)
{
    switch (profile) {
    case DownloadProfile::LowFootprint: return QStringLiteral("low-footprint");
    case DownloadProfile::Fast: return QStringLiteral("fast");
    case DownloadProfile::Balanced: break;
    }
    return QStringLiteral("balanced");
}

QString downloadProfileName(DownloadProfile profile)
{
    switch (profile) {
    case DownloadProfile::LowFootprint: return i18n::text("fetch.download.profile.low");
    case DownloadProfile::Fast: return i18n::text("fetch.download.profile.fast");
    case DownloadProfile::Balanced: break;
    }
    return i18n::text("fetch.download.profile.balanced");
}

bool parseDownloadProfile(const QString &value, DownloadProfile *profile)
{
    if (!profile) return false;
    const auto normalized = value.trimmed().toLower();
    if (normalized == QStringLiteral("balanced") || normalized == QStringLiteral("balance")
        || normalized == QStringLiteral("default")) {
        *profile = DownloadProfile::Balanced;
        return true;
    }
    if (normalized == QStringLiteral("low-footprint") || normalized == QStringLiteral("lowfootprint")
        || normalized == QStringLiteral("low")) {
        *profile = DownloadProfile::LowFootprint;
        return true;
    }
    if (normalized == QStringLiteral("fast") || normalized == QStringLiteral("high")) {
        *profile = DownloadProfile::Fast;
        return true;
    }
    return false;
}

void applyDownloadProfile(DownloadProfile profile, DownloadOptions *options)
{
    if (!options) return;
    options->profile = profile;
    int concurrency = kBalancedFileConcurrency;
    int chunks = kBalancedChunkConcurrency;
    switch (profile) {
    case DownloadProfile::LowFootprint:
        concurrency = kLowFootprintFileConcurrency;
        chunks = kLowFootprintChunkConcurrency;
        break;
    case DownloadProfile::Fast:
        concurrency = kFastFileConcurrency;
        chunks = kFastChunkConcurrency;
        break;
    case DownloadProfile::Balanced:
        break;
    }
    // 只有仍为平衡档默认值的字段才替换：显式设置的并发/分块值优先。
    if (options->concurrency == kBalancedFileConcurrency) options->concurrency = concurrency;
    if (options->chunkCount == kBalancedChunkConcurrency) options->chunkCount = chunks;
}

namespace {
constexpr int kDownloadTuningSchema = 1;

QString defaultDownloadTuningFile()
{
    auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) base = QDir::home().filePath(QStringLiteral(".local-launcher"));
    return base + QStringLiteral("/download.json");
}
} // namespace

DownloadTuningStore::DownloadTuningStore(QString filePath)
    : path(filePath.isEmpty() ? defaultDownloadTuningFile() : filePath)
{
    load();
}

bool DownloadTuningStore::load()
{
    current = DownloadTuning{};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject()) return false;
    const auto root = document.object();
    if (root.value(QStringLiteral("schema")).toInt() != kDownloadTuningSchema) return false;
    DownloadProfile profile = DownloadProfile::Balanced;
    if (!parseDownloadProfile(root.value(QStringLiteral("profile")).toString(), &profile))
        return false;
    const int rate = root.value(QStringLiteral("rateLimitKBps")).toInt(0);
    if (rate < 0) return false;
    current.profile = profile;
    current.rateLimitKBps = rate;
    return true;
}

bool DownloadTuningStore::save(const DownloadTuning &tuning, QString *error)
{
    const int rate = qMax(0, tuning.rateLimitKBps);
    const QJsonObject root{{QStringLiteral("schema"), kDownloadTuningSchema},
                           {QStringLiteral("profile"), downloadProfileKey(tuning.profile)},
                           {QStringLiteral("rateLimitKBps"), rate}};
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        if (error) *error = i18n::text("fetch.download.error.mkdir_failed").arg(info.absolutePath());
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = i18n::text("fetch.download.tuning.write_failed").arg(path);
        return false;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (error) *error = i18n::text("fetch.download.tuning.save_failed").arg(path);
        return false;
    }
    current.profile = tuning.profile;
    current.rateLimitKBps = rate;
    return true;
}

void resetDownloadSourceHealth()
{
    auto &state = sourceHealthState();
    QMutexLocker lock(&state.mutex);
    for (auto &entry : state.entries) entry = SourceHealthEntry{};
}

bool sourceProvidesCategory(DownloadSource source, const QString &category)
{
    if (source == DownloadSource::Official) return true;
    // BMCLAPI 镜像 Mojang 发布的内容，但未镜像日志配置：实测 1.20.1 的
    // piston-data/v1/objects/<sha1>/client-1.12.xml 在 BMCLAPI 返回 404。
    if (category == i18n::source("install.category.logging")) return false;
    // BMCLAPI 也没有镜像 Quilt Meta 与 Quilt/Fabric Maven：2026-12-22 实测
    // /quilt-meta/v3/versions/loader/1.20.1、/maven/org/quiltmc/quilt-loader/...
    // 与 /maven/net/fabricmc/intermediary/... 均返回 404。Quilt 加载器及其依赖
    // 只能由发布方的官方来源提供；锁定 BMCLAPI 时按缺项处理，不改用其他来源。
    if (category == i18n::source("loaders.category.quilt_loader")
        || category == i18n::source("loaders.category.quilt_libraries"))
        return false;
    // Legacy Fabric Meta 与它使用的两个 Maven 也没有 BMCLAPI 镜像：2026-12-22
    // 实测 /maven/net/legacyfabric/intermediary/... 与 /maven/org/lwjgl/lwjgl/...
    // 均返回 404；Legacy Fabric 只由发布方官方来源提供，锁定 BMCLAPI 时按缺项处理。
    if (category == i18n::source("loaders.category.legacy_fabric_loader")
        || category == i18n::source("loaders.category.legacy_fabric_libraries")
        || category == i18n::source("loaders.meta_category.legacy_fabric"))
        return false;
    // BMCLAPI 镜像 NeoForge Maven 的安装器与 .asc 签名（2026-12-22 实测
    // /maven/net/neoforged/forge/...-installer.jar 与 .asc 可用），但没有同步
    // .sha1/.sha256 校验值（同目录的 .sha1 返回 404）。校验值只向官方源请求，
    // 不向镜像发一个注定缺失的请求；签名和安装器仍可由 BMCLAPI 提供。
    if (category == i18n::source("loaders.meta_category.neoforge_checksum")) return false;
    return true;
}

QVector<DownloadSource> downloadSourceOrder(DownloadSource preferred, const QString &category)
{
    QVector<DownloadSource> order;
    if (sourceProvidesCategory(preferred, category)) order.append(preferred);
    const auto other = preferred == DownloadSource::Official ? DownloadSource::BmclApi
                                                             : DownloadSource::Official;
    if (sourceProvidesCategory(other, category)) order.append(other);
    return order;
}

QVector<DownloadSourceTarget> downloadTargets(const QUrl &official, DownloadSource preferred,
                                              const QString &category)
{
    QVector<DownloadSourceTarget> targets;
    if (!official.isValid() || official.host().isEmpty()) {
        targets.append(DownloadSourceTarget{preferred, official});
        return targets;
    }
    for (const auto source : downloadSourceOrder(preferred, category)) {
        const auto url = sourceUrl(official, source);
        bool duplicate = false;
        for (const auto &target : targets) {
            if (target.url == url) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;
        // 未改写的地址仍由原发布方提供：来源标为官方源，同一地址只请求一次。
        const auto actual = source != DownloadSource::Official && url == official
            ? DownloadSource::Official
            : source;
        targets.append(DownloadSourceTarget{actual, url});
    }
    return targets;
}

// 只有瞬时错误才在同一来源上重试；404/403 等明确的缺项立刻交给换源或 gating。
bool retryableMetadataError(const QString &error)
{
    if (error.contains(QStringLiteral("404"))
        || error.contains(QStringLiteral("403"))
        || error.contains(QStringLiteral("Not Found"), Qt::CaseInsensitive))
        return false;
    if (rateLimited(error)) return true;
    if (QRegularExpression(QStringLiteral("\\b5[0-9]{2}\\b")).match(error).hasMatch())
        return true;
    return classifyFetchError(error) == DownloadFailureKind::Timeout;
}

DownloadMetadata downloadMetadataImpl(const QUrl &official, const QString &category,
                                      const DownloadSourcePolicy &policy,
                                      const DownloadJsonFetch &fetch, qint64 maxBytes,
                                      bool allowOtherSource, int retries,
                                      int retryDelayMs, int rateLimitDelayMs,
                                      const DownloadCancelPtr &cancel)
{
    DownloadMetadata meta;
    meta.category = category;
    meta.preferred = policy.preferred;
    meta.attemptedUrl = official.toString();
    auto setError = [&meta](const char *key, const QVariantList &args) {
        meta.errorMessage = i18n::message(key, args);
        meta.error = meta.errorMessage.render();
    };
    auto appendRecovery = [&meta](const char *key, const QVariantList &args) {
        const auto message = i18n::message(key, args);
        meta.recoveryMessages.append(message);
        meta.recovery.append(message.render());
    };
    auto markCancelled = [&meta]() {
        // 取消是机器状态：流程只认 cancelled 标志；说明文本仍按当前语言展示。
        meta.cancelled = true;
        meta.errorMessage = i18n::message("fetch.cancelled");
        meta.error = meta.errorMessage.render();
    };
    if (!fetch) {
        setError("fetch.download.metadata.not_configured", {});
        return meta;
    }
    if (cancelledNow(cancel)) {
        markCancelled();
        return meta;
    }
    const auto other = policy.preferred == DownloadSource::Official ? DownloadSource::BmclApi
                                                                   : DownloadSource::Official;
    const bool maySwitch = policy.allowsSourceSwitch() || allowOtherSource;
    QVector<DownloadSourceTarget> allowed;
    for (const auto &target : downloadTargets(official, policy.preferred, category)) {
        if (!maySwitch && target.source != policy.preferred) continue;
        allowed.append(target);
    }
    if (allowed.isEmpty()) {
        // 锁定来源不提供该类内容（例如 BMCLAPI 没有日志配置）：不发请求，直接说明缺项。
        meta.gated = true;
        setError("fetch.download.locked.unavailable",
                 {downloadSourceName(policy.preferred), installCategoryDisplayName(category)});
        appendRecovery("fetch.download.recovery.retry", {});
        if (maySwitch)
            appendRecovery("fetch.download.recovery.other_source",
                           {installCategoryDisplayName(category), downloadSourceName(other)});
        else
            appendRecovery("fetch.download.recovery.other_source_authorized",
                           {installCategoryDisplayName(category), downloadSourceName(other)});
        return meta;
    }
    QStringList failures;
    const int attemptsPerSource = qMax(1, retries + 1);
    for (const auto &target : allowed) {
        if (cancelledNow(cancel)) {
            meta.ok = false;
            meta.gated = false;
            markCancelled();
            return meta;
        }
        meta.attemptedUrl = target.url.toString();
        QString lastFailure;
        bool cancelledHere = false;
        for (int attempt = 0; attempt < attemptsPerSource; ++attempt) {
            if (cancelledNow(cancel)) {
                cancelledHere = true;
                break;
            }
            if (attempt > 0) {
                const int delay = rateLimited(lastFailure) ? rateLimitDelayMs * attempt
                                                           : retryDelayMs;
                if (delay > 0 && !sleepCancellable(delay, cancel)) {
                    cancelledHere = true;
                    break;
                }
            }
            QByteArray body;
            QString failure;
            bool fetched = false;
            {
                // 线程局部取消令牌 + 全局连接预算：阻塞的取数实现据此 abort 在途请求。
                MetadataCancelScope cancelScope(cancel);
                ConnectionPermit permit(cancel);
                if (!permit.held) {
                    cancelledHere = true;
                    break;
                }
                fetched = fetch(target.url, &body, &failure);
            }
            if (cancelledNow(cancel)) {
                cancelledHere = true;
                break;
            }
            if (fetched) {
                if (maxBytes > 0 && body.size() > maxBytes) {
                    lastFailure = i18n::text("fetch.download.metadata.response_too_large")
                                      .arg(installCategoryDisplayName(category));
                    break;
                }
                meta.ok = true;
                meta.body = body;
                meta.source = target.source;
                meta.switched = target.source != policy.preferred;
                return meta;
            }
            lastFailure = failure.isEmpty() ? i18n::text("fetch.download.fetch_failed") : failure;
            if (attempt + 1 < attemptsPerSource && retryableMetadataError(lastFailure))
                continue;
            break;
        }
        if (cancelledHere || cancelledNow(cancel)) {
            // 取消是中止而不是缺项：不设置 gated，不给出锁定恢复动作。
            meta.ok = false;
            meta.gated = false;
            markCancelled();
            return meta;
        }
        failures << i18n::text("fetch.download.source_failure")
                        .arg(downloadSourceName(target.source), lastFailure);
    }
    meta.error = failures.join(i18n::text("fetch.list.semicolon"));
    if (policy.locked()) {
        meta.gated = true;
        meta.error = i18n::text("fetch.download.locked.metadata_unavailable")
                         .arg(downloadSourceName(policy.preferred), installCategoryDisplayName(category), meta.error);
        // 拼接了外部取数原始错误的说明整体保留为原始文本；动作列表逐条保存稳定键消息。
        meta.errorMessage = i18n::Message::raw(meta.error);
        appendRecovery("fetch.download.recovery.retry", {});
        if (!maySwitch)
            appendRecovery("fetch.download.recovery.other_source_authorized",
                           {installCategoryDisplayName(category), downloadSourceName(other)});
    } else {
        meta.errorMessage = i18n::Message::raw(meta.error);
    }
    return meta;
}

DownloadMetadata downloadMetadata(const QUrl &official, const QString &category,
                                  const DownloadSourcePolicy &policy,
                                  const DownloadJsonFetch &fetch, qint64 maxBytes,
                                  bool allowOtherSource, const DownloadCancelPtr &cancel)
{
    return downloadMetadataImpl(official, category, policy, fetch, maxBytes, allowOtherSource,
                                0, 0, 0, cancel);
}

bool MetadataPrefetchResult::ok() const
{
    for (const auto &item : items) {
        if (!item.ok) return false;
    }
    return true;
}

MetadataPrefetchResult downloadMetadataBatch(const QVector<MetadataPrefetchItem> &items,
                                             const DownloadSourcePolicy &policy,
                                             const DownloadJsonFetch &fetch,
                                             const MetadataPrefetchOptions &options)
{
    MetadataPrefetchResult result;
    result.items.resize(items.size());
    if (items.isEmpty()) return result;
    const DownloadCancelPtr cancel = options.cancel;
    auto fillCancelled = [&](int index) {
        auto &meta = result.items[index];
        meta = DownloadMetadata{};
        meta.category = items.at(index).category;
        meta.preferred = policy.preferred;
        meta.attemptedUrl = items.at(index).official.toString();
        meta.cancelled = true;
        meta.errorMessage = i18n::message("fetch.cancelled");
        meta.error = meta.errorMessage.render();
    };
    if (!fetch) {
        for (int index = 0; index < items.size(); ++index) {
            result.items[index] = downloadMetadataImpl(items.at(index).official,
                                                       items.at(index).category, policy, fetch,
                                                       items.at(index).maxBytes,
                                                       items.at(index).allowOtherSource, 0, 0, 0,
                                                       cancel);
        }
        return result;
    }
    const int workers = qBound(1, options.concurrency, items.size());
    const int retries = qMax(0, options.retries);
    const int retryDelayMs = qMax(0, options.retryDelayMs);
    const int rateLimitDelayMs = qMax(0, options.rateLimitDelayMs);
    std::atomic<int> nextIndex{0};
    QThreadPool pool;
    pool.setMaxThreadCount(workers);
    QVector<QFuture<void>> futures;
    futures.reserve(workers);
    for (int worker = 0; worker < workers; ++worker) {
        futures.append(QtConcurrent::run(&pool, [&] {
            for (;;) {
                if (cancelledNow(cancel)) return;
                const int index = nextIndex.fetch_add(1);
                if (index >= items.size()) return;
                const auto &request = items.at(index);
                result.items[index] = downloadMetadataImpl(
                    request.official, request.category, policy, fetch, request.maxBytes,
                    request.allowOtherSource, retries, retryDelayMs, rateLimitDelayMs, cancel);
            }
        }));
    }
    for (auto &future : futures) future.waitForFinished();
    pool.waitForDone();
    // 取消后未开始或未完成的项统一标为「已取消」；不误报缺项，也不算锁定 gating。
    for (int index = 0; index < items.size(); ++index) {
        const auto &meta = result.items.at(index);
        if (!meta.ok && (meta.error.isEmpty() || meta.cancelled))
            fillCancelled(index);
    }
    return result;
}

QUrl sourceUrl(const QUrl &official, DownloadSource source)
{
    if (source == DownloadSource::Official || !official.isValid()) return official;
    const auto host = official.host().toLower();
    const auto path = official.path(QUrl::FullyEncoded);
    if (host == QStringLiteral("resources.download.minecraft.net")) {
        return QUrl(bmclapiRoot() + QStringLiteral("/assets") + path);
    }
    if (host == QStringLiteral("libraries.minecraft.net")) {
        return QUrl(bmclapiRoot() + QStringLiteral("/maven") + path);
    }
    // LiteLoader 的发布方 Maven 主机与历史 versions/ 树在 BMCLAPI 统一为 /maven/ 下的
    // 同一条 Maven 路径（文档映射：dl.liteloader.com/versions/versions.json →
    // /maven/com/mumfrey/liteloader/versions.json）。官方主机当前返回 500，镜像可用；
    // 自动模式先按官方地址请求，校验标识不通过或失败后再换到镜像。
    if (host == QStringLiteral("dl.liteloader.com")
        || host == QStringLiteral("repo.liteloader.com")) {
        auto relative = path;
        if (relative == QStringLiteral("/versions/versions.json"))
            return QUrl(bmclapiRoot()
                        + QStringLiteral("/maven/com/mumfrey/liteloader/versions.json"));
        if (relative.startsWith(QStringLiteral("/versions/")))
            relative = relative.mid(int(qstrlen("/versions")));
        else if (relative.startsWith(QStringLiteral("/repo/")))
            relative = relative.mid(int(qstrlen("/repo")));
        return QUrl(bmclapiRoot() + QStringLiteral("/maven") + relative);
    }
    // org.ow2.asm:asm-all 等 LiteLoader 依赖来自 Maven Central；BMCLAPI 的 /maven/
    // 镜像了同一路径（实测 asm-all 5.0.3/5.2 的 jar 与 .sha1 一致）。
    if (host == QStringLiteral("repo.maven.apache.org")
        && path.startsWith(QStringLiteral("/maven2"))) {
        return QUrl(bmclapiRoot() + QStringLiteral("/maven")
                    + path.mid(int(qstrlen("/maven2"))));
    }
    // BMCLAPI 文档给出的 NeoForge Maven 映射：
    // https://maven.neoforged.net/releases/net/neoforged/{forge,neoforge}
    // -> https://bmclapi2.bangbang93.com/maven/net/neoforged/{forge,neoforge}
    if (host == QStringLiteral("maven.neoforged.net")) {
        const auto releases = QStringLiteral("/releases/");
        if (path.startsWith(releases))
            return QUrl(bmclapiRoot() + QStringLiteral("/maven") + path.mid(releases.size() - 1));
        return official;
    }
    if (host == QStringLiteral("launchermeta.mojang.com")
        || host == QStringLiteral("launcher.mojang.com")
        || host == QStringLiteral("piston-meta.mojang.com")
        || host == QStringLiteral("piston-data.mojang.com")) {
        return QUrl(bmclapiRoot() + path);
    }
    return official;
}

QString downloadSourceSummary(int reused, int downloadedOfficial, int downloadedBmclapi,
                              int switched, int local, int paused)
{
    QStringList parts;
    if (downloadedOfficial > 0)
        parts << i18n::text("fetch.download.summary.official").arg(downloadedOfficial);
    if (downloadedBmclapi > 0)
        parts << i18n::text("fetch.download.summary.bmclapi").arg(downloadedBmclapi);
    if (local > 0) parts << i18n::text("fetch.download.summary.local").arg(local);
    if (reused > 0) parts << i18n::text("fetch.download.summary.reused").arg(reused);
    if (switched > 0) parts << i18n::text("fetch.download.summary.switched").arg(switched);
    if (paused > 0) parts << i18n::text("fetch.download.summary.paused").arg(paused);
    if (parts.isEmpty()) return i18n::text("fetch.download.summary.nothing");
    return parts.join(i18n::text("fetch.list.comma"));
}

QString DownloadResult::sourceSummary() const
{
    return downloadSourceSummary(reused, downloadedOfficial, downloadedBmclapi, switched, local,
                                 paused);
}

QString DownloadResult::pauseSummary() const
{
    if (paused <= 0) return {};
    QStringList names;
    for (const auto &file : files) {
        if (file.reused || !file.paused) continue;
        names << file.label;
        if (names.size() >= 3) break;
    }
    if (names.isEmpty()) return i18n::text("fetch.download.summary.paused").arg(paused);
    auto text = i18n::text("fetch.download.summary.paused_with_names")
                    .arg(paused)
                    .arg(names.join(i18n::text("fetch.list.comma")));
    if (paused > names.size()) text += i18n::text("fetch.ellipsis");
    return text;
}

QString downloadRecoveryKey(DownloadRecovery recovery)
{
    switch (recovery) {
    case DownloadRecovery::Retry: return QStringLiteral("retry");
    case DownloadRecovery::LocalFile: return QStringLiteral("local-file");
    case DownloadRecovery::OtherSource: return QStringLiteral("other-source");
    }
    return QStringLiteral("retry");
}

QString downloadRecoveryName(DownloadRecovery recovery)
{
    switch (recovery) {
    case DownloadRecovery::Retry: return i18n::text("fetch.download.recovery.retry");
    case DownloadRecovery::LocalFile: return i18n::text("fetch.download.recovery.local_file");
    case DownloadRecovery::OtherSource: return i18n::text("fetch.download.recovery.other_source_short");
    }
    return i18n::text("fetch.download.recovery.retry");
}

QString downloadFailureKindKey(DownloadFailureKind kind)
{
    switch (kind) {
    case DownloadFailureKind::None: return QStringLiteral("none");
    case DownloadFailureKind::Missing: return QStringLiteral("missing");
    case DownloadFailureKind::Timeout: return QStringLiteral("timeout");
    case DownloadFailureKind::RateLimited: return QStringLiteral("rate-limited");
    case DownloadFailureKind::Checksum: return QStringLiteral("checksum");
    case DownloadFailureKind::Incomplete: return QStringLiteral("incomplete");
    case DownloadFailureKind::Io: return QStringLiteral("io");
    case DownloadFailureKind::Rejected: return QStringLiteral("rejected");
    case DownloadFailureKind::Cancelled: return QStringLiteral("cancelled");
    case DownloadFailureKind::Unknown: return QStringLiteral("unknown");
    }
    return QStringLiteral("unknown");
}

bool fileMatches(const QString &path, const QString &sha1, qint64 size, const QString &md5)
{
    const QFileInfo info(path);
    if (!info.isFile()) return false;
    if (size >= 0 && info.size() != size) return false;
    if (sha1.isEmpty() && md5.isEmpty()) return true;
    QString actual;
    if (!sha1.isEmpty()) {
        if (!sha1Of(path, &actual) || actual.compare(sha1, Qt::CaseInsensitive) != 0)
            return false;
    }
    if (!md5.isEmpty()) {
        if (!md5Of(path, &actual) || actual.compare(md5, Qt::CaseInsensitive) != 0)
            return false;
    }
    return true;
}

DownloadResult downloadFiles(const QVector<DownloadItem> &items, const QString &root,
                             const DownloadFetch &fetch, DownloadSource source,
                             const std::function<void(const DownloadProgress &)> &progress,
                             const DownloadOptions &options)
{
    DownloadResult result;
    result.total = items.size();
    if (!fetch) {
        result.error = i18n::text("fetch.download.not_configured");
        return result;
    }
    if (root.isEmpty()) {
        result.error = i18n::text("fetch.download.no_root");
        return result;
    }
    QDir().mkpath(root);

    // 档位决定并发/分块默认值；显式设置的并发值优先。限速由取数实现按连接执行。
    DownloadOptions effective = options;
    applyDownloadProfile(effective.profile, &effective);
    const DownloadCancelPtr cancel = effective.cancel;

    QVector<DownloadItem> pending;
    pending.reserve(items.size());
    QStringList rejected;
    // 先剔除路径不合法的项目，它们绝不能写到下载根之外。
    for (int index = 0; index < items.size(); ++index) {
        if (validItem(items.at(index))) {
            pending.append(items.at(index));
        } else {
            rejected << i18n::text("fetch.download.invalid_path").arg(items.at(index).relativePath);
        }
    }
    if (pending.isEmpty()) {
        result.failures = rejected;
        result.failed = rejected.size();
        Counters emptyCounters;
        SharedState emptyShared;
        if (progress) progress(snapshot(items, emptyCounters, emptyShared, true, cancelledNow(cancel)));
        if (cancelledNow(cancel)) {
            result.cancelled = true;
            result.error = i18n::text("fetch.cancelled");
        }
        return result;
    }

    Counters counters;
    SharedState shared;
    std::atomic<int> pendingIndex{0};
    const int workers = qBound(1, effective.concurrency, pending.size());
    QVector<ItemOutcome> outcomes(pending.size());
    QThreadPool pool;
    pool.setMaxThreadCount(workers);
    QVector<QFuture<void>> futures;
    futures.reserve(workers);
    for (int worker = 0; worker < workers; ++worker) {
        futures.append(QtConcurrent::run(&pool, [&pending, &outcomes, &counters, &shared,
                                                 &pendingIndex, &fetch, source, &effective, root,
                                                 &cancel] {
            // 在途字节增量：每收到一块就累加到 inFlightBytes，完成/失败时按项扣除。
            auto inFlightDelta = [&counters](qint64 delta) {
                if (delta > 0) counters.inFlightBytes.fetch_add(delta);
            };
            for (;;) {
                if (cancelledNow(cancel)) return;
                const int index = pendingIndex.fetch_add(1);
                if (index >= pending.size()) return;
                {
                    QMutexLocker lock(&shared.mutex);
                    shared.currentFile = pending.at(index).relativePath;
                }
                ItemOutcome outcome;
                const bool ok = fetchItem(pending.at(index), root, fetch, source, effective,
                                          &outcome, inFlightDelta);
                if (outcome.reportedBytes > 0)
                    counters.inFlightBytes.fetch_sub(outcome.reportedBytes);
                outcomes[index] = outcome;
                if (outcome.cancelled || cancelledNow(cancel)) {
                    // 取消不计为失败；已完成内容与未完成断点都保留。
                    counters.cancelled.fetch_add(1);
                    continue;
                }
                if (ok) {
                    counters.completed.fetch_add(1);
                    if (outcome.recovered) counters.recovered.fetch_add(1);
                    if (outcome.reused) {
                        counters.reused.fetch_add(1);
                        counters.reusedBytes.fetch_add(outcome.bytes);
                    } else if (outcome.local) {
                        counters.local.fetch_add(1);
                        counters.localBytes.fetch_add(outcome.bytes);
                    } else {
                        counters.downloaded.fetch_add(1);
                        if (outcome.source == DownloadSource::BmclApi)
                            counters.downloadedBmclapi.fetch_add(1);
                        else
                            counters.downloadedOfficial.fetch_add(1);
                        if (outcome.switched) counters.switched.fetch_add(1);
                    }
                    counters.completedBytes.fetch_add(outcome.bytes);
                    QMutexLocker lock(&shared.mutex);
                    shared.current = pending.at(index).label.isEmpty()
                        ? pending.at(index).relativePath
                        : pending.at(index).label;
                    shared.currentSource = outcome.reused ? downloadSourceName(source)
                        : outcome.local                  ? i18n::text("fetch.download.source.local")
                                                         : downloadSourceName(outcome.source);
                } else {
                    counters.failed.fetch_add(1);
                    if (outcome.paused) counters.paused.fetch_add(1);
                }
            }
        }));
    }

    // 控制线程按约 100 ms 节流汇报进度（含在途字节与取消状态）；回调只在这里调用，
    // 界面可以安全地排队处理。取消请求置位后立即汇报一次并进入收尾。
    qint64 lastReport = 0;
    const auto start = QDateTime::currentMSecsSinceEpoch();
    for (;;) {
        const bool cancelRequested = cancelledNow(cancel);
        const int finished = counters.completed.load() + counters.failed.load()
            + counters.cancelled.load();
        const auto now = QDateTime::currentMSecsSinceEpoch();
        if (progress
            && (now - lastReport >= 100 || finished >= pending.size() || cancelRequested)) {
            progress(snapshot(items, counters, shared, false, cancelRequested));
            lastReport = now;
        }
        if (finished >= pending.size() || cancelRequested) break;
        QThread::msleep(20);
        if (now - start > 24LL * 60 * 60 * 1000) break;  // 兜底，不让线程无限等待
    }
    for (auto &future : futures) future.waitForFinished();
    pool.waitForDone();

    result.reused = counters.reused.load();
    result.downloaded = counters.downloaded.load();
    result.recovered = counters.recovered.load();
    result.local = counters.local.load();
    result.paused = counters.paused.load();
    result.failed = counters.failed.load() + rejected.size();
    result.cancelledCount = counters.cancelled.load();
    result.cancelled = cancelledNow(cancel) || result.cancelledCount > 0;
    result.switched = counters.switched.load();
    result.downloadedOfficial = counters.downloadedOfficial.load();
    result.downloadedBmclapi = counters.downloadedBmclapi.load();
    result.reusedBytes = counters.reusedBytes.load();
    result.failures = rejected;
    result.files.reserve(pending.size());
    for (int index = 0; index < pending.size(); ++index) {
        const auto &outcome = outcomes.at(index);
        DownloadFileOutcome file;
        file.relativePath = pending.at(index).relativePath;
        file.label = pending.at(index).label.isEmpty() ? pending.at(index).relativePath
                                                       : pending.at(index).label;
        file.source = outcome.source;
        file.reused = outcome.reused;
        file.downloaded = outcome.downloaded;
        file.recovered = outcome.recovered;
        file.local = outcome.local;
        file.paused = outcome.paused;
        file.cancelled = outcome.cancelled;
        file.switched = outcome.switched;
        file.resolvedUrl = outcome.resolvedUrl;
        file.identityKnown = !pending.at(index).sha1.isEmpty() || !pending.at(index).md5.isEmpty();
        file.attempts = outcome.attempts;
        file.bytes = outcome.bytes;
        file.failureKind = outcome.failureKind;
        file.failure = outcome.failure;
        file.failureMessage = outcome.failureMessage;
        file.recoveryOptions = outcome.recoveryOptions;
        file.recoveryHint = outcome.recoveryHint;
        file.recoveryHintMessage = outcome.recoveryHintMessage;
        result.files.append(file);
        // 取消不是失败：不进入 failures，也不计入失败数。
        if (!outcome.cancelled && !outcome.failure.isEmpty())
            result.failures << outcome.failure;
    }
    result.downloadedBytes = counters.completedBytes.load() - counters.reusedBytes.load()
        - counters.localBytes.load();
    if (result.cancelled) result.error = i18n::text("fetch.cancelled");
    if (progress) progress(snapshot(items, counters, shared, true, result.cancelled));
    return result;
}