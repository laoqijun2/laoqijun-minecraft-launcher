#include "packnetwork.h"
#include "downloadsupport.h"
#include "i18n.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QUuid>
#include <QUrlQuery>
#include <QtEndian>
#include <algorithm>

namespace packs {
namespace net {
namespace {

constexpr int kMaxRedirects = 5;
constexpr int kApiStallTimeoutMs = 20000;
constexpr int kApiTotalTimeoutMs = 30000;
constexpr int kDownloadStallTimeoutMs = 30000;
constexpr int kDownloadTotalTimeoutMs = 30 * 60 * 1000;
const QByteArray kUserAgent = QByteArrayLiteral("qt-minecraft-launcher/0.1");
const QByteArray kCurseHeader = QByteArrayLiteral("x-api-key");

bool isCancelled(const DownloadCancelPtr &cancel) { return cancel && cancel->isCancelled(); }

QString cancelledError() { return i18n::text("packio.network.cancelled"); }

bool validHex(const QString &value, int hexLength)
{
    if (value.size() != hexLength) return false;
    for (const QChar c : value) {
        const ushort u = c.toLower().unicode();
        if (!((u >= 48 && u <= 57) || (u >= 97 && u <= 102))) return false;
    }
    return true;
}

bool validApiKey(const QString &key)
{
    if (key.isEmpty() || key.size() > 512) return false;
    for (const QChar c : key) {
        const ushort u = c.unicode();
        if (u < 0x21 || u > 0x7e) return false;
    }
    return true;
}

// 内网 / 回环 / 链路本地 / 保留段 IPv4。
bool privateIpv4(quint32 v)
{
    const unsigned a = (v >> 24) & 0xff;
    const unsigned b = (v >> 16) & 0xff;
    const unsigned c = (v >> 8) & 0xff;
    if (a == 0 || a == 10 || a == 127 || a >= 224) return true;
    if (a == 100 && b >= 64 && b <= 127) return true;
    if (a == 169 && b == 254) return true;
    if (a == 172 && b >= 16 && b <= 31) return true;
    if (a == 192 && b == 168) return true;
    if (a == 192 && b == 0 && c == 0) return true;
    if (a == 198 && (b == 18 || b == 19)) return true;
    if (a == 198 && b == 51 && c == 100) return true;
    if (a == 203 && b == 0 && c == 113) return true;
    return false;
}

bool allowedHost(const QString &rawHost)
{
    QString host = rawHost.trimmed().toLower();
    while (host.endsWith(QChar(46))) host.chop(1);
    if (host.isEmpty()) return false;
    QHostAddress address;
    if (address.setAddress(host)) {
        if (address.protocol() == QAbstractSocket::IPv4Protocol)
            return !privateIpv4(address.toIPv4Address());
        if (address.protocol() == QAbstractSocket::IPv6Protocol) {
            QHostAddress loopback; loopback.setAddress(QStringLiteral("::1"));
            QHostAddress any; any.setAddress(QStringLiteral("::"));
            if (address == loopback || address == any) return false;
            if (address.isMulticast() || address.isLinkLocal() || address.isSiteLocal()) return false;
            QHostAddress ula; ula.setAddress(QStringLiteral("fc00::"));
            QHostAddress linkLocal; linkLocal.setAddress(QStringLiteral("fe80::"));
            QHostAddress mapped; mapped.setAddress(QStringLiteral("::ffff:0:0"));
            QHostAddress multicast; multicast.setAddress(QStringLiteral("ff00::"));
            QHostAddress doc; doc.setAddress(QStringLiteral("2001:db8::"));
            if (address.isInSubnet(ula, 7) || address.isInSubnet(linkLocal, 10)
                || address.isInSubnet(mapped, 96) || address.isInSubnet(multicast, 8)
                || address.isInSubnet(doc, 32)) return false;
            return true;
        }
        return false;
    }
    if (host == QStringLiteral("localhost") || host.endsWith(QStringLiteral(".localhost"))) return false;
    static const QStringList suffixes = {
        QStringLiteral("localhost"), QStringLiteral("local"), QStringLiteral("localdomain"),
        QStringLiteral("internal"), QStringLiteral("lan"), QStringLiteral("home"),
        QStringLiteral("home.arpa"), QStringLiteral("intranet"), QStringLiteral("corp"),
        QStringLiteral("test"), QStringLiteral("invalid")};
    for (const auto &suffix : suffixes) {
        if (host == suffix || host.endsWith(QStringLiteral(".") + suffix)) return false;
    }
    // 单段主机名按内网名处理（例如 nas、router）。
    if (!host.contains(QChar(46))) return false;
    for (const QChar c : host) {
        const ushort u = c.unicode();
        if (u <= 0x20 || u >= 0x7f) return false;
    }
    return true;
}

bool hasControlChars(const QByteArray &value)
{
    for (const char c : value) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7f) return true;
    }
    return false;
}

// 预算/写入上限检查：Content-Length 提前拒绝，正文边收边计。
bool looksLikeCredentialName(const QString &key)
{
    const QString k = key.toLower();
    return k == QStringLiteral("accesstoken") || k == QStringLiteral("access_token")
        || k == QStringLiteral("token") || k == QStringLiteral("authorization")
        || k == QStringLiteral("session") || k == QStringLiteral("identitytoken")
        || k == QStringLiteral("apikey") || k == QStringLiteral("api_key")
        || k == QStringLiteral("x-api-key");
}

const QSet<QString> &reservedDeviceNames()
{
    static const QSet<QString> names = {
        QStringLiteral("CON"), QStringLiteral("PRN"), QStringLiteral("AUX"), QStringLiteral("NUL"),
        QStringLiteral("COM1"), QStringLiteral("COM2"), QStringLiteral("COM3"), QStringLiteral("COM4"),
        QStringLiteral("COM5"), QStringLiteral("COM6"), QStringLiteral("COM7"), QStringLiteral("COM8"),
        QStringLiteral("COM9"), QStringLiteral("LPT1"), QStringLiteral("LPT2"), QStringLiteral("LPT3"),
        QStringLiteral("LPT4"), QStringLiteral("LPT5"), QStringLiteral("LPT6"), QStringLiteral("LPT7"),
        QStringLiteral("LPT8"), QStringLiteral("LPT9")};
    return names;
}

bool isForbiddenNameChar(const QChar &c)
{
    const ushort u = c.unicode();
    return u == 60 || u == 62 || u == 58 || u == 34 || u == 47 || u == 92 || u == 124 || u == 63 || u == 42;
}

bool reservedDeviceName(const QString &name)
{
    const QString stem = name.section(QChar(46), 0, 0).trimmed().toUpper();
    return reservedDeviceNames().contains(stem);
}

// 供测试读取的纯函数实现；对外声明在 packnetwork.h。
bool hasUnsafeQuery(const QUrl &url)
{
    const auto query = QUrlQuery(url);
    for (const auto &pair : query.queryItems()) {
        if (looksLikeCredentialName(pair.first)) return true;
    }
    return false;
}

struct TempCleanup {
    QString path;
    bool active = true;
    TempCleanup() = default;
    explicit TempCleanup(QString p) : path(std::move(p)) {}
    ~TempCleanup() { if (active && !path.isEmpty()) QFile::remove(path); }
    TempCleanup(const TempCleanup &) = delete;
    TempCleanup &operator=(const TempCleanup &) = delete;
    void dismiss() { active = false; }
};

QString uniquePartPathIn(const QString &directory)
{
    return directory + QStringLiteral("/.pack-") + QUuid::createUuid().toString(QUuid::Id128)
        + QStringLiteral(".part");
}

QString uniquePartPath(const QString &target)
{
    return uniquePartPathIn(QFileInfo(target).absolutePath());
}

struct Expected {
    QString sha1, sha512, sha256;
    qint64 size = -1;
};

struct Hashes {
    QString sha1, sha512, sha256;
    qint64 size = -1;
};

struct Identity {
    Hashes hashes;
    quint32 fingerprint = 0;
};

struct Resolved {
    QString platform, projectId, versionId, title, fileName;
    QUrl url;
    Hashes hashes;
};

void mixBlock(const char *p, quint32 &h)
{
    quint32 k = qFromLittleEndian<quint32>(reinterpret_cast<const uchar *>(p));
    const quint32 m = 0x5bd1e995u;
    k *= m; k ^= k >> 24; k *= m;
    h *= m; h ^= k;
}

quint32 finishMurmur(quint32 h, const QByteArray &tail)
{
    const quint32 m = 0x5bd1e995u;
    const int n = tail.size();
    if (n >= 3) h ^= static_cast<quint32>(static_cast<unsigned char>(tail.at(2))) << 16;
    if (n >= 2) h ^= static_cast<quint32>(static_cast<unsigned char>(tail.at(1))) << 8;
    if (n >= 1) {
        h ^= static_cast<quint32>(static_cast<unsigned char>(tail.at(0)));
        h *= m;
    }
    h ^= h >> 13; h *= m; h ^= h >> 15;
    return h;
}

bool readIdentity(const QString &path, Identity *out, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = i18n::text("packio.network.identity.readFailed").arg(file.errorString());
        return false;
    }
    const qint64 total = file.size();
    if (total < 0 || total > 0xffffffffLL) {
        if (error) *error = i18n::text("packio.network.identity.sizeOutOfRange");
        return false;
    }
    QCryptographicHash sha1(QCryptographicHash::Sha1);
    QCryptographicHash sha256(QCryptographicHash::Sha256);
    QCryptographicHash sha512(QCryptographicHash::Sha512);
    quint32 h = 1u ^ static_cast<quint32>(total);
    qint64 remaining = total;
    QByteArray tail;
    char buffer[64 * 1024];
    while (remaining > 0) {
        const qint64 want = qMin<qint64>(sizeof(buffer), remaining);
        const qint64 n = file.read(buffer, want);
        if (n <= 0) {
            if (error) *error = i18n::text("packio.network.identity.readInterrupted");
            return false;
        }
        remaining -= n;
        const QByteArrayView view(buffer, n);
        sha1.addData(view);
        sha256.addData(view);
        sha512.addData(view);
        int i = 0;
        if (!tail.isEmpty()) {
            while (i < n && tail.size() < 4) tail.append(buffer[i++]);
            if (tail.size() == 4) { mixBlock(tail.constData(), h); tail.clear(); }
        }
        for (; i + 4 <= n; i += 4) mixBlock(buffer + i, h);
        if (i < n) tail = QByteArray(buffer + i, static_cast<int>(n - i));
    }
    h = finishMurmur(h, tail);
    if (out) {
        out->hashes.sha1 = QString::fromLatin1(sha1.result().toHex());
        out->hashes.sha256 = QString::fromLatin1(sha256.result().toHex());
        out->hashes.sha512 = QString::fromLatin1(sha512.result().toHex());
        out->hashes.size = total;
        out->fingerprint = h;
    }
    return true;
}

