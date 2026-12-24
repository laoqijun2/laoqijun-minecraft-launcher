#include "download.h"
#include "downloadsupport.h"

#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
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
#include <QtConcurrentRun>

#include <atomic>

namespace {

constexpr qint64 kChunkSize = 256 * 1024;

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

DownloadFailureKind classifyFetchError(const QString &error)
{
    if (error.contains(QStringLiteral("429"))
        || error.contains(QStringLiteral("Too Many Requests"), Qt::CaseInsensitive))
        return DownloadFailureKind::RateLimited;
    if (error.contains(QStringLiteral("404"))
        || error.contains(QStringLiteral("Not Found"), Qt::CaseInsensitive))
        return DownloadFailureKind::Missing;
    if (error.contains(QStringLiteral("416"))) return DownloadFailureKind::Incomplete;
    if (error.contains(QStringLiteral("超时")) || error.contains(QStringLiteral("timeout"),
                                                                 Qt::CaseInsensitive)
        || error.contains(QStringLiteral("timed out"), Qt::CaseInsensitive)
        || error.contains(QStringLiteral("网络")) || error.contains(QStringLiteral("连接")))
        return DownloadFailureKind::Timeout;
    return DownloadFailureKind::Unknown;
}

DownloadFailureKind classifyPublishError(const QString &error)
{
    if (error.contains(QStringLiteral("SHA1")) || error.contains(QStringLiteral("MD5"))
        || error.contains(QStringLiteral("校验")) || error.contains(QStringLiteral("大小")))
        return DownloadFailureKind::Checksum;
    return DownloadFailureKind::Io;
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
    QVector<DownloadRecovery> recoveryOptions;
    QString recoveryHint;
    qint64 bytes = 0;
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
};

struct SharedState {
    QMutex mutex;
    QString current;
    QString currentSource;
};

DownloadProgress snapshot(const QVector<DownloadItem> &items, Counters &counters,
                          SharedState &shared, bool finished)
{
    DownloadProgress progress;
    progress.finished = finished;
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
    for (const auto &item : items) {
        if (item.size > 0) progress.totalBytes += item.size;
    }
    QMutexLocker lock(&shared.mutex);
    progress.current = shared.current;
    progress.currentSource = shared.currentSource;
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
        *error = QStringLiteral("无法写入 %1：%2").arg(partPath, file.errorString());
        return false;
    }
    if (file.write(body) != body.size()) {
        *error = QStringLiteral("写入 %1 中断：%2").arg(partPath, file.errorString());
        return false;
    }
    return true;
}

