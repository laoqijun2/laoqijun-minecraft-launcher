#include "downloadsupport.h"

#include "i18n.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <algorithm>

namespace {

constexpr int kProxySchema = 1;
constexpr int kMirrorProbeSchema = 1;
constexpr qint64 kProbeCacheMaxAgeMs = 30 * 60 * 1000;  // 30 分钟
// 探测结果全部失败时只缓存 60 秒：一次瞬时故障不应长期压住自动选源，过期后允许重探。
constexpr qint64 kProbeShortCacheMaxAgeMs = 60 * 1000;

// 应用数据目录下的配置文件路径。目录不可用时回落到主目录下的 .local-launcher，
// 与 source.json / window.json 保持一致。
QString appDataFilePath(const QString &fileName)
{
    auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) base = QDir::home().filePath(QStringLiteral(".local-launcher"));
    return base + QLatin1Char('/') + fileName;
}

QString proxyModeKey(LauncherProxyMode mode)
{
    switch (mode) {
    case LauncherProxyMode::System: return QStringLiteral("system");
    case LauncherProxyMode::Direct: return QStringLiteral("direct");
    case LauncherProxyMode::Http: return QStringLiteral("http");
    case LauncherProxyMode::Socks5: return QStringLiteral("socks5");
    }
    return QStringLiteral("system");
}

bool parseProxyMode(const QString &value, LauncherProxyMode *mode)
{
    const auto key = value.trimmed().toLower();
    if (key == QStringLiteral("system") || key == QStringLiteral("auto")) {
        *mode = LauncherProxyMode::System;
    } else if (key == QStringLiteral("direct") || key == QStringLiteral("none")) {
        *mode = LauncherProxyMode::Direct;
    } else if (key == QStringLiteral("http")) {
        *mode = LauncherProxyMode::Http;
    } else if (key == QStringLiteral("socks5") || key == QStringLiteral("socks")) {
        *mode = LauncherProxyMode::Socks5;
    } else {
        return false;
    }
    return true;
}

// 解析 KDE 代理条目：去掉协议前缀与路径，读取 host:port（支持 IPv6 的 [::1]:8080）。
// 用户名与凭据不保留，避免代理配置里出现敏感信息。
bool parseProxyEndpoint(const QString &raw, LauncherProxyMode *mode, QString *host, int *port)
{
    QString text = raw.trimmed();
    if (text.isEmpty()) return false;

    LauncherProxyMode kind = LauncherProxyMode::Http;
    const struct {
        const char *prefix;
        LauncherProxyMode mode;
    } schemes[] = {
        {"http://", LauncherProxyMode::Http},
        {"https://", LauncherProxyMode::Http},
        {"socks5h://", LauncherProxyMode::Socks5},
        {"socks5://", LauncherProxyMode::Socks5},
        {"socks://", LauncherProxyMode::Socks5},
    };
    for (const auto &scheme : schemes) {
        if (text.startsWith(QLatin1String(scheme.prefix), Qt::CaseInsensitive)) {
            kind = scheme.mode;
            text = text.mid(static_cast<int>(qstrlen(scheme.prefix)));
            break;
        }
    }
    const int slash = text.indexOf(QLatin1Char('/'));
    if (slash >= 0) text.truncate(slash);
    const int at = text.lastIndexOf(QLatin1Char('@'));
    if (at >= 0) text = text.mid(at + 1);

    QString hostPart;
    QString portPart;
    if (text.startsWith(QLatin1Char('['))) {
        const int close = text.indexOf(QLatin1Char(']'));
        if (close < 0) return false;
        hostPart = text.mid(1, close - 1);
        const auto rest = text.mid(close + 1).trimmed();
        if (!rest.isEmpty()) {
            if (!rest.startsWith(QLatin1Char(':'))) return false;
            portPart = rest.mid(1);
        }
    } else {
        const int colon = text.lastIndexOf(QLatin1Char(':'));
        if (colon >= 0) {
            hostPart = text.left(colon);
            portPart = text.mid(colon + 1);
        } else {
            hostPart = text;
        }
    }
    hostPart = hostPart.trimmed();
    portPart = portPart.trimmed();
    if (hostPart.isEmpty()) return false;
    int parsedPort = 0;
    if (!portPart.isEmpty()) {
        bool ok = false;
        parsedPort = portPart.toInt(&ok);
        if (!ok || parsedPort <= 0 || parsedPort > 65535) return false;
    }
    *mode = kind;
    *host = hostPart;
    *port = parsedPort;
    return true;
}

QString sourceKey(DownloadSource source)
{
    return source == DownloadSource::BmclApi ? QStringLiteral("bmclapi")
                                             : QStringLiteral("official");
}