// 把清单声明的大小/哈希整理成期望值；格式错误直接拒绝。
bool declaredExpected(const File &file, Expected *out, QString *error)
{
    *out = Expected();
    auto check = [&](const QString &value, int length, const QString &label, QString *slot) -> bool {
        const QString v = value.trimmed();
        if (v.isEmpty()) return true;
        if (!validHex(v, length)) {
            if (error) *error = i18n::text("packio.network.manifest.invalidHashFormat").arg(label);
            return false;
        }
        *slot = v.toLower();
        return true;
    };
    if (!check(file.sha1, 40, QStringLiteral("SHA-1"), &out->sha1)
        || !check(file.sha256, 64, QStringLiteral("SHA-256"), &out->sha256)
        || !check(file.sha512, 128, QStringLiteral("SHA-512"), &out->sha512)) return false;
    if (file.size < -1) {
        if (error) *error = i18n::text("packio.network.manifest.invalidSize");
        return false;
    }
    if (file.size > kMaxItemBytes) {
        if (error) *error = i18n::text("packio.network.manifest.sizeExceedsLimit");
        return false;
    }
    out->size = file.size;
    return true;
}

bool mergeExpected(Expected *target, const Hashes &extra, QString *error)
{
    auto mergeHash = [&](const QString &label, QString *slot, const QString &value) -> bool {
        const QString v = value.trimmed().toLower();
        if (v.isEmpty()) return true;
        if (!slot->isEmpty() && slot->compare(v, Qt::CaseInsensitive) != 0) {
            if (error) *error = i18n::text("packio.network.manifest.hashMismatch").arg(label);
            return false;
        }
        *slot = v;
        return true;
    };
    if (!mergeHash(i18n::text("packio.network.manifest.sourceFingerprintLabel"), &target->sha1, extra.sha1)
        || !mergeHash(i18n::text("packio.network.manifest.sourceFingerprintLabel"), &target->sha256, extra.sha256)
        || !mergeHash(i18n::text("packio.network.manifest.sourceFingerprintLabel"), &target->sha512, extra.sha512)) return false;
    if (extra.size >= 0) {
        if (target->size >= 0 && target->size != extra.size) {
            if (error) *error = i18n::text("packio.network.manifest.sourceSizeMismatch");
            return false;
        }
        target->size = extra.size;
    }
    if (target->size > kMaxItemBytes) {
        if (error) *error = i18n::text("packio.network.verify.sizeExceedsLimit");
        return false;
    }
    return true;
}

bool verifyExpected(const Identity &actual, const Expected &expected, QString *error)
{
    if (expected.size >= 0 && actual.hashes.size != expected.size) {
        if (error) *error = i18n::text("packio.network.verify.sizeMismatch").arg(expected.size).arg(actual.hashes.size);
        return false;
    }
    if (!expected.sha1.isEmpty() && actual.hashes.sha1.compare(expected.sha1, Qt::CaseInsensitive) != 0) {
        if (error) *error = i18n::text("packio.network.verify.sha1Mismatch");
        return false;
    }
    if (!expected.sha256.isEmpty() && actual.hashes.sha256.compare(expected.sha256, Qt::CaseInsensitive) != 0) {
        if (error) *error = i18n::text("packio.network.verify.sha256Mismatch");
        return false;
    }
    if (!expected.sha512.isEmpty() && actual.hashes.sha512.compare(expected.sha512, Qt::CaseInsensitive) != 0) {
        if (error) *error = i18n::text("packio.network.verify.sha512Mismatch");
        return false;
    }
    return true;
}

void runEventLoop(QNetworkReply *reply, const DownloadCancelPtr &cancel, int timeoutMs, bool *timedOut)
{
    QEventLoop loop;
    QTimer guard;
    guard.setSingleShot(true);
    QTimer cancelWatch;
    cancelWatch.setInterval(40);
    bool fired = false;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&guard, &QTimer::timeout, reply, [&]() { fired = true; reply->abort(); });
    QObject::connect(&cancelWatch, &QTimer::timeout, reply, [&]() { if (isCancelled(cancel)) reply->abort(); });
    guard.start(timeoutMs);
    cancelWatch.start();
    if (!reply->isFinished()) loop.exec();
    guard.stop();
    cancelWatch.stop();
    if (timedOut) *timedOut = fired;
}