bool verifyStagedFile(const QString &path, const DownloadItem &item, QString *error)
{
    const auto label = item.label.isEmpty() ? item.relativePath : item.label;
    const auto size = QFileInfo(path).size();
    if (item.size >= 0 && size != item.size) {
        *error = QStringLiteral("%1 的大小为 %2，与声明的 %3 不符")
                     .arg(label)
                     .arg(size)
                     .arg(item.size);
        return false;
    }
    if (!item.sha1.isEmpty()) {
        QString actual;
        if (!sha1Of(path, &actual)) {
            *error = QStringLiteral("无法读取 %1 以校验内容").arg(item.relativePath);
            return false;
        }
        if (actual.compare(item.sha1, Qt::CaseInsensitive) != 0) {
            *error = QStringLiteral("%1 的 SHA1 校验未通过").arg(label);
            return false;
        }
    }
    if (!item.md5.isEmpty()) {
        QString actual;
        if (!md5Of(path, &actual)) {
            *error = QStringLiteral("无法读取 %1 以校验内容").arg(item.relativePath);
            return false;
        }
        if (actual.compare(item.md5, Qt::CaseInsensitive) != 0) {
            *error = QStringLiteral("%1 的 MD5 校验未通过").arg(label);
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
                  QString *error)
{
    if (!verifyStagedFile(partPath, item, error)) {
        QFile::remove(partPath);
        return false;
    }
    if (!activateStagedFile(partPath, finalPath, error)) return false;
    clearChunkMeta(finalPath);
    return true;
}

enum class ChunkAttempt { Success, Degrade };

// 大文件多连接 Range 分块：把 [0, totalSize) 切成若干区间，最多 options.chunkCount 个
// 请求并发执行，各自写入同一 .part 的互不重叠偏移；由 QMutex 串行化 schema 2 的
// .part.meta 已完成区间更新。服务端不支持 206、返回 429、或区间长度不符时立即降级
// 为单连接顺序下载，保证断点续传与锁定源语义不被破坏。
ChunkAttempt fetchChunked(const QString &partPath, const QString &finalPath, const QUrl &url,
                          const QByteArray &validator, qint64 totalSize,
                          const DownloadFetch &fetch, const DownloadOptions &options,
                          ItemOutcome *outcome, QString *error)
{
    if (totalSize <= 0 || options.chunkCount < 2) return ChunkAttempt::Degrade;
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
    const auto pending = pendingByteRanges(meta.completed, totalSize, options.chunkCount);
    if (pending.isEmpty())
        return allRangesComplete(meta.completed, totalSize) ? ChunkAttempt::Success
                                                           : ChunkAttempt::Degrade;
    const int workers = qBound(1, options.chunkCount, pending.size());
    const QByteArray initialValidator = meta.validator;
    QMutex metaMutex;
    QMutex errorMutex;
    std::atomic<bool> degraded{false};
    std::atomic<int> chunkAttempts{0};
    std::atomic<int> nextIndex{0};
    QThreadPool pool;
    pool.setMaxThreadCount(workers);
    QVector<QFuture<void>> futures;
    futures.reserve(workers);
    for (int worker = 0; worker < workers; ++worker) {
        futures.append(QtConcurrent::run(&pool, [&] {
            for (;;) {
                if (degraded.load()) return;
                const int index = nextIndex.fetch_add(1);
                if (index >= pending.size()) return;
                const auto &range = pending.at(index);
                DownloadResume resume;
                resume.offset = range.start;
                resume.validator = initialValidator;
                resume.partPath = partPath;
                resume.rangeStart = range.start;
                resume.rangeEnd = range.end;
                DownloadResponse response;
                QString chunkError;
                chunkAttempts.fetch_add(1);
                if (!fetch(url, resume, &response, &chunkError)) {
                    QMutexLocker lock(&errorMutex);
                    if (error->isEmpty()) *error = chunkError;
                    degraded.store(true);
                    return;
                }
                if (!response.partial) {
                    QMutexLocker lock(&errorMutex);
                    if (error->isEmpty())
                        *error = QStringLiteral("来源不支持 Range 分块，改用单连接下载");
                    degraded.store(true);
                    return;
                }
                if (!response.streamed) {
                    // 注入的测试接缝仍返回 body：按分块偏移写入 .part。
                    QFile writer(partPath);
                    if (!writer.open(QIODevice::ReadWrite) || !writer.seek(range.start)
                        || writer.write(response.body) != response.body.size()) {
                        QMutexLocker lock(&errorMutex);
                        if (error->isEmpty())
                            *error = QStringLiteral("无法写入分块 %1-%2")
                                         .arg(range.start).arg(range.end);
                        degraded.store(true);
                        return;
                    }
                }
                const qint64 got = response.streamed ? response.streamedBytes : response.body.size();
                if (got != range.end - range.start) {
                    QMutexLocker lock(&errorMutex);
                    if (error->isEmpty())
                        *error = QStringLiteral("分块 %1-%2 只取得 %3 字节")
                                     .arg(range.start).arg(range.end).arg(got);
                    degraded.store(true);
                    return;
                }
                QMutexLocker lock(&metaMutex);
                if (!response.validator.isEmpty()) meta.validator = response.validator;
                mergeByteRanges(meta.completed, range);
                saveChunkMeta(finalPath, meta);
            }
        }));
    }
    for (auto &future : futures) future.waitForFinished();
    pool.waitForDone();
    outcome->attempts += chunkAttempts.load();
    if (degraded.load()) {
        QMutexLocker lock(&metaMutex);
        shiftCompletedRangesForRestart(&meta);
        saveChunkMeta(finalPath, meta);
        return ChunkAttempt::Degrade;
    }
    return allRangesComplete(meta.completed, totalSize) ? ChunkAttempt::Success
                                                       : ChunkAttempt::Degrade;
}

// 下载一项：处理复用、上次中断的恢复、续传、重试、按来源退避与换源，以及校验。
// 每一个可用来源都按各自的重试次数尝试；同一来源收到 429 时先退避重试，
// 仍失败才换到下一个提供该内容的来源。返回是否成功，实际来源通过 outcome 带出。
bool fetchItem(const DownloadItem &item, const QString &root, const DownloadFetch &fetch,
               DownloadSource preferred, const DownloadOptions &options, ItemOutcome *outcome)
{
    const auto label = item.label.isEmpty() ? item.relativePath : item.label;
    const QString finalPath = QDir(root).filePath(item.relativePath);
    const QString partPath = finalPath + QStringLiteral(".part");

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
                actions << QStringLiteral("仅为该文件临时改用%1")
                               .arg(downloadSourceName(other));
            else
                actions << downloadRecoveryName(action);
        }
        outcome->recoveryHint = QStringLiteral("可%1；其他文件与之后的安装继续遵守锁定设置")
                                    .arg(actions.join(QStringLiteral("、")));
        outcome->failure = QStringLiteral("%1（%2）：%3；%4")
                               .arg(label, item.relativePath, reason,
                                    outcome->recoveryHint);
    };

    // 玩家提供的本地补件：只核对清单声明的内容标识，不向任何来源发出请求。
    if (!recovery.localFile.isEmpty()) {
        if (!outcome->identityKnown) {
            outcome->failureKind = DownloadFailureKind::Checksum;
            outcome->paused = true;
            outcome->recoveryOptions = {DownloadRecovery::LocalFile, DownloadRecovery::Retry};
            outcome->recoveryHint =
                QStringLiteral("清单没有声明 SHA1 或 MD5，无法核对本地补件；请重试来源下载。");
            outcome->failure = QStringLiteral("%1（%2）：清单未声明 SHA1 或 MD5，不能确认本地补件，"
                                              "该文件未被采用；%3")
                                   .arg(label, item.relativePath, outcome->recoveryHint);
            return false;
        }
        if (!fileMatches(recovery.localFile, item.sha1, item.size, item.md5)) {
            outcome->failureKind = DownloadFailureKind::Checksum;
            outcome->paused = true;
            outcome->recoveryOptions = {DownloadRecovery::LocalFile, DownloadRecovery::Retry};
            if (sourceProvidesCategory(other, item.category))
                outcome->recoveryOptions << DownloadRecovery::OtherSource;
            outcome->recoveryHint =
                QStringLiteral("请重新选择与清单 SHA1/MD5 一致的本地文件，或重试%1。")
                    .arg(downloadSourceName(preferred));
            outcome->failure = QStringLiteral("%1（%2）：所选本地文件的 SHA1/MD5 或大小与清单不符，"
                                              "已拒绝且未采用；%3")
                                   .arg(label, item.relativePath, outcome->recoveryHint);
            return false;
        }
        QFile::remove(partPath);
        if (!QDir().mkpath(QFileInfo(partPath).absolutePath())
            || !QFile::copy(recovery.localFile, partPath)) {
            outcome->failureKind = DownloadFailureKind::Io;
            outcome->paused = true;
            outcome->recoveryOptions = {DownloadRecovery::LocalFile, DownloadRecovery::Retry};
            outcome->recoveryHint = QStringLiteral("无法复制所选本地文件，请确认它可以读取后重试。");
            outcome->failure = QStringLiteral("%1（%2）：%3")
                                   .arg(label, item.relativePath, outcome->recoveryHint);
            return false;
        }
        QString localError;
        if (!publishPart(partPath, finalPath, item, &localError)) {
            QFile::remove(partPath);
            outcome->failureKind = classifyPublishError(localError);
            outcome->paused = true;
            outcome->recoveryOptions = {DownloadRecovery::LocalFile, DownloadRecovery::Retry};
            outcome->recoveryHint = QStringLiteral("请重新选择本地补件或重试来源下载。");
            outcome->failure = QStringLiteral("%1（%2）：无法采用本地补件：%3；%4")
                                   .arg(label, item.relativePath, localError,
                                        outcome->recoveryHint);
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
                         QStringLiteral("锁定的%1不提供%2（该内容未镜像），未向其他来源发出请求")
                             .arg(downloadSourceName(preferred),
                                  item.category.isEmpty() ? label : item.category));
            return false;
        }
    }
    if (!outcome->identityKnown && targets.size() > 1)
        targets = targets.mid(0, 1);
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
    ChunkMeta existing;
    const bool hasChunkRanges = options.chunked && readChunkMeta(finalPath, &existing)
        && !existing.completed.isEmpty() && existing.totalSize == item.size;
    if (hasChunkRanges) offset = 0;
    if (options.chunked && item.size >= options.chunkThresholdBytes && outcome->identityKnown
        && offset == 0 && !targets.isEmpty()) {
        if (hasChunkRanges) validator = existing.validator;
        const auto chunkUrl = targets.first().url;
        const auto chunkSource = targets.first().source;
        QString chunkError;
        lastAttemptedUrl = chunkUrl.toString();
        const auto attempt = fetchChunked(partPath, finalPath, chunkUrl, validator, item.size,
                                          fetch, options, outcome, &chunkError);
        if (attempt == ChunkAttempt::Success) {
            QString publishError;
            if (publishPart(partPath, finalPath, item, &publishError)) {
                outcome->downloaded = true;
                outcome->source = chunkSource;
                outcome->switched = chunkSource != preferred && chunkUrl != preferredUrl;
                outcome->resolvedUrl = chunkUrl.toString();
                outcome->bytes = item.size;
                return true;
            }
            lastError = publishError;
            lastFailureKind = classifyPublishError(publishError);
        } else {
            lastError = chunkError;
            lastFailureKind = classifyFetchError(chunkError);
        }
        clearTransferState(finalPath);
    }
    for (int index = 0; index < targets.size(); ++index) {
        const auto source = targets.at(index).source;
        const auto url = targets.at(index).url;
        lastAttemptedUrl = url.toString();
        if (index > 0 && options.sourceSwitchDelayMs > 0)
            QThread::msleep(static_cast<unsigned long>(options.sourceSwitchDelayMs));
        for (int attempt = 0; attempt < attemptsPerSource; ++attempt) {
            if (attempt > 0) {
                const int delay = lastErrorWasRateLimit ? options.rateLimitDelayMs * attempt
                                                        : options.retryDelayMs;
                if (delay > 0) QThread::msleep(static_cast<unsigned long>(delay));
            }
            ++outcome->attempts;
            lastErrorWasRateLimit = false;
            const qint64 round = offset;
            // 内容已经完整（上次校验通过但没来得及生效，或生效失败后重试）：
            // 先重试生效，不再向来源要一遍同样的内容。
            const qint64 completeSize = item.size >= 0 ? item.size : state.totalSize;
            if (round > 0 && completeSize >= 0 && round == completeSize) {
                QString publishError;
                if (publishPart(partPath, finalPath, item, &publishError)) {
                    outcome->downloaded = true;
                    outcome->source = source;
                    outcome->switched = source != preferred && url != preferredUrl;
                    outcome->resolvedUrl = lastAttemptedUrl;
                    outcome->bytes = completeSize;
                    return true;
                }
                lastError = publishError;
                lastFailureKind = classifyPublishError(publishError);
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
            DownloadResponse response;
            QString error;
            if (!fetch(url, resume, &response, &error)) {
                lastError = error.isEmpty() ? QStringLiteral("取数失败") : error;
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
                lastError = QStringLiteral("%1 的来源内容已变化，重新下载该文件").arg(label);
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
                lastError = QStringLiteral("%1 仅取得 %2/%3 字节")
                                .arg(item.relativePath)
                                .arg(offset)
                                .arg(expected);
                lastFailureKind = DownloadFailureKind::Incomplete;
                continue;
            }
            if (item.size < 0 && response.partial && response.totalSize < 0) {
                lastError = QStringLiteral("%1 未取得完整内容").arg(item.relativePath);
                lastFailureKind = DownloadFailureKind::Incomplete;
                saveTransferState(finalPath,
                                  TransferState{offset, validator, response.totalSize});
                continue;
            }
            QString publishError;
            if (publishPart(partPath, finalPath, item, &publishError)) {
                outcome->downloaded = true;
                outcome->source = source;
                // 仅当地址确实换了来源才算换源：未镜像发布方的两个来源解析成同一地址。
                outcome->switched = source != preferred && url != preferredUrl;
                outcome->resolvedUrl = url.toString();
                outcome->bytes = item.size >= 0 ? item.size : QFileInfo(finalPath).size();
                return true;
            }
            // 校验失败的内容已被删除，下一轮从零开始；生效失败时保留已下载的内容，
            // 下一轮先重试生效，不必重新消耗流量。
            lastError = publishError;
            lastFailureKind = classifyPublishError(publishError);
            if (QFileInfo(partPath).isFile()) {
                offset = QFileInfo(partPath).size();
                saveTransferState(finalPath,
                                  TransferState{offset, validator, response.totalSize});
            } else {
                offset = 0;
                validator.clear();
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
    const auto failureText = lastError.isEmpty() ? QStringLiteral("未知错误") : lastError;
    if (!options.allowSourceSwitch && !recovery.allowOtherSource) {
        pauseForLock(lastFailureKind,
                     QStringLiteral("锁定的%1未能取得通过校验的内容：%2")
                         .arg(downloadSourceName(preferred), failureText));
        return false;
    }
    const auto action = sourceNames.size() > 1
        ? QStringLiteral("%1 与 %2 均").arg(sourceNames.first(), sourceNames.last())
        : sourceNames.first();
    outcome->failure = QStringLiteral("%1（%2）：%3未能取得通过校验的内容：%4")
                           .arg(label, item.relativePath, action, failureText);
    return false;
}

} // namespace

bool activateStagedFile(const QString &stagedPath, const QString &finalPath, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (!QFileInfo(stagedPath).isFile())
        return fail(QStringLiteral("找不到待生效的暂存文件 %1").arg(stagedPath));
    if (!QDir().mkpath(QFileInfo(finalPath).absolutePath()))
        return fail(QStringLiteral("无法建立目标目录 %1")
                        .arg(QFileInfo(finalPath).absolutePath()));

    // 暂存文件与目标不在同一文件系统时，先把内容复制到目标目录内的临时文件，
    // 最后一步永远是同一目录里的改名，不会出现「原目标已删除、新内容没到位」。
    QString incoming = stagedPath;
    bool copied = false;
    if (QFileInfo(stagedPath).absolutePath() != QFileInfo(finalPath).absolutePath()) {
        incoming = finalPath + QStringLiteral(".incoming");
        QFile::remove(incoming);
        if (!QFile::copy(stagedPath, incoming))
            return fail(QStringLiteral("无法把暂存内容复制到目标目录 %1")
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
            return fail(QStringLiteral("无法清理上次留下的备份 %1").arg(backupPath));
        }
        if (!QFile::rename(finalPath, backupPath)) {
            if (copied) QFile::remove(incoming);
            return fail(QStringLiteral("无法暂存已有文件 %1").arg(finalPath));
        }
    }
    if (!QFile::rename(incoming, finalPath)) {
        if (hadTarget) QFile::rename(backupPath, finalPath);
        if (copied) QFile::remove(incoming);
        return fail(QStringLiteral("无法把 %1 移动到目标位置").arg(stagedPath));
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
                    outcome.note = QStringLiteral("%1 上次已安装完成，已清理遗留的备份")
                                       .arg(item.relativePath);
                }
            } else if (fileMatches(backupPath, item.sha1, item.size, item.md5)) {
                // 目标不是声明的可用内容，备份才是：恢复上次仍在的可用文件。
                QFile::remove(finalPath);
                if (QFile::rename(backupPath, finalPath)) {
                    outcome.restored = true;
                    outcome.note = QStringLiteral("%1 已恢复为上次可用的内容")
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
                outcome.note = QStringLiteral("%1 上次中断的下载已校验并生效")
                                   .arg(item.relativePath);
                return outcome;
            }
        }
    }
    if (hasBackup) {
        if (fileMatches(backupPath, item.sha1, item.size, item.md5)) {
            if (QFile::rename(backupPath, finalPath)) {
                outcome.restored = true;
                outcome.note = QStringLiteral("%1 已恢复为上次可用的内容")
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
                                             : QStringLiteral("官方源");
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
    case DownloadSourceMode::Auto: return QStringLiteral("自动");
    case DownloadSourceMode::OfficialOnly: return QStringLiteral("仅官方源");
    case DownloadSourceMode::BmclApiOnly: return QStringLiteral("仅 BMCLAPI");
    }
    return QStringLiteral("自动");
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
        return QStringLiteral("自动（首选%1）").arg(downloadSourceName(preferred));
    case DownloadSourceMode::OfficialOnly:
        return QStringLiteral("仅官方源");
    case DownloadSourceMode::BmclApiOnly:
        return QStringLiteral("仅 BMCLAPI");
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
        if (error) *error = QStringLiteral("无法创建设置目录 %1").arg(info.absolutePath());
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = QStringLiteral("无法写入下载源设置 %1").arg(path);
        return false;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (error) *error = QStringLiteral("无法保存下载源设置 %1").arg(path);
        return false;
    }
    current = mode;
    saved = true;
    return true;
}

bool sourceProvidesCategory(DownloadSource source, const QString &category)
{
    if (source == DownloadSource::Official) return true;
    // BMCLAPI 镜像 Mojang 发布的内容，但未镜像日志配置：实测 1.20.1 的
    // piston-data/v1/objects/<sha1>/client-1.12.xml 在 BMCLAPI 返回 404。
    if (category == QStringLiteral("日志配置")) return false;
    // BMCLAPI 也没有镜像 Quilt Meta 与 Quilt/Fabric Maven：2026-12-22 实测
    // /quilt-meta/v3/versions/loader/1.20.1、/maven/org/quiltmc/quilt-loader/...
    // 与 /maven/net/fabricmc/intermediary/... 均返回 404。Quilt 加载器及其依赖
    // 只能由发布方的官方来源提供；锁定 BMCLAPI 时按缺项处理，不改用其他来源。
    if (category == QStringLiteral("Quilt Loader") || category == QStringLiteral("Quilt 依赖库"))
        return false;
    // Legacy Fabric Meta 与它使用的两个 Maven 也没有 BMCLAPI 镜像：2026-12-22
    // 实测 /maven/net/legacyfabric/intermediary/... 与 /maven/org/lwjgl/lwjgl/...
    // 均返回 404；Legacy Fabric 只由发布方官方来源提供，锁定 BMCLAPI 时按缺项处理。
    if (category == QStringLiteral("Legacy Fabric Loader")
        || category == QStringLiteral("Legacy Fabric 依赖库")
        || category == QStringLiteral("Legacy Fabric 加载器元数据"))
        return false;
    // BMCLAPI 镜像 NeoForge Maven 的安装器与 .asc 签名（2026-12-22 实测
    // /maven/net/neoforged/forge/...-installer.jar 与 .asc 可用），但没有同步
    // .sha1/.sha256 校验值（同目录的 .sha1 返回 404）。校验值只向官方源请求，
    // 不向镜像发一个注定缺失的请求；签名和安装器仍可由 BMCLAPI 提供。
    if (category == QStringLiteral("NeoForge 校验值")) return false;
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
                                      int retryDelayMs, int rateLimitDelayMs)
{
    DownloadMetadata meta;
    meta.category = category;
    meta.preferred = policy.preferred;
    meta.attemptedUrl = official.toString();
    if (!fetch) {
        meta.error = QStringLiteral("未配置取数实现");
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
        meta.error = QStringLiteral("锁定的%1不提供%2（该内容未镜像），未向其他来源发出请求")
                         .arg(downloadSourceName(policy.preferred), category);
        meta.recovery << QStringLiteral("重试");
        if (maySwitch)
            meta.recovery << QStringLiteral("仅为%1临时改用%2")
                                 .arg(category, downloadSourceName(other));
        else
            meta.recovery << QStringLiteral("仅为%1临时改用%2（需要你的明确授权）")
                                 .arg(category, downloadSourceName(other));
        return meta;
    }
    QStringList failures;
    const int attemptsPerSource = qMax(1, retries + 1);
    for (const auto &target : allowed) {
        meta.attemptedUrl = target.url.toString();
        QString lastFailure;
        for (int attempt = 0; attempt < attemptsPerSource; ++attempt) {
            if (attempt > 0) {
                const int delay = rateLimited(lastFailure) ? rateLimitDelayMs * attempt
                                                           : retryDelayMs;
                if (delay > 0) QThread::msleep(static_cast<unsigned long>(delay));
            }
            QByteArray body;
            QString failure;
            if (fetch(target.url, &body, &failure)) {
                if (maxBytes > 0 && body.size() > maxBytes) {
                    lastFailure = QStringLiteral("%1 响应过大").arg(category);
                    break;
                }
                meta.ok = true;
                meta.body = body;
                meta.source = target.source;
                meta.switched = target.source != policy.preferred;
                return meta;
            }
            lastFailure = failure.isEmpty() ? QStringLiteral("取数失败") : failure;
            if (attempt + 1 < attemptsPerSource && retryableMetadataError(lastFailure))
                continue;
            break;
        }
        failures << QStringLiteral("%1：%2")
                        .arg(downloadSourceName(target.source), lastFailure);
    }
    meta.error = failures.join(QStringLiteral("；"));
    if (policy.locked()) {
        meta.gated = true;
        meta.error = QStringLiteral("锁定的%1未能提供%2：%3")
                         .arg(downloadSourceName(policy.preferred), category, meta.error);
        meta.recovery << QStringLiteral("重试");
        if (!maySwitch)
            meta.recovery << QStringLiteral("仅为%1临时改用%2（需要你的明确授权）")
                                 .arg(category, downloadSourceName(other));
    }
    return meta;
}

DownloadMetadata downloadMetadata(const QUrl &official, const QString &category,
                                  const DownloadSourcePolicy &policy,
                                  const DownloadJsonFetch &fetch, qint64 maxBytes,
                                  bool allowOtherSource)
{
    return downloadMetadataImpl(official, category, policy, fetch, maxBytes, allowOtherSource,
                                0, 0, 0);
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
    if (!fetch) {
        for (int index = 0; index < items.size(); ++index) {
            result.items[index] = downloadMetadataImpl(items.at(index).official,
                                                       items.at(index).category, policy, fetch,
                                                       items.at(index).maxBytes,
                                                       items.at(index).allowOtherSource, 0, 0, 0);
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
                const int index = nextIndex.fetch_add(1);
                if (index >= items.size()) return;
                const auto &request = items.at(index);
                result.items[index] = downloadMetadataImpl(
                    request.official, request.category, policy, fetch, request.maxBytes,
                    request.allowOtherSource, retries, retryDelayMs, rateLimitDelayMs);
            }
        }));
    }
    for (auto &future : futures) future.waitForFinished();
    pool.waitForDone();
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
        parts << QStringLiteral("官方源 %1 个").arg(downloadedOfficial);
    if (downloadedBmclapi > 0)
        parts << QStringLiteral("BMCLAPI %1 个").arg(downloadedBmclapi);
    if (local > 0) parts << QStringLiteral("本地补件 %1 个").arg(local);
    if (reused > 0) parts << QStringLiteral("复用 %1 个").arg(reused);
    if (switched > 0) parts << QStringLiteral("%1 个文件已换源").arg(switched);
    if (paused > 0) parts << QStringLiteral("%1 个文件已暂停").arg(paused);
    if (parts.isEmpty()) return QStringLiteral("没有需要下载的文件");
    return parts.join(QStringLiteral("，"));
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
    if (names.isEmpty()) return QStringLiteral("%1 个文件已暂停").arg(paused);
    auto text = QStringLiteral("%1 个文件已暂停：%2").arg(paused).arg(names.join(QStringLiteral("，")));
    if (paused > names.size()) text += QStringLiteral("…");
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
    case DownloadRecovery::Retry: return QStringLiteral("重试");
    case DownloadRecovery::LocalFile: return QStringLiteral("提供经校验的本地补件");
    case DownloadRecovery::OtherSource: return QStringLiteral("仅为该文件临时改用另一来源");
    }
    return QStringLiteral("重试");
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
        result.error = QStringLiteral("未配置下载实现");
        return result;
    }
    if (root.isEmpty()) {
        result.error = QStringLiteral("没有指定下载目录");
        return result;
    }
    QDir().mkpath(root);

    QVector<DownloadItem> pending;
    pending.reserve(items.size());
    QStringList rejected;
    // 先剔除路径不合法的项目，它们绝不能写到下载根之外。
    for (int index = 0; index < items.size(); ++index) {
        if (validItem(items.at(index))) {
            pending.append(items.at(index));
        } else {
            rejected << QStringLiteral("无效的文件路径：%1").arg(items.at(index).relativePath);
        }
    }
    if (pending.isEmpty()) {
        result.failures = rejected;
        result.failed = rejected.size();
        Counters emptyCounters;
        SharedState emptyShared;
        if (progress) progress(snapshot(items, emptyCounters, emptyShared, true));
        return result;
    }

    Counters counters;
    SharedState shared;
    std::atomic<int> pendingIndex{0};
    const int workers = qBound(1, options.concurrency, pending.size());
    QVector<ItemOutcome> outcomes(pending.size());
    QThreadPool pool;
    pool.setMaxThreadCount(workers);
    QVector<QFuture<void>> futures;
    futures.reserve(workers);
    for (int worker = 0; worker < workers; ++worker) {
        futures.append(QtConcurrent::run(&pool, [&pending, &outcomes, &counters, &shared,
                                                 &pendingIndex, &fetch, source, &options, root] {
            for (;;) {
                const int index = pendingIndex.fetch_add(1);
                if (index >= pending.size()) return;
                ItemOutcome outcome;
                const bool ok = fetchItem(pending.at(index), root, fetch, source, options, &outcome);
                outcomes[index] = outcome;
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
                        : outcome.local                  ? QStringLiteral("本地补件")
                                                         : downloadSourceName(outcome.source);
                } else {
                    counters.failed.fetch_add(1);
                    if (outcome.paused) counters.paused.fetch_add(1);
                }
            }
        }));
    }

    // 控制线程按固定间隔汇报进度；回调只在这里调用，界面可以安全地排队处理。
    qint64 lastReport = 0;
    const auto start = QDateTime::currentMSecsSinceEpoch();
    for (;;) {
        const int finished = counters.completed.load() + counters.failed.load();
        const auto now = QDateTime::currentMSecsSinceEpoch();
        if (progress && (now - lastReport >= 100 || finished >= pending.size())) {
            progress(snapshot(items, counters, shared, false));
            lastReport = now;
        }
        if (finished >= pending.size()) break;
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
        file.switched = outcome.switched;
        file.resolvedUrl = outcome.resolvedUrl;
        file.identityKnown = !pending.at(index).sha1.isEmpty() || !pending.at(index).md5.isEmpty();
        file.attempts = outcome.attempts;
        file.bytes = outcome.bytes;
        file.failureKind = outcome.failureKind;
        file.failure = outcome.failure;
        file.recoveryOptions = outcome.recoveryOptions;
        file.recoveryHint = outcome.recoveryHint;
        result.files.append(file);
        if (!outcome.failure.isEmpty()) result.failures << outcome.failure;
    }
    result.downloadedBytes = counters.completedBytes.load() - counters.reusedBytes.load()
        - counters.localBytes.load();
    if (progress) progress(snapshot(items, counters, shared, true));
    return result;
}