bool parseSourceKey(const QString &key, DownloadSource *source)
{
    const auto value = key.trimmed().toLower();
    if (value == QStringLiteral("official")) {
        *source = DownloadSource::Official;
        return true;
    }
    if (value == QStringLiteral("bmclapi")) {
        *source = DownloadSource::BmclApi;
        return true;
    }
    return false;
}

bool writeJsonAtomically(const QString &path, const QJsonObject &object, QString *error)
{
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        if (error) *error = i18n::text("fetch.download.error.mkdir_failed").arg(info.absolutePath());
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = i18n::text("fetch.download.error.write_failed").arg(path, file.errorString());
        return false;
    }
    const auto body = QJsonDocument(object).toJson(QJsonDocument::Compact);
    if (file.write(body) != body.size() || !file.commit()) {
        if (error) *error = i18n::text("fetch.support.save_failed").arg(path, file.errorString());
        return false;
    }
    return true;
}

} // namespace

bool betterProbeResult(const MirrorProbeResult &a, const MirrorProbeResult &b)
{
    if (a.ok != b.ok) return a.ok;
    if (!a.ok) return false;
    return a.elapsedMs < b.elapsedMs;
}

bool LauncherProxyConfig::configured() const
{
    return (mode == LauncherProxyMode::Http || mode == LauncherProxyMode::Socks5)
        && !host.trimmed().isEmpty() && port > 0 && port <= 65535;
}

QString LauncherProxyConfig::redactedDescription() const
{
    switch (mode) {
    case LauncherProxyMode::System:
        return i18n::text("fetch.proxy.system");
    case LauncherProxyMode::Direct:
        return i18n::text("fetch.proxy.direct");
    case LauncherProxyMode::Http:
    case LauncherProxyMode::Socks5:
        if (!configured()) return i18n::text("fetch.proxy.incomplete");
        {
            const QString type = mode == LauncherProxyMode::Http
                ? i18n::text("fetch.proxy.http") : i18n::text("fetch.proxy.socks5");
            const QString auth = (!user.isEmpty() || !密码.isEmpty())
                ? i18n::text("fetch.proxy.auth_required") : QString();
            return QStringLiteral("%1 %2:%3%4").arg(type, host.trimmed()).arg(port).arg(auth);
        }
    }
    return i18n::text("fetch.proxy.system");
}

QString launcherProxyConfigPath()
{
    return appDataFilePath(QStringLiteral("proxy.json"));
}

LauncherProxyConfig loadLauncherProxyConfig()
{
    LauncherProxyConfig config;
    QFile file(launcherProxyConfigPath());
    if (!file.open(QIODevice::ReadOnly)) return config;
    const auto document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject()) return config;
    const auto object = document.object();
    if (object.value(QStringLiteral("schema")).toInt(-1) != kProxySchema) return config;
    LauncherProxyMode mode = LauncherProxyMode::System;
    if (!parseProxyMode(object.value(QStringLiteral("mode")).toString(), &mode)) return config;
    config.mode = mode;
    config.host = object.value(QStringLiteral("host")).toString().trimmed();
    bool ok = false;
    const int port = object.value(QStringLiteral("port")).toVariant().toInt(&ok);
    config.port = ok ? port : 0;
    config.user = object.value(QStringLiteral("user")).toString();
    config.密码 = object.value(QStringLiteral("password")).toString();
    return config;
}

bool saveLauncherProxyConfig(const LauncherProxyConfig &config, QString *error)
{
    const QJsonObject object{{QStringLiteral("schema"), kProxySchema},
                             {QStringLiteral("mode"), proxyModeKey(config.mode)},
                             {QStringLiteral("host"), config.host.trimmed()},
                             {QStringLiteral("port"), config.port},
                             {QStringLiteral("user"), config.user},
                             {QStringLiteral("password"), config.密码}};
    return writeJsonAtomically(launcherProxyConfigPath(), object, error);
}