// 真实网络传输：只允许公网 HTTPS；手动逐跳跟随重定向并校验目标；凭据头按目标主机过滤；
// 使用线程局部的共享 QNAM（连接复用）并应用启动器代理设置；带总超时、停滞超时与大小上限。
class NetworkTransport final : public Transport {
public:
    bool send(const Request &request, const DownloadCancelPtr &cancel, Response *response, QString *error) override
    {
        if (!response) { if (error) *error = i18n::text("packio.network.request.missingResponse"); return false; }
        *response = Response();
        const QByteArray method = request.method.trimmed().toUpper().isEmpty() ? QByteArrayLiteral("GET") : request.method.trimmed().toUpper();
        if (method != QByteArrayLiteral("GET") && method != QByteArrayLiteral("POST")) {
            if (error) *error = i18n::text("packio.network.request.unsupportedMethod");
            return false;
        }
        if (!publicHttpsUrl(request.url)) {
            if (error) *error = i18n::text("packio.network.request.unsafeUrl");
            return false;
        }
        if (isCancelled(cancel)) { if (error) *error = cancelledError(); return false; }
        const qint64 maxBytes = request.maxBytes > 0 ? request.maxBytes : kMaxApiBytes;
        const LauncherProxyConfig proxy = effectiveProxyConfig();
        QNetworkAccessManager *network = sharedNetworkManager(proxy);
        QUrl target = request.url;
        for (int hop = 0; hop <= kMaxRedirects; ++hop) {
            if (isCancelled(cancel)) { if (error) *error = cancelledError(); return false; }
            if (!publicHttpsUrl(target)) {
                if (error) *error = i18n::text("packio.network.request.redirectRejected");
                return false;
            }
            QNetworkRequest qreq(target);
            qreq.setHeader(QNetworkRequest::UserAgentHeader, kUserAgent);
            qreq.setTransferTimeout(kApiStallTimeoutMs);
            qreq.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
            qreq.setAttribute(QNetworkRequest::Http2AllowedAttribute, true);
            const auto hopHeaders = headersForHop(request.url, target, request.headers);
            bool hasContentType = false;
            for (auto it = hopHeaders.cbegin(); it != hopHeaders.cend(); ++it) {
                qreq.setRawHeader(it.key(), it.value());
                if (it.key().toLower() == QByteArrayLiteral("content-type")) hasContentType = true;
            }
            if (method == QByteArrayLiteral("POST") && !request.body.isEmpty() && !hasContentType)
                qreq.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));
            QNetworkReply *reply = method == QByteArrayLiteral("GET") ? network->get(qreq) : network->post(qreq, request.body);
            QByteArray body;
            bool oversize = false;
            const auto collect = [&]() {
                if (oversize) { reply->readAll(); return; }
                const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const QByteArray chunk = reply->readAll();
                if (status < 200 || status >= 300) return;
                if (body.size() + chunk.size() > maxBytes) { oversize = true; reply->abort(); return; }
                body += chunk;
            };
            QObject::connect(reply, &QNetworkReply::readyRead, reply, collect);
            bool timedOut = false;
            runEventLoop(reply, cancel, kApiTotalTimeoutMs, &timedOut);
            collect();
            const bool wasCancelled = isCancelled(cancel);
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto errorCode = reply->error();
            const QString netError = reply->errorString();
            const QUrl redirect = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
            reply->deleteLater();
            if (wasCancelled) { if (error) *error = cancelledError(); return false; }
            if (oversize) {
                if (error) *error = i18n::text("packio.network.request.responseTooLarge").arg(maxBytes);
                return false;
            }
            if (timedOut) { if (error) *error = i18n::text("packio.network.request.timeout"); return false; }
            if (status >= 300 && status < 400) {
                if (method != QByteArrayLiteral("GET")) {
                    if (error) *error = i18n::text("packio.network.request.redirectWithBodyRejected").arg(status);
                    return false;
                }
                if (redirect.isEmpty()) { if (error) *error = i18n::text("packio.network.request.redirectMissingLocation"); return false; }
                const QUrl next = target.resolved(redirect);
                if (!allowedRedirect(target, next)) {
                    if (error) *error = i18n::text("packio.network.request.redirectUnsafeUrl");
                    return false;
                }
                if (hop == kMaxRedirects) { if (error) *error = i18n::text("packio.network.redirectTooMany"); return false; }
                target = next;
                continue;
            }
            if (status == 0) {
                if (error) *error = i18n::text("packio.network.request.failed").arg(netError.isEmpty() ? i18n::text("packio.network.connectionError") : netError);
                return false;
            }
            if (status >= 200 && status < 300 && errorCode != QNetworkReply::NoError) {
                if (error) *error = i18n::text("packio.network.request.interrupted").arg(netError.isEmpty() ? i18n::text("packio.network.connectionError") : netError);
                return false;
            }
            response->status = status;
            response->body = body;
            return true;
        }
        if (error) *error = i18n::text("packio.network.redirectTooMany");
        return false;
    }

    bool download(const QUrl &url, const QString &partPath, qint64 maxBytes, const DownloadCancelPtr &cancel,
                  const ByteProgress &progress, qint64 *bytesWritten, QString *error) override
    {
        if (bytesWritten) *bytesWritten = 0;
        if (!publicHttpsUrl(url)) {
            if (error) *error = i18n::text("packio.network.download.unsafeUrl");
            return false;
        }
        if (partPath.trimmed().isEmpty()) { if (error) *error = i18n::text("packio.network.download.missingPartPath"); return false; }
        if (isCancelled(cancel)) { if (error) *error = cancelledError(); return false; }
        const qint64 limit = maxBytes > 0 ? maxBytes : kMaxItemBytes;
        const LauncherProxyConfig proxy = effectiveProxyConfig();
        QNetworkAccessManager *network = sharedNetworkManager(proxy);
        QUrl target = url;
        for (int hop = 0; hop <= kMaxRedirects; ++hop) {
            if (isCancelled(cancel)) { if (error) *error = cancelledError(); return false; }
            if (!publicHttpsUrl(target)) {
                if (error) *error = i18n::text("packio.network.download.redirectUnsafe");
                return false;
            }
            QNetworkRequest qreq(target);
            qreq.setHeader(QNetworkRequest::UserAgentHeader, kUserAgent);
            qreq.setTransferTimeout(kDownloadStallTimeoutMs);
            qreq.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
            qreq.setAttribute(QNetworkRequest::Http2AllowedAttribute, true);
            QNetworkReply *reply = network->get(qreq);
            QFile sink;
            bool sinkOpen = false;
            bool discard = false;
            bool oversize = false;
            bool writeError = false;
            qint64 written = 0;
            qint64 total = -1;
            QElapsedTimer progressClock;
            progressClock.start();
            const auto notify = [&](bool force) {
                if (!progress) return;
                if (!force && progressClock.elapsed() < 80) return;
                progressClock.restart();
                progress(written, total);
            };
            const auto consume = [&]() {
                if (isCancelled(cancel)) { reply->abort(); return; }
                const QByteArray chunk = reply->readAll();
                if (chunk.isEmpty()) return;
                if (!sinkOpen && !discard) {
                    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                    if (status < 200 || status >= 300) { discard = true; return; }
                    const qint64 contentLength = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
                    if (contentLength > limit) { oversize = true; discard = true; reply->abort(); return; }
                    total = contentLength > 0 ? contentLength : -1;
                    QDir().mkpath(QFileInfo(partPath).absolutePath());
                    sink.setFileName(partPath);
                    if (!sink.open(QIODevice::WriteOnly | QIODevice::Truncate)) { writeError = true; discard = true; reply->abort(); return; }
                    sinkOpen = true;
                }
                if (discard) return;
                if (written + chunk.size() > limit) { oversize = true; reply->abort(); return; }
                if (sink.write(chunk) != chunk.size()) { writeError = true; reply->abort(); return; }
                written += chunk.size();
                notify(false);
            };
            QObject::connect(reply, &QNetworkReply::readyRead, reply, consume);
            bool timedOut = false;
            runEventLoop(reply, cancel, kDownloadTotalTimeoutMs, &timedOut);
            if (!discard && !oversize && !writeError) {
                const QByteArray rest = reply->readAll();
                if (!rest.isEmpty()) {
                    if (!sinkOpen) {
                        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                        if (status >= 200 && status < 300) {
                            const qint64 contentLength = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
                            if (contentLength > limit) { oversize = true; }
                            else {
                                QDir().mkpath(QFileInfo(partPath).absolutePath());
                                sink.setFileName(partPath);
                                if (!sink.open(QIODevice::WriteOnly | QIODevice::Truncate)) writeError = true;
                                else sinkOpen = true;
                            }
                        } else { discard = true; }
                    }
                    if (sinkOpen && !oversize && !writeError) {
                        if (rest.size() > limit - written) oversize = true;
                        else if (sink.write(rest) != rest.size()) writeError = true;
                        else written += rest.size();
                    }
                }
            }
            if (sinkOpen) { sink.flush(); sink.close(); }
            const bool wasCancelled = isCancelled(cancel);
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto errorCode = reply->error();
            const QString netError = reply->errorString();
            const QUrl redirect = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
            reply->deleteLater();
            if (wasCancelled) { QFile::remove(partPath); if (error) *error = cancelledError(); return false; }
            if (oversize) { QFile::remove(partPath); if (error) *error = i18n::text("packio.network.download.sizeExceedsLimit").arg(limit); return false; }
            if (writeError) { QFile::remove(partPath); if (error) *error = i18n::text("packio.network.download.writePartFailed"); return false; }
            if (timedOut) { QFile::remove(partPath); if (error) *error = i18n::text("packio.network.download.timeout"); return false; }
            if (status >= 300 && status < 400) {
                QFile::remove(partPath);
                if (redirect.isEmpty()) { if (error) *error = i18n::text("packio.network.download.redirectMissingLocation"); return false; }
                const QUrl next = target.resolved(redirect);
                if (!allowedRedirect(target, next)) {
                    if (error) *error = i18n::text("packio.network.download.redirectUnsafe");
                    return false;
                }
                if (hop == kMaxRedirects) { if (error) *error = i18n::text("packio.network.redirectTooMany"); return false; }
                target = next;
                continue;
            }
            if (status < 200 || status >= 300) {
                QFile::remove(partPath);
                if (error) *error = status == 0
                    ? i18n::text("packio.network.download.failed").arg(netError.isEmpty() ? i18n::text("packio.network.networkError") : netError)
                    : i18n::text("packio.network.download.httpFailed").arg(status);
                return false;
            }
            if (errorCode != QNetworkReply::NoError) {
                QFile::remove(partPath);
                if (error) *error = i18n::text("packio.network.download.interrupted").arg(netError.isEmpty() ? i18n::text("packio.network.networkError") : netError);
                return false;
            }
            if (!sinkOpen) {
                QDir().mkpath(QFileInfo(partPath).absolutePath());
                QFile empty(partPath);
                if (!empty.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    if (error) *error = i18n::text("packio.network.download.writePartFailed");
                    return false;
                }
            }
            if (total >= 0 && written != total) {
                QFile::remove(partPath);
                if (error) *error = i18n::text("packio.network.download.incomplete").arg(total).arg(written);
                return false;
            }
            notify(true);
            if (bytesWritten) *bytesWritten = written;
            return true;
        }
        if (error) *error = i18n::text("packio.network.redirectTooMany");
        return false;
    }
};

thread_local Transport *g_testTransport = nullptr;

} // namespace

Transport *defaultTransport()
{
    static NetworkTransport instance;
    return &instance;
}

Transport *activeTransport() { return g_testTransport ? g_testTransport : defaultTransport(); }

void setTransportForTests(Transport *transport) { g_testTransport = transport; }

bool publicHttpsUrl(const QUrl &url)
{
    if (!url.isValid() || url.isEmpty()) return false;
    if (url.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) != 0) return false;
    if (!url.userInfo().isEmpty()) return false;
    if (url.host().isEmpty()) return false;
    if (hasUnsafeQuery(url)) return false;
    return allowedHost(url.host());
}

bool allowedRedirect(const QUrl &from, const QUrl &to)
{
    return publicHttpsUrl(from) && publicHttpsUrl(to);
}

bool curseApiHost(const QUrl &url)
{
    if (!url.isValid()) return false;
    if (url.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) != 0) return false;
    if (!url.userInfo().isEmpty()) return false;
    if (url.host().compare(QLatin1String("api.curseforge.com"), Qt::CaseInsensitive) != 0) return false;
    return url.port() == -1 || url.port() == 443;
}

QHash<QByteArray, QByteArray> headersForHop(const QUrl &start, const QUrl &target,
                                           const QHash<QByteArray, QByteArray> &headers)
{
    QHash<QByteArray, QByteArray> out;
    const bool credentialHop = curseApiHost(start) && curseApiHost(target);
    for (auto it = headers.cbegin(); it != headers.cend(); ++it) {
        const QByteArray name = it.key().toLower();
        if (name.isEmpty() || hasControlChars(name) || hasControlChars(it.value())) continue;
        if (name == kCurseHeader || name == QByteArrayLiteral("authorization")
            || name == QByteArrayLiteral("cookie") || name == QByteArrayLiteral("proxy-authorization")) {
            if (name == kCurseHeader && credentialHop) out.insert(it.key(), it.value());
            continue;
        }
        out.insert(it.key(), it.value());
    }
    return out;
}

bool safeRelativePath(const QString &path)
{
    if (path.isEmpty() || path.size() > 400) return false;
    if (path.startsWith(QChar(47)) || path.startsWith(QChar(92))) return false;
    if (path.contains(QChar(92))) return false;
    if (path.contains(QChar(58))) return false;
    const auto parts = path.split(QChar(47));
    for (const auto &part : parts) {
        if (part.isEmpty() || part == QStringLiteral(".") || part == QStringLiteral("..")) return false;
        if (part.endsWith(QChar(32)) || part.endsWith(QChar(46))) return false;
        for (const QChar c : part) {
            const ushort u = c.unicode();
            if (u < 0x20 || u == 0x7f) return false;
            if (isForbiddenNameChar(c)) return false;
        }
        if (reservedDeviceName(part)) return false;
    }
    return true;
}

QString safeFileName(const QString &untrusted)
{
    QString name = untrusted;
    while (name.contains(QChar(92))) name.replace(QChar(92), QChar(47));
    const int slash = name.lastIndexOf(QChar(47));
    if (slash >= 0) name = name.mid(slash + 1);
    QString out;
    out.reserve(name.size());
    for (const QChar c : name) {
        const ushort u = c.unicode();
        if (u < 0x20 || u == 0x7f) continue;
        if (isForbiddenNameChar(c)) { out += QChar(95); continue; }
        out += c;
    }
    out = out.simplified();
    while (out.endsWith(QChar(46)) || out.endsWith(QChar(32))) out.chop(1);
    while (out.startsWith(QChar(46))) out.remove(0, 1);
    out = out.simplified();
    if (out.isEmpty()) return {};
    QString suffix;
    QString base = out;
    const int dot = out.lastIndexOf(QChar(46));
    if (dot > 0 && out.size() - dot <= 12) {
        suffix = out.mid(dot);
        base = out.left(dot);
    }
    while (!base.isEmpty() && (base + suffix).toUtf8().size() > 180) base.chop(1);
    base = base.trimmed();
    while (base.endsWith(QChar(46)) || base.endsWith(QChar(32))) base.chop(1);
    while (base.startsWith(QChar(46))) base.remove(0, 1);
    if (base.isEmpty()) base = QStringLiteral("mod");
    out = base + suffix;
    if (reservedDeviceName(out)) out = QStringLiteral("_") + out;
    if (out.isEmpty() || out == QStringLiteral(".") || out == QStringLiteral("..")) return {};
    return out;
}

quint32 curseFingerprint(const QByteArray &bytes)
{
    quint32 h = 1u ^ static_cast<quint32>(bytes.size());
    int i = 0;
    for (; i + 4 <= bytes.size(); i += 4) mixBlock(bytes.constData() + i, h);
    return finishMurmur(h, bytes.mid(i));
}

quint32 curseFingerprintFile(const QString &path, qint64 *size, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = i18n::text("packio.network.identity.readFailed").arg(file.errorString());
        return 0;
    }
    const qint64 total = file.size();
    if (size) *size = total;
    if (total < 0 || total > 0xffffffffLL) {
        if (error) *error = i18n::text("packio.network.identity.sizeOutOfRange");
        return 0;
    }
    quint32 h = 1u ^ static_cast<quint32>(total);
    qint64 remaining = total;
    QByteArray tail;
    char buffer[64 * 1024];
    while (remaining > 0) {
        const qint64 n = file.read(buffer, qMin<qint64>(sizeof(buffer), remaining));
        if (n <= 0) {
            if (error) *error = i18n::text("packio.network.identity.readInterrupted");
            return 0;
        }
        remaining -= n;
        int i = 0;
        if (!tail.isEmpty()) {
            while (i < n && tail.size() < 4) tail.append(buffer[i++]);
            if (tail.size() == 4) { mixBlock(tail.constData(), h); tail.clear(); }
        }
        for (; i + 4 <= n; i += 4) mixBlock(buffer + i, h);
        if (i < n) tail = QByteArray(buffer + i, static_cast<int>(n - i));
    }
    return finishMurmur(h, tail);
}

// 以下为内部实现（JSON 解析、来源解析、落盘）。
namespace {

QString httpStatusMessage(const QString &service, int status)
{
    if (status == 404) return i18n::text("packio.network.http.notFound").arg(service);
    if (status == 429) return i18n::text("packio.network.http.tooManyRequests").arg(service);
    if (status == 401 || status == 403) return i18n::text("packio.network.http.accessDenied").arg(service).arg(status);
    if (status >= 500) return i18n::text("packio.network.http.serviceUnavailable").arg(service).arg(status);
    return i18n::text("packio.network.http.unexpectedStatus").arg(service).arg(status);
}

bool parseJsonObject(const QByteArray &body, QJsonObject *out, const QString &service, QString *error)
{
    QJsonParseError parseError;
    const auto doc = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) *error = i18n::text("packio.network.http.unparseableResponse").arg(service);
        return false;
    }
    *out = doc.object();
    return true;
}

// 解析 Modrinth 版本对象。wantSha1 非空时只接受 SHA-1 与该值一致的文件（用于按指纹识别）；
// 为空时优先 primary 文件。
bool parseModrinthVersion(const QByteArray &body, const QString &wantSha1,
                          const QString &fallbackVersionId, Resolved *out, QString *error)
{
    QJsonObject root;
    if (!parseJsonObject(body, &root, QStringLiteral("Modrinth "), error)) return false;
    Resolved r;
    r.platform = QStringLiteral("modrinth");
    r.projectId = root.value(QStringLiteral("project_id")).toString().trimmed();
    r.versionId = root.value(QStringLiteral("id")).toString().trimmed();
    if (r.versionId.isEmpty()) r.versionId = fallbackVersionId.trimmed();
    r.title = root.value(QStringLiteral("name")).toString().trimmed();
    if (r.title.isEmpty()) r.title = root.value(QStringLiteral("version_number")).toString().trimmed();
    const auto files = root.value(QStringLiteral("files")).toArray();
    if (files.isEmpty()) {
        if (error) *error = i18n::text("packio.network.modrinth.noDownloadableFile");
        return false;
    }
    QJsonObject chosen;
    for (const auto value : files) {
        const auto f = value.toObject();
        const QString sha1 = f.value(QStringLiteral("hashes")).toObject().value(QStringLiteral("sha1")).toString().trimmed();
        if (!wantSha1.isEmpty() && sha1.compare(wantSha1, Qt::CaseInsensitive) == 0) { chosen = f; break; }
        if (chosen.isEmpty() && f.value(QStringLiteral("primary")).toBool()) chosen = f;
    }
    if (chosen.isEmpty()) chosen = files.first().toObject();
    const auto hashes = chosen.value(QStringLiteral("hashes")).toObject();
    r.hashes.sha1 = hashes.value(QStringLiteral("sha1")).toString().trimmed().toLower();
    r.hashes.sha512 = hashes.value(QStringLiteral("sha512")).toString().trimmed().toLower();
    r.hashes.sha256 = hashes.value(QStringLiteral("sha256")).toString().trimmed().toLower();
    if (!validHex(r.hashes.sha1, 40)) r.hashes.sha1.clear();
    if (!validHex(r.hashes.sha512, 128)) r.hashes.sha512.clear();
    if (!validHex(r.hashes.sha256, 64)) r.hashes.sha256.clear();
    if (!wantSha1.isEmpty() && r.hashes.sha1.compare(wantSha1, Qt::CaseInsensitive) != 0) {
        if (error) *error = i18n::text("packio.network.modrinth.hashMismatch");
        return false;
    }
    if (r.projectId.isEmpty() || r.versionId.isEmpty()) {
        if (error) *error = i18n::text("packio.network.modrinth.missingIds");
        return false;
    }
    r.fileName = chosen.value(QStringLiteral("filename")).toString().trimmed();
    const auto sizeValue = chosen.value(QStringLiteral("size"));
    r.hashes.size = sizeValue.isDouble() ? sizeValue.toInteger(-1) : -1;
    const QUrl candidate(chosen.value(QStringLiteral("url")).toString().trimmed());
    if (publicHttpsUrl(candidate)) r.url = candidate;
    *out = r;
    return true;
}

// 解析 CurseForge File 对象。requireUrl 为真时缺下载地址属于明确的缺件错误；
// 指纹查询只需要 ID/标题，不强制带下载地址。
bool parseCurseFile(const QJsonObject &obj, const QString &fallbackProjectId,
                    const QString &fallbackVersionId, bool requireUrl, Resolved *out, QString *error)
{
    Resolved r;
    r.platform = QStringLiteral("curseforge");
    r.title = obj.value(QStringLiteral("displayName")).toString().trimmed();
    r.fileName = obj.value(QStringLiteral("fileName")).toString().trimmed();
    if (r.title.isEmpty()) r.title = r.fileName;
    const qint64 idNum = obj.value(QStringLiteral("id")).toInteger(-1);
    const qint64 modNum = obj.value(QStringLiteral("modId")).toInteger(-1);
    r.versionId = idNum > 0 ? QString::number(idNum) : fallbackVersionId.trimmed();
    r.projectId = modNum > 0 ? QString::number(modNum) : fallbackProjectId.trimmed();
    if (r.projectId.isEmpty() || r.versionId.isEmpty()) {
        if (error) *error = i18n::text("packio.network.curseforge.missingIds");
        return false;
    }
    const auto hashes = obj.value(QStringLiteral("hashes")).toArray();
    for (const auto value : hashes) {
        const auto h = value.toObject();
        const int algo = h.value(QStringLiteral("algo")).toInt(-1);
        const QString hex = h.value(QStringLiteral("value")).toString().trimmed().toLower();
        if (algo == 1 && validHex(hex, 40)) r.hashes.sha1 = hex;
        else if (algo == 3 && validHex(hex, 64)) r.hashes.sha256 = hex;
    }
    const auto lengthValue = obj.value(QStringLiteral("fileLength"));
    r.hashes.size = lengthValue.isDouble() ? lengthValue.toInteger(-1) : -1;
    const QString urlText = obj.value(QStringLiteral("downloadUrl")).toString().trimmed();
    if (urlText.isEmpty()) {
        if (requireUrl) {
            if (error) *error = i18n::text("packio.network.curseforge.noDownloadUrl");
            return false;
        }
    } else {
        const QUrl candidate(urlText);
        if (publicHttpsUrl(candidate)) r.url = candidate;
        else if (requireUrl) {
            if (error) *error = i18n::text("packio.network.curseforge.unsafeDownloadUrl");
            return false;
        }
    }
    *out = r;
    return true;
}