bool parseKdeProxySettings(const QString &kioslaverc, LauncherProxyConfig *out)
{
    if (!out) return false;
    bool inProxySection = false;
    bool typeSeen = false;
    int proxyType = 1;
    QString httpProxy;
    QString httpsProxy;
    QString socksProxy;

    const auto lines = kioslaverc.split(QLatin1Char('\n'));
    for (const auto &rawLine : lines) {
        const auto line = rawLine.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))
            || line.startsWith(QLatin1Char(';'))) {
            continue;
        }
        if (line.startsWith(QLatin1Char('[')) && line.endsWith(QLatin1Char(']'))) {
            inProxySection = line.mid(1, line.size() - 2).trimmed().compare(
                QStringLiteral("Proxy Settings"), Qt::CaseInsensitive) == 0;
            continue;
        }
        if (!inProxySection) continue;
        const int equals = line.indexOf(QLatin1Char('='));
        if (equals <= 0) continue;
        const auto key = line.left(equals).trimmed();
        const auto value = line.mid(equals + 1).trimmed();
        if (key.compare(QStringLiteral("ProxyType"), Qt::CaseInsensitive) == 0) {
            bool ok = false;
            const int parsed = value.toInt(&ok);
            if (ok) {
                proxyType = parsed;
                typeSeen = true;
            }
        } else if (key.compare(QStringLiteral("httpProxy"), Qt::CaseInsensitive) == 0) {
            httpProxy = value;
        } else if (key.compare(QStringLiteral("httpsProxy"), Qt::CaseInsensitive) == 0) {
            httpsProxy = value;
        } else if (key.compare(QStringLiteral("socksProxy"), Qt::CaseInsensitive) == 0) {
            socksProxy = value;
        }
        // NoProxyFor 与其他键忽略：kioslaverc 会保留上次手动填写的条目，
        // 是否启用要看 ProxyType。
    }
    // 0=直连、2=系统/自动：手动代理未启用，不返回任何代理。
    if (typeSeen && (proxyType == 0 || proxyType == 2)) return false;

    const QStringList candidates{httpProxy, httpsProxy, socksProxy};
    for (const auto &candidate : candidates) {
        LauncherProxyMode mode = LauncherProxyMode::Http;
        QString host;
        int port = 0;
        if (!parseProxyEndpoint(candidate, &mode, &host, &port)) continue;
        if (host.isEmpty() || port <= 0) continue;
        out->mode = mode;
        out->host = host;
        out->port = port;
        out->user.clear();
        out->密码.clear();
        return true;
    }
    return false;
}

QString mirrorProbeCachePath()
{
    return appDataFilePath(QStringLiteral("mirror-probe.json"));
}

QVector<MirrorProbeResult> loadMirrorProbeCache()
{
    QVector<MirrorProbeResult> results;
    QFile file(mirrorProbeCachePath());
    if (!file.open(QIODevice::ReadOnly)) return results;
    const auto document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject()) return results;
    const auto object = document.object();
    if (object.value(QStringLiteral("schema")).toInt(-1) != kMirrorProbeSchema) return results;
    bool timestampOk = false;
    const qint64 timestamp = object.value(QStringLiteral("timestamp"))
                                 .toVariant().toLongLong(&timestampOk);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!timestampOk || timestamp <= 0 || timestamp > now + 60000
        || now - timestamp > kProbeCacheMaxAgeMs) {
        return results;
    }
    const auto array = object.value(QStringLiteral("results")).toArray();
    for (const auto &value : array) {
        if (!value.isObject()) continue;
        const auto entry = value.toObject();
        DownloadSource source = DownloadSource::Official;
        if (!parseSourceKey(entry.value(QStringLiteral("source")).toString(), &source)) continue;
        MirrorProbeResult result;
        result.source = source;
        result.elapsedMs = entry.value(QStringLiteral("elapsedMs")).toInt(-1);
        result.ok = entry.value(QStringLiteral("ok")).toBool(false);
        if (result.ok && result.elapsedMs < 0) continue;
        results.append(result);
    }
    bool anyOk = false;
    for (const auto &result : results) {
        if (result.ok) {
            anyOk = true;
            break;
        }
    }
    if (!anyOk && now - timestamp > kProbeShortCacheMaxAgeMs) return {};
    std::sort(results.begin(), results.end(), betterProbeResult);
    return results;
}

bool saveMirrorProbeCache(const QVector<MirrorProbeResult> &results)
{
    QJsonArray array;
    for (const auto &result : results) {
        array.append(QJsonObject{{QStringLiteral("source"), sourceKey(result.source)},
                                 {QStringLiteral("elapsedMs"), result.elapsedMs},
                                 {QStringLiteral("ok"), result.ok}});
    }
    const QJsonObject object{{QStringLiteral("schema"), kMirrorProbeSchema},
                             {QStringLiteral("timestamp"), QDateTime::currentMSecsSinceEpoch()},
                             {QStringLiteral("results"), array}};
    return writeJsonAtomically(mirrorProbeCachePath(), object, nullptr);
}

QString chunkMetaPathFor(const QString &finalPath)
{
    return finalPath + QStringLiteral(".part.meta");
}