bool parseCurseFingerprint(const QByteArray &body, Resolved *out, QString *error)
{
    QJsonObject root;
    if (!parseJsonObject(body, &root, QStringLiteral("CurseForge "), error)) return false;
    const auto data = root.value(QStringLiteral("data")).toObject();
    const auto matches = data.value(QStringLiteral("exactMatches")).toArray();
    QString lastWhy;
    for (const auto value : matches) {
        const auto item = value.toObject();
        QJsonObject obj = item.value(QStringLiteral("file")).toObject();
        if (obj.isEmpty()) obj = item;
        if (!obj.contains(QStringLiteral("modId")) && item.contains(QStringLiteral("modId")))
            obj.insert(QStringLiteral("modId"), item.value(QStringLiteral("modId")));
        Resolved r;
        QString why;
        if (parseCurseFile(obj, {}, {}, false, &r, &why)) {
            *out = r;
            return true;
        }
        lastWhy = why;
    }
    // 空结果表示未找到（error 留空，由调用方表述为「未找到匹配」）；
    // 有匹配项但无法解析时返回具体原因。
    if (!matches.isEmpty()) {
        if (error) *error = lastWhy.isEmpty() ? i18n::text("packio.network.curseforge.fingerprintUnparseable") : lastWhy;
        return false;
    }
    return false;
}

bool apiSend(const QUrl &url, const QByteArray &method, const QHash<QByteArray, QByteArray> &headers,
             const QByteArray &body, qint64 maxBytes, const Context &ctx, Response *response, QString *error)
{
    Request request;
    request.method = method;
    request.url = url;
    request.headers = headers;
    request.body = body;
    request.maxBytes = maxBytes;
    if (!activeTransport()->send(request, ctx.cancel, response, error)) return false;
    if (!response) {
        if (error) *error = i18n::text("packio.network.noResponse");
        return false;
    }
    return true;
}

bool resolveModrinth(const QString &versionId, const QString &expectedProjectId, const File &probe,
                     const Context &ctx, Resolved *out, QString *error)
{
    const QString id = versionId.trimmed();
    static const QRegularExpression idPattern(QStringLiteral("^[A-Za-z0-9_-]{1,64}$"));
    if (!idPattern.match(id).hasMatch()) {
        if (error) *error = i18n::text("packio.network.modrinth.invalidVersionId");
        return false;
    }
    const QUrl url(QStringLiteral("https://api.modrinth.com/v2/version/") + id);
    QHash<QByteArray, QByteArray> headers;
    headers.insert(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json"));
    Response response;
    QString why;
    if (!apiSend(url, QByteArrayLiteral("GET"), headers, {}, kMaxApiBytes, ctx, &response, &why)) {
        if (error) *error = why;
        return false;
    }
    if (response.status == 404) {
        if (error) *error = i18n::text("packio.network.modrinth.versionNotFound").arg(id);
        return false;
    }
    if (response.status != 200) {
        if (error) *error = httpStatusMessage(QStringLiteral("Modrinth"), response.status);
        return false;
    }
    if (response.body.size() > kMaxApiBytes) {
        if (error) *error = i18n::text("packio.network.modrinth.responseTooLarge");
        return false;
    }
    Resolved r;
    if (!parseModrinthVersion(response.body, probe.sha1.trimmed(), id, &r, error)) return false;
    const QString declaredProject = expectedProjectId.trimmed();
    if (!declaredProject.isEmpty() && r.projectId != declaredProject) {
        if (error) *error = i18n::text("packio.network.modrinth.projectIdMismatch").arg(r.projectId, declaredProject);
        return false;
    }
    if (!r.url.isValid()) {
        if (error) *error = i18n::text("packio.network.modrinth.unsafeDownloadUrl");
        return false;
    }
    *out = r;
    return true;
}

bool resolveCurseForge(const QString &fileId, const QString &expectedProjectId, const Context &ctx, Resolved *out, QString *error)
{
    const QString key = ctx.curseKey.trimmed();
    if (key.isEmpty()) {
        if (error) *error = i18n::text("packio.network.curseforge.missingApiKey");
        return false;
    }
    if (!validApiKey(key)) {
        if (error) *error = i18n::text("packio.network.curseforge.invalidApiKey");
        return false;
    }
    const QString id = fileId.trimmed();
    static const QRegularExpression idPattern(QStringLiteral("^[0-9]{1,18}$"));
    if (!idPattern.match(id).hasMatch()) {
        if (error) *error = i18n::text("packio.network.curseforge.invalidFileId");
        return false;
    }
    QJsonObject bodyObject;
    QJsonArray fileIds;
    fileIds.append(id.toLongLong());
    bodyObject.insert(QStringLiteral("fileIds"), fileIds);
    const QByteArray body = QJsonDocument(bodyObject).toJson(QJsonDocument::Compact);
    QHash<QByteArray, QByteArray> headers;
    headers.insert(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json"));
    headers.insert(QByteArrayLiteral("Content-Type"), QByteArrayLiteral("application/json"));
    headers.insert(QByteArrayLiteral("x-api-key"), key.toUtf8());
    Response response;
    QString why;
    if (!apiSend(QUrl(QStringLiteral("https://api.curseforge.com/v1/mods/files")), QByteArrayLiteral("POST"),
                 headers, body, kMaxApiBytes, ctx, &response, &why)) {
        if (error) *error = why;
        return false;
    }
    if (response.status == 401 || response.status == 403) {
        if (error) *error = i18n::text("packio.network.curseforge.apiKeyDenied").arg(response.status);
        return false;
    }
    if (response.status == 404) {
        if (error) *error = i18n::text("packio.network.curseforge.fileNotFound").arg(id);
        return false;
    }
    if (response.status != 200) {
        if (error) *error = httpStatusMessage(QStringLiteral("CurseForge"), response.status);
        return false;
    }
    if (response.body.size() > kMaxApiBytes) {
        if (error) *error = i18n::text("packio.network.curseforge.responseTooLarge");
        return false;
    }
    QJsonObject root;
    if (!parseJsonObject(response.body, &root, QStringLiteral("CurseForge "), error)) return false;
    const auto data = root.value(QStringLiteral("data")).toArray();
    const qint64 want = id.toLongLong();
    QJsonObject picked;
    for (const auto value : data) {
        const auto obj = value.toObject();
        if (obj.value(QStringLiteral("id")).toInteger(-1) == want) { picked = obj; break; }
    }
    if (picked.isEmpty()) {
        if (error) *error = i18n::text("packio.network.curseforge.fileNotFound").arg(id);
        return false;
    }
    Resolved r;
    if (!parseCurseFile(picked, expectedProjectId.trimmed(), id, true, &r, error)) return false;
    *out = r;
    return true;
}

struct Attempt {
    enum Kind { ModrinthApi, CurseForgeApi, DirectUrl };
    Kind kind = DirectUrl;
    QString platform, projectId, versionId;
    QUrl url;
    QString label;
    bool alternate = false;
};

QList<QUrl> directCandidates(const File &file, QStringList *rejected)
{
    QList<QUrl> out;
    for (const QString &raw : file.urls) {
        const QString text = raw.trimmed();
        if (text.isEmpty()) continue;
        const QUrl url(text);
        if (publicHttpsUrl(url)) out.append(url);
        else if (rejected) rejected->append(text);
    }
    return out;
}

// 与 moddeps.cpp 的 sourceAllowsModrinth 同一语义：Modrinth、CurseForge、FTB 与清单直链
// 都属于官方侧外部来源；BMCLAPI 不镜像模组。自动模式与「仅官方源」允许自动访问，
// 锁定「仅 BMCLAPI」时不能静默改从其他来源下载或识别。
bool sourceAllowsExternalMods(const DownloadSourcePolicy &policy)
{
    return policy.allows(DownloadSource::Official);
}

bool hasKnownHash(const File &file)
{
    return !file.sha1.trimmed().isEmpty() || !file.sha256.trimmed().isEmpty()
        || !file.sha512.trimmed().isEmpty();
}

QString lockedBmclDownloadMessage()
{
    return i18n::text("packio.network.lock.bmclapiDownloadBlocked");
}

QString lockedBmclIdentifyMessage()
{
    return i18n::text("packio.network.lock.bmclapiIdentifyBlocked");
}

bool appendApiAttempt(QList<Attempt> *out, const QString &platform, const QString &projectId,
                      const QString &versionId, bool alternate, QString *error)
{
    const QString p = platform.trimmed().toLower();
    const QString vid = versionId.trimmed();
    const QString pid = projectId.trimmed();
    if (p.isEmpty() || vid.isEmpty()) return false;
    Attempt a;
    a.projectId = pid;
    a.versionId = vid;
    a.alternate = alternate;
    if (p == QStringLiteral("modrinth")) {
        a.kind = Attempt::ModrinthApi;
        a.platform = p;
        a.label = QStringLiteral("Modrinth");
    } else if (p == QStringLiteral("curseforge")) {
        a.kind = Attempt::CurseForgeApi;
        a.platform = p;
        a.label = QStringLiteral("CurseForge");
    } else if (p == QStringLiteral("ftb")) {
        // FTB 记录里的版本号只有在是数字时才按 CurseForge 文件 ID 解析；否则按直链处理。
        static const QRegularExpression numeric(QStringLiteral("^[0-9]{1,18}$"));
        if (!numeric.match(vid).hasMatch()) return false;
        a.kind = Attempt::CurseForgeApi;
        a.platform = p;
        a.label = QStringLiteral("CurseForge");
    } else {
        if (!alternate && error) *error = i18n::text("packio.network.attempt.unsupportedPlatform").arg(platform);
        return false;
    }
    out->append(a);
    return true;
}

QList<Attempt> buildAttempts(const File &file, const QList<QUrl> &direct, QString *error)
{
    QList<Attempt> out;
    const QString platform = file.platform.trimmed().toLower();
    const bool known = platform.isEmpty() || platform == QStringLiteral("modrinth")
        || platform == QStringLiteral("curseforge") || platform == QStringLiteral("ftb")
        || platform == QStringLiteral("direct");
    if (!known) {
        if (error) *error = i18n::text("packio.network.attempt.unsupportedPlatform").arg(file.platform);
        return out;
    }
    const auto addDirect = [&out, &platform, &direct]() {
        for (const auto &u : direct) {
            Attempt a;
            a.kind = Attempt::DirectUrl;
            a.platform = platform;
            a.url = u;
            a.label = i18n::text("packio.network.attempt.manifestDirect");
            out.append(a);
        }
    };
    if (platform == QStringLiteral("ftb")) {
        addDirect();
        appendApiAttempt(&out, platform, file.projectId, file.versionId, false, nullptr);
    } else if (platform == QStringLiteral("modrinth") || platform == QStringLiteral("curseforge")) {
        if (platform == QStringLiteral("modrinth") && !direct.isEmpty() && hasKnownHash(file)) {
            // 已知哈希的 Modrinth 清单直链可直接下载并校验，不必先请求 Modrinth API；
            // API 保留在直链失败后作为回退。
            addDirect();
            appendApiAttempt(&out, platform, file.projectId, file.versionId, false, nullptr);
        } else {
            appendApiAttempt(&out, platform, file.projectId, file.versionId, false, error);
            addDirect();
        }
    } else {
        addDirect();
    }
    const QString altPlatform = file.alternatePlatform.trimmed().toLower();
    if (!altPlatform.isEmpty())
        appendApiAttempt(&out, altPlatform, file.alternateProjectId, file.alternateVersionId, true, nullptr);
    if (out.isEmpty() && error) {
        if (!file.urls.isEmpty() && direct.isEmpty())
            *error = i18n::text("packio.network.attempt.unsafeManifestUrl");
        else if (platform == QStringLiteral("modrinth"))
            *error = i18n::text("packio.network.attempt.missingModrinthVersionId");
        else if (platform == QStringLiteral("curseforge"))
            *error = i18n::text("packio.network.attempt.missingCurseForgeFileId");
        else if (platform == QStringLiteral("ftb"))
            *error = i18n::text("packio.network.attempt.missingFtbSource");
        else
            *error = i18n::text("packio.network.attempt.missingSource");
    }
    return out;
}

QString jarName(const QString &untrusted)
{
    QString name = safeFileName(untrusted);
    if (name.isEmpty()) return {};
    if (name.endsWith(QStringLiteral(".jar"), Qt::CaseInsensitive)) return name;
    const int dot = name.lastIndexOf(QChar(46));
    if (dot > 0) name = name.left(dot) + QStringLiteral(".jar");
    else name += QStringLiteral(".jar");
    return name;
}

QString modFileName(const QString &resolvedName, const QString &localPath, const QString &title,
                    const QString &projectId, const QString &versionId)
{
    QStringList candidates;
    if (!resolvedName.trimmed().isEmpty()) candidates << resolvedName;
    if (!localPath.trimmed().isEmpty()) candidates << QFileInfo(localPath).fileName();
    if (!title.trimmed().isEmpty()) candidates << title;
    if (!projectId.trimmed().isEmpty()) {
        const QString suffix = versionId.trimmed().isEmpty() ? QString() : QStringLiteral("-") + versionId.trimmed();
        candidates << projectId.trimmed() + suffix;
    }
    if (!versionId.trimmed().isEmpty()) candidates << versionId;
    for (const auto &candidate : candidates) {
        const QString name = jarName(candidate);
        if (!name.isEmpty() && name != QStringLiteral(".jar")) return name;
    }
    return QStringLiteral("mod.jar");
}

bool validTargetPath(const QString &path, QString *error)
{
    if (!safeRelativePath(path)) {
        if (error) *error = i18n::text("packio.network.target.unsafePath").arg(path);
        return false;
    }
    const QString first = path.section(QChar(47), 0, 0).toLower();
    static const QSet<QString> blocked = {QStringLiteral("libraries"), QStringLiteral("versions"),
        QStringLiteral("assets"), QStringLiteral(".launcher"),
        QStringLiteral("launcher_accounts.json"), QStringLiteral("accounts.json")};
    if (blocked.contains(first)) {
        if (error) *error = i18n::text("packio.network.target.reservedDirectory").arg(path);
        return false;
    }
    return true;
}

bool prepareParent(const QString &root, const QString &relative, QString *error)
{
    const QString parent = QFileInfo(relative).path();
    if (parent.isEmpty() || parent == QStringLiteral(".")) return true;
    const auto parts = parent.split(QChar(47));
    QString current = root;
    for (const auto &part : parts) {
        if (part.isEmpty()) continue;
        current += QStringLiteral("/") + part;
        const QFileInfo info(current);
        if (info.isSymLink()) {
            if (error) *error = i18n::text("packio.network.target.symlinkRejected").arg(relative);
            return false;
        }
        if (info.exists() && !info.isDir()) {
            if (error) *error = i18n::text("packio.network.target.conflict").arg(relative);
            return false;
        }
        if (!info.exists() && !QDir().mkdir(current)) {
            if (error) *error = i18n::text("packio.network.target.createDirectoryFailed").arg(relative);
            return false;
        }
    }
    return true;
}

void applyResult(File *file, const QString &relative, const Identity &identity, const Resolved *resolved, bool fromAlternate)
{
    file->path = relative;
    if (file->size < 0) file->size = identity.hashes.size;
    if (file->sha1.trimmed().isEmpty()) file->sha1 = identity.hashes.sha1;
    if (file->sha512.trimmed().isEmpty()) file->sha512 = identity.hashes.sha512;
    if (file->sha256.trimmed().isEmpty()) file->sha256 = identity.hashes.sha256;
    if (!resolved) return;
    if (resolved->platform == QStringLiteral("modrinth") || resolved->platform == QStringLiteral("curseforge")) {
        if (file->platform.trimmed().isEmpty()) file->platform = resolved->platform;
    } else if (file->platform.trimmed().isEmpty() && resolved->url.isValid()) {
        file->platform = QStringLiteral("direct");
    }
    if (!fromAlternate) {
        if (file->projectId.trimmed().isEmpty() && !resolved->projectId.isEmpty()) file->projectId = resolved->projectId;
        if (file->versionId.trimmed().isEmpty() && !resolved->versionId.isEmpty()) file->versionId = resolved->versionId;
    }
    if (file->title.trimmed().isEmpty() && !resolved->title.isEmpty()) file->title = resolved->title;
}

bool materializeLocal(File *file, const QString &root, QString targetRel, const QString &replacement,
                      const Expected &expected, const Context &ctx, QString *error)
{
    const QFileInfo source(replacement);
    if (!source.exists() || !source.isFile() || source.isSymLink()) {
        if (error) *error = i18n::text("packio.network.manual.readFailed");
        return false;
    }
    if (source.size() <= 0) {
        if (error) *error = i18n::text("packio.network.manual.emptyFile");
        return false;
    }
    if (source.size() > kMaxItemBytes) {
        if (error) *error = i18n::text("packio.network.manual.sizeExceedsLimit");
        return false;
    }
    if (targetRel.isEmpty()) {
        targetRel = QStringLiteral("mods/") + modFileName({}, replacement, file->title, file->projectId, file->versionId);
        if (!validTargetPath(targetRel, error)) return false;
    }
    const QString target = root + QStringLiteral("/") + targetRel;
    if (QFileInfo::exists(target) || QFileInfo(target).isSymLink()) {
        if (error) *error = i18n::text("packio.network.target.existsRejected").arg(targetRel);
        return false;
    }
    if (ctx.cancelled()) { if (error) *error = i18n::text("packio.network.cancelled"); return false; }
    TempCleanup cleanup(uniquePartPathIn(root));
    if (!QFile::copy(replacement, cleanup.path)) {
        if (error) *error = i18n::text("packio.network.manual.copyFailed");
        return false;
    }
    Identity identity;
    QString why;
    if (!readIdentity(cleanup.path, &identity, &why)) { if (error) *error = why; return false; }
    if (!verifyExpected(identity, expected, &why)) { if (error) *error = why; return false; }
    if (ctx.cancelled()) { if (error) *error = i18n::text("packio.network.cancelled"); return false; }
    if (!prepareParent(root, targetRel, error)) return false;
    if (QFileInfo::exists(target) || QFileInfo(target).isSymLink()) {
        if (error) *error = i18n::text("packio.network.target.existsRejected").arg(targetRel);
        return false;
    }
    if (!QFile::rename(cleanup.path, target)) {
        if (error) *error = i18n::text("packio.network.target.writeFailed").arg(targetRel);
        return false;
    }
    cleanup.dismiss();
    applyResult(file, targetRel, identity, nullptr, false);
    if (ctx.progress) ctx.progress(i18n::text("packio.network.manual.ready").arg(targetRel), identity.hashes.size, identity.hashes.size);
    return true;
}

bool materializeRemote(File *file, const QString &root, QString targetRel, const Expected &declared,
                       const Context &ctx, QString *error)
{
    if (!sourceAllowsExternalMods(ctx.policy)) {
        // 锁定「仅 BMCLAPI」时与 moddeps.cpp 一致，不自动访问任何外部平台或清单直链；
        // 手动本地补件由 materializeLocal 处理，用户指定的整包直链由 fetchPack 处理。
        if (error) *error = lockedBmclDownloadMessage();
        return false;
    }
    QStringList rejected;
    const auto direct = directCandidates(*file, &rejected);
    const auto attempts = buildAttempts(*file, direct, error);
    if (attempts.isEmpty()) return false;
    QStringList notes;
    bool lockedBlocked = false;
    for (const auto &attempt : attempts) {
        if (ctx.cancelled()) { if (error) *error = i18n::text("packio.network.cancelled"); return false; }
        if (attempt.alternate && !ctx.policy.allowsSourceSwitch()) {
            lockedBlocked = true;
            notes << i18n::text("packio.network.materialize.alternateBlockedByLock").arg(attempt.label);
            continue;
        }
        Resolved resolved;
        QString why;
        bool ok = false;
        if (attempt.kind == Attempt::ModrinthApi) {
            ok = resolveModrinth(attempt.versionId, attempt.projectId, *file, ctx, &resolved, &why);
        } else if (attempt.kind == Attempt::CurseForgeApi) {
            ok = resolveCurseForge(attempt.versionId, attempt.projectId, ctx, &resolved, &why);
        } else {
            ok = true;
            resolved.platform = attempt.platform;
            resolved.projectId = file->projectId.trimmed();
            resolved.versionId = file->versionId.trimmed();
            resolved.url = attempt.url;
            resolved.fileName = attempt.url.fileName();
            resolved.title = file->title.trimmed();
        }
        if (ctx.cancelled()) { if (error) *error = i18n::text("packio.network.cancelled"); return false; }
        if (!ok) { notes << why; continue; }
        Expected expected = declared;
        if (!mergeExpected(&expected, resolved.hashes, &why)) { notes << why; continue; }
        QString targetRelFinal = targetRel;
        if (targetRelFinal.isEmpty()) {
            targetRelFinal = QStringLiteral("mods/") + modFileName(resolved.fileName, {}, file->title,
                resolved.projectId.isEmpty() ? file->projectId : resolved.projectId,
                resolved.versionId.isEmpty() ? file->versionId : resolved.versionId);
            if (!validTargetPath(targetRelFinal, &why)) { notes << why; continue; }
        }
        const QString target = root + QStringLiteral("/") + targetRelFinal;
        if (QFileInfo::exists(target) || QFileInfo(target).isSymLink()) {
            if (error) *error = i18n::text("packio.network.target.existsRejected").arg(targetRelFinal);
            return false;
        }
        TempCleanup cleanup(uniquePartPathIn(root));
        const qint64 cap = expected.size >= 0 ? qMax<qint64>(expected.size, 1) : kMaxItemBytes;
        const QString label = resolved.fileName.isEmpty() ? targetRelFinal : resolved.fileName;
        const ByteProgress byteProgress = [&ctx, label](qint64 received, qint64 total) {
            if (!ctx.progress) return;
            ctx.progress(i18n::text("packio.network.download.progress").arg(label), total > 0 ? qMin(received, total) : received, total);
        };
        qint64 written = 0;
        if (!activeTransport()->download(resolved.url, cleanup.path, cap, ctx.cancel, byteProgress, &written, &why)) {
            if (ctx.cancelled()) { if (error) *error = i18n::text("packio.network.cancelled"); return false; }
            notes << why;
            continue;
        }
        if (ctx.cancelled()) { if (error) *error = i18n::text("packio.network.cancelled"); return false; }
        Identity identity;
        if (!readIdentity(cleanup.path, &identity, &why)) { notes << why; continue; }
        if (identity.hashes.size != written) { notes << i18n::text("packio.network.materialize.partialWriteDiscarded"); continue; }
        if (identity.hashes.size <= 0) { notes << i18n::text("packio.network.materialize.emptyFileDiscarded"); continue; }
        if (!verifyExpected(identity, expected, &why)) { notes << why; continue; }
        if (!prepareParent(root, targetRelFinal, &why)) { if (error) *error = why; return false; }
        if (QFileInfo::exists(target) || QFileInfo(target).isSymLink()) {
            if (error) *error = i18n::text("packio.network.target.existsRejected").arg(targetRelFinal);
            return false;
        }
        if (!QFile::rename(cleanup.path, target)) {
            if (error) *error = i18n::text("packio.network.target.writeFailed").arg(targetRelFinal);
            return false;
        }
        cleanup.dismiss();
        applyResult(file, targetRelFinal, identity, &resolved, attempt.alternate);
        if (ctx.progress) ctx.progress(i18n::text("packio.network.materialize.ready").arg(targetRelFinal), identity.hashes.size, identity.hashes.size);
        return true;
    }
    if (lockedBlocked) notes << i18n::text("packio.network.materialize.lockHint");
    if (error) *error = notes.isEmpty() ? i18n::text("packio.network.materialize.failed") : notes.join(i18n::text("packio.network.list.separator"));
    return false;
}

} // namespace
} // namespace net
} // namespace packs