bool readChunkMeta(const QString &finalPath, ChunkMeta *meta)
{
    if (!meta) return false;
    QFile file(chunkMetaPathFor(finalPath));
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject()) return false;
    const auto object = document.object();
    const int schema = object.value(QStringLiteral("schema")).toInt(-1);
    if (schema != 1 && schema != 2) return false;

    ChunkMeta loaded;
    loaded.schema = 2;  // schema 1 读取后统一升级为 schema 2
    loaded.validator = object.value(QStringLiteral("validator")).toString().toUtf8();
    bool totalOk = false;
    const qint64 totalSize = object.value(QStringLiteral("totalSize"))
                                 .toVariant().toLongLong(&totalOk);
    loaded.totalSize = totalOk ? totalSize : -1;
    if (schema == 2) {
        const auto array = object.value(QStringLiteral("completed")).toArray();
        for (const auto &value : array) {
            if (!value.isObject()) continue;
            const auto entry = value.toObject();
            bool startOk = false;
            bool endOk = false;
            const qint64 start = entry.value(QStringLiteral("start"))
                                     .toVariant().toLongLong(&startOk);
            const qint64 end = entry.value(QStringLiteral("end"))
                                   .toVariant().toLongLong(&endOk);
            if (!startOk || !endOk) continue;
            mergeByteRanges(loaded.completed, {start, end});
        }
    }
    *meta = loaded;
    return true;
}

bool saveChunkMeta(const QString &finalPath, const ChunkMeta &meta)
{
    QJsonArray array;
    QVector<ByteRange> normalized = meta.completed;
    mergeByteRanges(normalized, {});
    for (const auto &range : normalized) {
        array.append(QJsonObject{{QStringLiteral("start"), range.start},
                                 {QStringLiteral("end"), range.end}});
    }
    const QJsonObject object{{QStringLiteral("schema"), 2},
                             {QStringLiteral("validator"), QString::fromUtf8(meta.validator)},
                             {QStringLiteral("totalSize"), meta.totalSize},
                             {QStringLiteral("completed"), array}};
    return writeJsonAtomically(chunkMetaPathFor(finalPath), object, nullptr);
}

void clearChunkMeta(const QString &finalPath)
{
    QFile::remove(chunkMetaPathFor(finalPath));
}

void mergeByteRanges(QVector<ByteRange> &ranges, ByteRange added)
{
    QVector<ByteRange> all = ranges;
    if (added.end > added.start) all.append(added);
    std::sort(all.begin(), all.end(), [](const ByteRange &a, const ByteRange &b) {
        return a.start < b.start || (a.start == b.start && a.end < b.end);
    });
    QVector<ByteRange> merged;
    for (const auto &range : all) {
        if (range.end <= range.start) continue;
        if (!merged.isEmpty() && range.start <= merged.last().end) {
            merged.last().end = qMax(merged.last().end, range.end);
        } else {
            merged.append(range);
        }
    }
    ranges = merged;
}

bool allRangesComplete(const QVector<ByteRange> &ranges, qint64 totalSize)
{
    if (totalSize < 0) return false;
    if (totalSize == 0) return true;
    QVector<ByteRange> merged = ranges;
    mergeByteRanges(merged, {});
    qint64 cursor = 0;
    for (const auto &range : merged) {
        if (range.start > cursor) return false;
        cursor = qMax(cursor, range.end);
        if (cursor >= totalSize) return true;
    }
    return false;
}

QVector<ByteRange> pendingByteRanges(const QVector<ByteRange> &completed, qint64 totalSize,
                                     int chunkCount)
{
    QVector<ByteRange> pending;
    if (totalSize <= 0) return pending;
    const int count = qMax(1, chunkCount);
    const qint64 chunkSize = qMax<qint64>(1, totalSize / count + (totalSize % count ? 1 : 0));

    QVector<ByteRange> merged = completed;
    mergeByteRanges(merged, {});
    // 把一段未覆盖的空隙按 chunkSize 网格切分，使各分片边界对齐。
    auto appendGap = [&](qint64 start, qint64 end) {
        qint64 pos = start;
        while (pos < end) {
            const qint64 remainder = pos % chunkSize;
            const qint64 step = remainder == 0 ? chunkSize : chunkSize - remainder;
            const qint64 next = qMin(end, pos + step);
            pending.append({pos, next});
            pos = next;
        }
    };
    qint64 cursor = 0;
    for (const auto &range : merged) {
        const qint64 start = qMax<qint64>(0, range.start);
        const qint64 end = qMin(totalSize, range.end);
        if (end <= start) continue;
        if (start > cursor) appendGap(cursor, qMin(start, totalSize));
        cursor = qMax(cursor, end);
        if (cursor >= totalSize) return pending;
    }
    if (cursor < totalSize) appendGap(cursor, totalSize);
    return pending;
}

bool shiftCompletedRangesForRestart(ChunkMeta *meta)
{
    if (!meta) return false;
    // 服务端返回 200（完整内容而非 206）时，旧区间不再对应新内容，必须从头开始。
    meta->completed.clear();
    return true;
}