namespace packs {

bool fetchPack(const QUrl &url, const QString &output, const Context &ctx, QString *error)
{
    using namespace net;
    // 用户自己指定的整包 HTTPS 直链不参与下载源锁定：即使锁定「仅 BMCLAPI」也允许导入。
    if (!publicHttpsUrl(url)) {
        if (error) *error = i18n::text("packio.network.pack.unsafeUrl");
        return false;
    }
    if (output.trimmed().isEmpty()) { if (error) *error = i18n::text("packio.network.pack.missingOutput"); return false; }
    if (ctx.cancelled()) { if (error) *error = i18n::text("packio.network.cancelled"); return false; }
    const QFileInfo outputInfo(output);
    if (outputInfo.exists() || outputInfo.isSymLink()) { if (error) *error = i18n::text("packio.network.pack.targetExists"); return false; }
    const QString parent = outputInfo.absolutePath();
    if (parent.isEmpty() || !QDir().mkpath(parent)) { if (error) *error = i18n::text("packio.network.pack.createOutputDirectoryFailed"); return false; }
    if (QFileInfo(parent).isSymLink()) { if (error) *error = i18n::text("packio.network.pack.outputDirectoryUnavailable"); return false; }
    const QString outAbs = outputInfo.absoluteFilePath();
    if (QFileInfo::exists(outAbs) || QFileInfo(outAbs).isSymLink()) { if (error) *error = i18n::text("packio.network.pack.targetExists"); return false; }
    TempCleanup cleanup(uniquePartPath(outAbs));
    const ByteProgress byteProgress = [&ctx](qint64 received, qint64 total) {
        if (!ctx.progress) return;
        ctx.progress(i18n::text("packio.network.pack.downloading"), total > 0 ? qMin(received, total) : received, total);
    };
    qint64 written = 0;
    QString why;
    if (!activeTransport()->download(url, cleanup.path, kMaxPackBytes, ctx.cancel, byteProgress, &written, &why)) {
        if (ctx.cancelled()) { if (error) *error = i18n::text("packio.network.cancelled"); return false; }
        if (error) *error = why.isEmpty() ? i18n::text("packio.network.pack.downloadFailed") : why;
        return false;
    }
    if (ctx.cancelled()) { if (error) *error = i18n::text("packio.network.cancelled"); return false; }
    const QFileInfo partInfo(cleanup.path);
    if (!partInfo.exists() || !partInfo.isFile() || partInfo.size() <= 0) {
        if (error) *error = i18n::text("packio.network.pack.emptyOrUnreadable");
        return false;
    }
    if (partInfo.size() > kMaxPackBytes) { if (error) *error = i18n::text("packio.network.pack.sizeExceedsLimit"); return false; }
    if (QFileInfo::exists(outAbs) || QFileInfo(outAbs).isSymLink()) { if (error) *error = i18n::text("packio.network.pack.targetExists"); return false; }
    if (!QFile::rename(cleanup.path, outAbs)) { if (error) *error = i18n::text("packio.network.pack.writeFailed"); return false; }
    cleanup.dismiss();
    if (ctx.progress) ctx.progress(i18n::text("packio.network.pack.downloaded"), written, written);
    return true;
}

bool materialize(File *file, const QString &localReplacement, const QString &emptyRoot, const Context &ctx, QString *error)
{
    using namespace net;
    if (!file) { if (error) *error = i18n::text("packio.network.materialize.missingFileInfo"); return false; }
    if (emptyRoot.trimmed().isEmpty()) { if (error) *error = i18n::text("packio.network.materialize.missingStagingDirectory"); return false; }
    const QFileInfo rootInfo(emptyRoot);
    if (!rootInfo.exists() || !rootInfo.isDir() || rootInfo.isSymLink()) { if (error) *error = i18n::text("packio.network.materialize.stagingDirectoryUnavailable"); return false; }
    const QString root = rootInfo.absoluteFilePath();
    if (ctx.cancelled()) { if (error) *error = i18n::text("packio.network.cancelled"); return false; }
    QString targetRel;
    const QString givenPath = file->path;
    if (!givenPath.isEmpty()) {
        if (givenPath != givenPath.trimmed()) { if (error) *error = i18n::text("packio.network.target.leadingTrailingWhitespaceRejected"); return false; }
        if (!validTargetPath(givenPath, error)) return false;
        targetRel = givenPath;
    }
    Expected declared;
    if (!declaredExpected(*file, &declared, error)) return false;
    const QString replacement = localReplacement.trimmed();
    if (!replacement.isEmpty()) {
        return materializeLocal(file, root, targetRel, replacement, declared, ctx, error);
    }
    return materializeRemote(file, root, targetRel, declared, ctx, error);
}

bool identify(const QString &localFile, File *file, const Context &ctx, QString *error)
{
    using namespace net;
    if (!file) { if (error) *error = i18n::text("packio.network.identify.missingFileInfo"); return false; }
    if (localFile.trimmed().isEmpty()) { if (error) *error = i18n::text("packio.network.identify.localFileMissing"); return false; }
    const QFileInfo info(localFile);
    if (!info.exists() || !info.isFile() || info.isSymLink()) { if (error) *error = i18n::text("packio.network.identify.localFileMissing"); return false; }
    if (ctx.cancelled()) { if (error) *error = i18n::text("packio.network.cancelled"); return false; }
    if (info.size() <= 0) { if (error) *error = i18n::text("packio.network.identify.localFileEmpty"); return false; }
    if (info.size() > kMaxItemBytes) { if (error) *error = i18n::text("packio.network.identify.localFileTooLarge"); return false; }
    Identity local;
    QString why;
    if (!readIdentity(localFile, &local, &why)) { if (error) *error = why; return false; }
    if (ctx.cancelled()) { if (error) *error = i18n::text("packio.network.cancelled"); return false; }
    if (!sourceAllowsExternalMods(ctx.policy)) {
        // 锁定「仅 BMCLAPI」时不访问 Modrinth/CurseForge API，仅提示手填来源 ID 或随包保存。
        if (error) *error = lockedBmclIdentifyMessage();
        return false;
    }

    // —— Modrinth：按 SHA-1 查版本（公开接口，无需密钥） ——
    bool modrinthOk = false;
    Resolved modrinth;
    QString modrinthError;
    {
        const QUrl url(QStringLiteral("https://api.modrinth.com/v2/version_file/") + local.hashes.sha1 + QStringLiteral("?algorithm=sha1"));
        QHash<QByteArray, QByteArray> headers;
        headers.insert(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json"));
        Response response;
        QString netWhy;
        if (!apiSend(url, QByteArrayLiteral("GET"), headers, {}, kMaxApiBytes, ctx, &response, &netWhy)) {
            modrinthError = netWhy;
        } else if (response.status == 200) {
            if (response.body.size() > kMaxApiBytes) modrinthError = i18n::text("packio.network.modrinth.responseTooLarge");
            else if (parseModrinthVersion(response.body, local.hashes.sha1, {}, &modrinth, &modrinthError)) {
                if (!modrinth.hashes.sha1.isEmpty() && modrinth.hashes.sha1.compare(local.hashes.sha1, Qt::CaseInsensitive) != 0)
                    modrinthError = i18n::text("packio.network.identify.modrinthHashMismatch");
                else modrinthOk = true;
            }
        } else if (response.status == 404) {
            // 未找到，保持 modrinthError 为空。
        } else {
            modrinthError = httpStatusMessage(QStringLiteral("Modrinth"), response.status);
        }
    }
    if (ctx.cancelled()) { if (error) *error = i18n::text("packio.network.cancelled"); return false; }

    // —— CurseForge：按 Murmur2 指纹查（仅有有效 Key 时才查询） ——
    bool curseOk = false;
    Resolved curse;
    QString curseError;
    bool curseSkipped = false;
    const QString key = ctx.curseKey.trimmed();
    if (key.isEmpty()) {
        curseSkipped = true;
    } else if (!validApiKey(key)) {
        curseError = i18n::text("packio.network.identify.curseforgeApiKeyInvalid");
    } else {
        QJsonObject entry;
        entry.insert(QStringLiteral("fingerprint"), static_cast<double>(local.fingerprint));
        entry.insert(QStringLiteral("size"), static_cast<double>(local.hashes.size));
        QJsonArray fingerprints;
        fingerprints.append(entry);
        QJsonObject bodyObject;
        bodyObject.insert(QStringLiteral("fingerprints"), fingerprints);
        const QByteArray body = QJsonDocument(bodyObject).toJson(QJsonDocument::Compact);
        QHash<QByteArray, QByteArray> headers;
        headers.insert(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json"));
        headers.insert(QByteArrayLiteral("Content-Type"), QByteArrayLiteral("application/json"));
        headers.insert(QByteArrayLiteral("x-api-key"), key.toUtf8());
        Response response;
        QString netWhy;
        if (!apiSend(QUrl(QStringLiteral("https://api.curseforge.com/v1/fingerprints")), QByteArrayLiteral("POST"),
                     headers, body, kMaxApiBytes, ctx, &response, &netWhy)) {
            curseError = netWhy;
        } else if (response.status == 200) {
            if (response.body.size() > kMaxApiBytes) curseError = i18n::text("packio.network.curseforge.responseTooLarge");
            else if (parseCurseFingerprint(response.body, &curse, &curseError)) curseOk = true;
        } else if (response.status == 401 || response.status == 403) {
            curseError = i18n::text("packio.network.identify.curseforgeApiKeyDenied");
        } else if (response.status == 404) {
            // 未找到，保持 curseError 为空。
        } else {
            curseError = httpStatusMessage(QStringLiteral("CurseForge"), response.status);
        }
    }
    if (ctx.cancelled()) { if (error) *error = i18n::text("packio.network.cancelled"); return false; }

    if (!modrinthOk && !curseOk) {
        QStringList parts;
        parts << (!modrinthError.isEmpty() ? i18n::text("packio.network.identify.modrinthQueryFailed").arg(modrinthError)
                                          : i18n::text("packio.network.identify.modrinthNotFound"));
        if (curseSkipped) parts << i18n::text("packio.network.identify.curseforgeApiKeyMissing");
        else parts << (!curseError.isEmpty() ? i18n::text("packio.network.identify.curseforgeQueryFailed").arg(curseError)
                                             : i18n::text("packio.network.identify.curseforgeNotFound"));
        if (error) *error = i18n::text("packio.network.identify.unrecognized").arg(parts.join(i18n::text("packio.network.list.separator")));
        return false;
    }

    // 两个来源都命中时记录双来源；默认以 Modrinth 为主、CurseForge 为备用，
    // 已有记录标记为 curseforge 时优先保留 CurseForge。
    const QString oldPlatform = file->platform.trimmed().toLower();
    const QString oldProject = file->projectId.trimmed();
    const QString oldVersion = file->versionId.trimmed();
    const bool cfPrimary = curseOk && (!modrinthOk || oldPlatform == QStringLiteral("curseforge"));
    const Resolved &primary = cfPrimary ? curse : modrinth;
    const Resolved *other = nullptr;
    if (cfPrimary && modrinthOk) other = &modrinth;
    else if (!cfPrimary && curseOk) other = &curse;

    QString altPlatform = file->alternatePlatform.trimmed().toLower();
    QString altProject = file->alternateProjectId.trimmed();
    QString altVersion = file->alternateVersionId.trimmed();
    if (other) {
        altPlatform = other->platform;
        altProject = other->projectId;
        altVersion = other->versionId;
    } else {
        if (altPlatform == primary.platform) { altPlatform.clear(); altProject.clear(); altVersion.clear(); }
        if ((oldPlatform == QStringLiteral("modrinth") || oldPlatform == QStringLiteral("curseforge"))
            && oldPlatform != primary.platform && !oldVersion.isEmpty()) {
            altPlatform = oldPlatform;
            altProject = oldProject;
            altVersion = oldVersion;
        }
    }
    if (altPlatform == primary.platform || altPlatform.isEmpty() || altVersion.isEmpty()) {
        altPlatform.clear(); altProject.clear(); altVersion.clear();
    }
    file->platform = primary.platform;
    file->projectId = primary.projectId;
    file->versionId = primary.versionId;
    if (file->title.trimmed().isEmpty() && !primary.title.isEmpty()) file->title = primary.title;
    if (primary.url.isValid() && publicHttpsUrl(primary.url)) file->urls = QStringList{primary.url.toString()};
    file->sha1 = local.hashes.sha1;
    file->sha512 = local.hashes.sha512;
    file->sha256 = local.hashes.sha256;
    file->size = local.hashes.size;
    file->alternatePlatform = altPlatform;
    file->alternateProjectId = altPlatform.isEmpty() ? QString() : altProject;
    file->alternateVersionId = altVersion;
    return true;
}

} // namespace packs

