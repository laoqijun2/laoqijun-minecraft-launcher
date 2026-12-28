// 整合包网络层离线测试：fetchPack / materialize / identify 以及 URL、路径、请求头、指纹纯函数。
// 全部通过注入的 FakeTransport 完成，不发出真实网络请求，不访问真实游戏数据。

#include "packnetwork.h"
#include "download.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QUrl>
#include <QUrlQuery>
#include <QtTest>
#include <functional>
#include <memory>

using namespace packs;
using namespace packs::net;

namespace {

QString sha1Hex(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

QString sha256Hex(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QString sha512Hex(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha512).toHex());
}

void putFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.flush())
        qFatal("fixture file could not be written");
    file.close();
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// 列出 root 下所有文件（含隐藏文件），返回相对路径并排序。
QStringList filesUnder(const QString &root)
{
    QStringList out;
    const QString base = QDir(root).absolutePath();
    QDirIterator it(root, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        out << path.mid(base.size() + 1);
    }
    out.sort();
    return out;
}

Context defaultContext()
{
    Context ctx;
    ctx.cancel = std::make_shared<DownloadCancel>();
    return ctx;
}

// 不链接 download.cpp：直接按锁定语义构造策略（与 DownloadSourcePolicy::locked 一致）。
DownloadSourcePolicy officialOnlyPolicy()
{
    DownloadSourcePolicy policy;
    policy.mode = DownloadSourceMode::OfficialOnly;
    policy.preferred = DownloadSource::Official;
    return policy;
}

DownloadSourcePolicy bmclApiOnlyPolicy()
{
    DownloadSourcePolicy policy;
    policy.mode = DownloadSourceMode::BmclApiOnly;
    policy.preferred = DownloadSource::BmclApi;
    return policy;
}

QJsonObject modrinthFile(const QByteArray &bytes, const QString &fileName, const QString &url, bool primary)
{
    QJsonObject hashes;
    hashes.insert(QStringLiteral("sha1"), sha1Hex(bytes));
    hashes.insert(QStringLiteral("sha512"), sha512Hex(bytes));
    QJsonObject file;
    file.insert(QStringLiteral("url"), url);
    file.insert(QStringLiteral("filename"), fileName);
    file.insert(QStringLiteral("primary"), primary);
    file.insert(QStringLiteral("size"), static_cast<double>(bytes.size()));
    file.insert(QStringLiteral("hashes"), hashes);
    return file;
}

QByteArray modrinthVersionJson(const QString &projectId, const QString &versionId, const QString &name, const QJsonArray &files)
{
    QJsonObject root;
    root.insert(QStringLiteral("id"), versionId);
    root.insert(QStringLiteral("project_id"), projectId);
    root.insert(QStringLiteral("name"), name);
    root.insert(QStringLiteral("version_number"), QStringLiteral("1.0.0"));
    root.insert(QStringLiteral("files"), files);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

QJsonObject curseFileObject(const QString &fileName, qint64 fileId, qint64 modId, const QByteArray &bytes, const QString &downloadUrl)
{
    QJsonObject file;
    file.insert(QStringLiteral("id"), static_cast<double>(fileId));
    file.insert(QStringLiteral("modId"), static_cast<double>(modId));
    file.insert(QStringLiteral("displayName"), fileName + QStringLiteral(" 显示名"));
    file.insert(QStringLiteral("fileName"), fileName);
    QJsonArray hashes;
    if (!bytes.isEmpty()) {
        QJsonObject h;
        h.insert(QStringLiteral("value"), sha1Hex(bytes));
        h.insert(QStringLiteral("algo"), 1);
        hashes.append(h);
    }
    file.insert(QStringLiteral("hashes"), hashes);
    file.insert(QStringLiteral("fileLength"), static_cast<double>(bytes.size()));
    if (downloadUrl.isEmpty()) file.insert(QStringLiteral("downloadUrl"), QJsonValue::Null);
    else file.insert(QStringLiteral("downloadUrl"), downloadUrl);
    return file;
}

QByteArray curseFilesJson(const QJsonArray &files)
{
    QJsonObject root;
    root.insert(QStringLiteral("data"), files);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

QByteArray curseFingerprintJson(const QJsonObject &file)
{
    QJsonObject match;
    match.insert(QStringLiteral("id"), file.value(QStringLiteral("id")));
    match.insert(QStringLiteral("file"), file);
    QJsonArray matches;
    matches.append(match);
    QJsonObject data;
    data.insert(QStringLiteral("exactMatches"), matches);
    QJsonObject root;
    root.insert(QStringLiteral("data"), data);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

QByteArray emptyFingerprintJson()
{
    QJsonObject data;
    data.insert(QStringLiteral("exactMatches"), QJsonArray());
    QJsonObject root;
    root.insert(QStringLiteral("data"), data);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

struct Sent {
    QByteArray method;
    QUrl url;
    QHash<QByteArray, QByteArray> headers;
    QByteArray body;
};

class FakeTransport final : public Transport {
public:
    QList<Sent> sent;
    QList<QUrl> downloadUrls;
    QList<qint64> downloadCaps;
    QByteArray downloadBytes;
    std::function<bool(const Request &, Response *, QString *)> onSend;
    std::function<bool(const QUrl &, const QString &, qint64, const DownloadCancelPtr &, const ByteProgress &, qint64 *, QString *)> onDownload;

    void reset()
    {
        sent.clear();
        downloadUrls.clear();
        downloadCaps.clear();
        downloadBytes.clear();
        onSend = nullptr;
        onDownload = nullptr;
    }

    // 默认下载行为：按字节写出并按上限与进度上报。
    void serveDownload(const QByteArray &bytes)
    {
        downloadBytes = bytes;
        onDownload = [this](const QUrl &, const QString &partPath, qint64 maxBytes, const DownloadCancelPtr &, const ByteProgress &progress, qint64 *written, QString *error) {
            if (maxBytes > 0 && downloadBytes.size() > maxBytes) {
                if (error) *error = QStringLiteral("文件超过大小上限");
                return false;
            }
            putFile(partPath, downloadBytes);
            if (written) *written = downloadBytes.size();
            if (progress) progress(downloadBytes.size(), downloadBytes.size());
            return true;
        };
    }

    bool send(const Request &request, const DownloadCancelPtr &, Response *response, QString *error) override
    {
        sent.append(Sent{request.method, request.url, request.headers, request.body});
        if (!onSend) {
            if (error) *error = QStringLiteral("测试未设置 send 响应：") + request.url.toString();
            return false;
        }
        return onSend(request, response, error);
    }

    bool download(const QUrl &url, const QString &partPath, qint64 maxBytes, const DownloadCancelPtr &cancel,
                  const ByteProgress &progress, qint64 *written, QString *error) override
    {
        downloadUrls.append(url);
        downloadCaps.append(maxBytes);
        if (!onDownload) {
            if (error) *error = QStringLiteral("测试未设置 download 响应：") + url.toString();
            return false;
        }
        return onDownload(url, partPath, maxBytes, cancel, progress, written, error);
    }
};

} // namespace

class PackNetworkTest : public QObject {
    Q_OBJECT
private:
    FakeTransport fake;
private slots:
    void initTestCase();
    void init();
    void cleanup();

    // —— 纯函数 ——
    void urlPolicy();
    void redirectPolicy();
    void curseHostAndHeaders();
    void relativePathPolicy();
    void fileNameSanitizing();
    void fingerprintVectors();
    void fingerprintFileStreaming();

    // —— fetchPack ——
    void fetchPackSuccess();
    void fetchPackRejectsBadUrls();
    void fetchPackRefusesExistingOutput();
    void fetchPackFailureLeavesNoResidue();
    void fetchPackCancel();
    void fetchPackEmptyDownloadRejected();
    void fetchPackAllowedWhenLockedToBmclApi();

    // —— materialize：Modrinth ——
    void materializeModrinthByVersionId();
    void materializeModrinthPicksFileByDeclaredSha1();
    void materializeModrinthDeclaredSha1Conflict();
    void materializeHashMismatchRejected();
    void materializeSizeMismatchRejected();
    void materializeEmptyDownloadRejected();
    void materializeApiSizeConflict();
    void materializeInvalidIdsRejected();
    void materializeUnsafePathsRejected();
    void materializePathConflictNotOverwritten();
    void materializeDirectUrlFallbackForRecordedApi();
    void materializeModrinthDirectLinkWithKnownHashSkipsApi();
    void materializeModrinthProjectIdMismatchRejected();
    void materializeModrinthProjectIdMismatchFallsBackToAlternate();
    void materializeModrinthAlternateProjectIdMismatchRejected();
    void materializePathGivenPreserved();
    void materializeInvalidRoot();
    void materializeRejectsSymlinkParent();
    void materializeRejectsSymlinkTarget();

    // —— materialize：CurseForge ——
    void materializeCurseForgeWithoutKey();
    void materializeCurseForgeWithKey();
    void materializeCurseForgeNoDownloadUrl();
    void materializeCurseForgeInvalidKeyNotSent();
    void materializeCurseForgeApiErrors();
    void materializeLocalReplacementWithoutKey();

    // —— materialize：直链 / FTB / 本地替换 ——
    void materializeDirectUrl();
    void materializeDirectNameFallbacks();
    void materializeDirectUnsafeUrlsRejected();
    void materializeDirectMixedUrlsUsesSafeOnly();
    void materializeFTB();
    void materializeMissingSourceErrors();
    void materializeLocalReplacement();
    void materializeLocalReplacementMismatch();
    void materializeLocalReplacementWithoutKnownHashes();

    // —— materialize：备用来源、下载锁定与取消 ——
    void materializeAlternateSourceInAutoMode();
    void materializeAlternateSourceBlockedWhenLocked();
    void materializeAlternateNotUsedWhenPrimarySucceeds();
    void materializeBmclLockBlocksAutomaticDownloads();
    void materializeBmclLockAllowsLocalReplacement();
    void materializeOfficialLockAllowsPrimaryAndDirect();
    void materializeCancel();

    // —— identify ——
    void identifyModrinthOnly();
    void identifyDualSourceModrinthPrimary();
    void identifyDualSourceCursePrimary();
    void identifyCurseOnly();
    void identifyNotFound();
    void identifyWithoutKeyNotFound();
    void identifyNetworkFailure();
    void identifyInvalidLocalFile();
    void identifyModrinthHashMismatch();
    void identifyBlockedWhenLockedToBmclApi();
    void identifyAllowedWhenLockedToOfficial();
};

void PackNetworkTest::initTestCase() {}

void PackNetworkTest::init()
{
    fake.reset();
    setTransportForTests(&fake);
}

void PackNetworkTest::cleanup()
{
    setTransportForTests(nullptr);
}

// ---------------------------------------------------------------- 纯函数

void PackNetworkTest::urlPolicy()
{
    const QStringList good = {
        QStringLiteral("https://cdn.modrinth.com/data/abc/versions/x.jar"),
        QStringLiteral("https://api.modrinth.com/v2/version/x"),
        QStringLiteral("https://api.curseforge.com/v1/mods/files"),
        QStringLiteral("https://edge.forgecdn.net/files/123/456/mod.jar"),
        QStringLiteral("https://mediafilez.forgecdn.net/files/1/2/a.jar"),
        QStringLiteral("https://cdn.example.org/packs/demo.7z"),
        QStringLiteral("https://cdn.example.org:8443/packs/demo.7z"),
        QStringLiteral("https://172.32.0.1/x.jar"),
        QStringLiteral("https://192.169.0.1/x.jar"),
        QStringLiteral("https://8.8.8.8/x.jar"),
    };
    for (const auto &raw : good) QVERIFY2(publicHttpsUrl(QUrl(raw)), qPrintable(raw));

    QStringList bad = {
        QStringLiteral("http://cdn.example.org/packs/demo.7z"),
        QStringLiteral("ftp://cdn.example.org/x.jar"),
        QStringLiteral("file:///tmp/x.jar"),
        QStringLiteral("https://localhost/x.jar"),
        QStringLiteral("https://localhost./x.jar"),
        QStringLiteral("https://sub.localhost/x.jar"),
        QStringLiteral("https://127.0.0.1/x.jar"),
        QStringLiteral("https://127.1.2.3:8443/x.jar"),
        QStringLiteral("https://10.0.0.8/x.jar"),
        QStringLiteral("https://172.16.5.4/x.jar"),
        QStringLiteral("https://172.31.255.1/x.jar"),
        QStringLiteral("https://192.168.1.10/x.jar"),
        QStringLiteral("https://169.254.1.1/x.jar"),
        QStringLiteral("https://100.64.0.1/x.jar"),
        QStringLiteral("https://0.0.0.0/x.jar"),
        QStringLiteral("https://224.0.0.1/x.jar"),
        QStringLiteral("https://[::1]/x.jar"),
        QStringLiteral("https://[fc00::1]/x.jar"),
        QStringLiteral("https://[fd12:3456::1]/x.jar"),
        QStringLiteral("https://[fe80::1]/x.jar"),
        QStringLiteral("https://[::ffff:127.0.0.1]/x.jar"),
        QStringLiteral("https://nas/packs/x.7z"),
        QStringLiteral("https://router.local/x.7z"),
        QStringLiteral("https://service.internal/x.7z"),
        QStringLiteral("https://printer.lan/x.7z"),
        QStringLiteral("https://user:pass@cdn.example.org/x.7z"),
        QStringLiteral("https://cdn.example.org/x.7z?token=abc"),
        QStringLiteral("https://cdn.example.org/x.7z?access_token=abc"),
        QStringLiteral("https://cdn.example.org/x.7z?api_key=abc"),
        QStringLiteral("https:///nohost"),
    };
    for (const auto &raw : bad) QVERIFY2(!publicHttpsUrl(QUrl(raw)), qPrintable(raw));
    QVERIFY(!publicHttpsUrl(QUrl()));
}

void PackNetworkTest::redirectPolicy()
{
    const QUrl a(QStringLiteral("https://cdn.example.org/a.7z"));
    QVERIFY(allowedRedirect(a, QUrl(QStringLiteral("https://cdn2.example.org/a.7z"))));
    QVERIFY(allowedRedirect(a, a));
    QVERIFY(!allowedRedirect(a, QUrl(QStringLiteral("http://cdn2.example.org/a.7z"))));
    QVERIFY(!allowedRedirect(a, QUrl(QStringLiteral("https://127.0.0.1/a.7z"))));
    QVERIFY(!allowedRedirect(a, QUrl(QStringLiteral("https://localhost/a.7z"))));
    QVERIFY(!allowedRedirect(a, QUrl(QStringLiteral("https://192.168.0.2/a.7z"))));
    QVERIFY(!allowedRedirect(a, QUrl(QStringLiteral("https://user:pass@cdn2.example.org/a.7z"))));
    QVERIFY(!allowedRedirect(QUrl(QStringLiteral("http://cdn.example.org/a")), a));
}

void PackNetworkTest::curseHostAndHeaders()
{
    QVERIFY(curseApiHost(QUrl(QStringLiteral("https://api.curseforge.com/v1/mods/files"))));
    QVERIFY(curseApiHost(QUrl(QStringLiteral("https://API.CURSEFORGE.COM/v1/fingerprints"))));
    QVERIFY(!curseApiHost(QUrl(QStringLiteral("http://api.curseforge.com/v1/mods/files"))));
    QVERIFY(!curseApiHost(QUrl(QStringLiteral("https://api.curseforge.com:8443/v1/mods/files"))));
    QVERIFY(!curseApiHost(QUrl(QStringLiteral("https://api.curseforge.com.evil.example/v1/mods/files"))));
    QVERIFY(!curseApiHost(QUrl(QStringLiteral("https://evil.example/api.curseforge.com/v1"))));
    QVERIFY(!curseApiHost(QUrl(QStringLiteral("https://user:pass@api.curseforge.com/v1/mods/files"))));

    QHash<QByteArray, QByteArray> headers;
    headers.insert(QByteArrayLiteral("x-api-key"), QByteArrayLiteral("super-secret-key"));
    headers.insert(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json"));
    headers.insert(QByteArrayLiteral("Authorization"), QByteArrayLiteral("Bearer secret"));
    headers.insert(QByteArrayLiteral("Cookie"), QByteArrayLiteral("session=secret"));
    headers.insert(QByteArrayLiteral("X-Custom"), QByteArrayLiteral("value"));

    const QUrl cf(QStringLiteral("https://api.curseforge.com/v1/mods/files"));
    const QUrl cdn(QStringLiteral("https://edge.forgecdn.net/files/1/2/a.jar"));
    const QUrl modrinth(QStringLiteral("https://api.modrinth.com/v2/version/x"));

    const auto same = headersForHop(cf, cf, headers);
    QCOMPARE(same.value(QByteArrayLiteral("x-api-key")), QByteArrayLiteral("super-secret-key"));
    QCOMPARE(same.value(QByteArrayLiteral("Accept")), QByteArrayLiteral("application/json"));
    QCOMPARE(same.value(QByteArrayLiteral("X-Custom")), QByteArrayLiteral("value"));
    QVERIFY(!same.contains(QByteArrayLiteral("Authorization")));
    QVERIFY(!same.contains(QByteArrayLiteral("Cookie")));

    const auto toCdn = headersForHop(cf, cdn, headers);
    QVERIFY(!toCdn.contains(QByteArrayLiteral("x-api-key")));
    QCOMPARE(toCdn.value(QByteArrayLiteral("Accept")), QByteArrayLiteral("application/json"));
    QVERIFY(!toCdn.contains(QByteArrayLiteral("Authorization")));
    QVERIFY(!toCdn.contains(QByteArrayLiteral("Cookie")));

    const auto fromCdn = headersForHop(cdn, cf, headers);
    QVERIFY(!fromCdn.contains(QByteArrayLiteral("x-api-key")));

    const auto toModrinth = headersForHop(cf, modrinth, headers);
    QVERIFY(!toModrinth.contains(QByteArrayLiteral("x-api-key")));

    // 发往非 CurseForge API 主机时，即使调用方误带了各种大小写的 key 也不会附带。
    QHash<QByteArray, QByteArray> sneaky;
    sneaky.insert(QByteArrayLiteral("x-api-key"), QByteArrayLiteral("leak"));
    sneaky.insert(QByteArrayLiteral("X-Api-Key"), QByteArrayLiteral("leak2"));
    const auto safeModrinth = headersForHop(modrinth, modrinth, sneaky);
    QVERIFY(!safeModrinth.contains(QByteArrayLiteral("x-api-key")));
    QVERIFY(!safeModrinth.contains(QByteArrayLiteral("X-Api-Key")));

    // 含换行/控制字符的头值被整体丢弃，避免头注入。
    QHash<QByteArray, QByteArray> injected;
    injected.insert(QByteArrayLiteral("x-api-key"), QByteArray("good") + char(13) + char(10) + QByteArray("X-Evil: 1"));
    injected.insert(QByteArrayLiteral("Accept"), QByteArray("application/json") + char(13) + char(10) + QByteArray("X-Evil: 2"));
    const auto safe = headersForHop(cf, cf, injected);
    QVERIFY(!safe.contains(QByteArrayLiteral("x-api-key")));
    QVERIFY(!safe.contains(QByteArrayLiteral("Accept")));
}

void PackNetworkTest::relativePathPolicy()
{
    const QStringList good = {
        QStringLiteral("mods/foo.jar"),
        QStringLiteral("foo.jar"),
        QStringLiteral("config/a b/c.toml"),
        QStringLiteral("中文/模组.jar"),
        QStringLiteral("saves/世界/level.dat"),
        QStringLiteral("resourcepacks/My Pack.zip"),
    };
    for (const auto &path : good) QVERIFY2(safeRelativePath(path), qPrintable(path));

    QStringList bad = {
        QString(),
        QStringLiteral("."),
        QStringLiteral(".."),
        QStringLiteral("../evil.jar"),
        QStringLiteral("mods/../evil.jar"),
        QStringLiteral("mods/.."),
        QStringLiteral("/mods/foo.jar"),
        QStringLiteral("mods\\foo.jar"),
        QStringLiteral("C:/mods/foo.jar"),
        QStringLiteral("mods/foo:bar.jar"),
        QStringLiteral("mods//foo.jar"),
        QStringLiteral("mods/./foo.jar"),
        QStringLiteral("mods/a<b.jar"),
        QStringLiteral("mods/trail."),
        QStringLiteral("mods/trail "),
        QStringLiteral("CON"),
        QStringLiteral("mods/CON.txt"),
        QStringLiteral("mods/nul"),
        QStringLiteral("mods/x") + QChar(1) + QStringLiteral("y"),
    };
    for (const auto &path : bad) QVERIFY2(!safeRelativePath(path), qPrintable(path));
}

void PackNetworkTest::fileNameSanitizing()
{
    QCOMPARE(safeFileName(QStringLiteral("mods/Sodium-0.5.8.jar")), QStringLiteral("Sodium-0.5.8.jar"));
    QCOMPARE(safeFileName(QStringLiteral("..\\..\\evil.jar")), QStringLiteral("evil.jar"));
    QCOMPARE(safeFileName(QStringLiteral("a/b/c.jar")), QStringLiteral("c.jar"));
    QCOMPARE(safeFileName(QStringLiteral("a:b*c?.jar")), QStringLiteral("a_b_c_.jar"));
    QCOMPARE(safeFileName(QStringLiteral("  spaced   name .jar ")), QStringLiteral("spaced name.jar"));
    QCOMPARE(safeFileName(QStringLiteral(".hidden.jar")), QStringLiteral("hidden.jar"));
    QCOMPARE(safeFileName(QStringLiteral("CON")), QStringLiteral("_CON"));
    QCOMPARE(safeFileName(QStringLiteral("con.txt")), QStringLiteral("_con.txt"));
    QCOMPARE(safeFileName(QStringLiteral("中文模组.jar")), QStringLiteral("中文模组.jar"));
    QCOMPARE(safeFileName(QStringLiteral("..")), QString());
    QCOMPARE(safeFileName(QStringLiteral("///")), QString());
    QCOMPARE(safeFileName(QString()), QString());
    const QString longName = QStringLiteral("a").repeated(300) + QStringLiteral(".jar");
    const QString trimmed = safeFileName(longName);
    QVERIFY(trimmed.endsWith(QStringLiteral(".jar")));
    QVERIFY(trimmed.toUtf8().size() <= 180);
}

void PackNetworkTest::fingerprintVectors()
{
    QCOMPARE(curseFingerprint(QByteArray()), quint32(1540447798u));
    QCOMPARE(curseFingerprint(QByteArrayLiteral("a")), quint32(626045324u));
    QCOMPARE(curseFingerprint(QByteArrayLiteral("ab")), quint32(1692487918u));
    QCOMPARE(curseFingerprint(QByteArrayLiteral("abc")), quint32(1621425345u));
    QCOMPARE(curseFingerprint(QByteArrayLiteral("abcd")), quint32(3376380438u));
    QCOMPARE(curseFingerprint(QByteArrayLiteral("abcde")), quint32(3469237630u));
    QCOMPARE(curseFingerprint(QByteArrayLiteral("hello")), quint32(2788266382u));
    QCOMPARE(curseFingerprint(QByteArrayLiteral("Hello, world!")), quint32(1671593801u));
    QCOMPARE(curseFingerprint(QByteArrayLiteral("123456789")), quint32(2788329418u));
    QCOMPARE(curseFingerprint(QByteArrayLiteral("x").repeated(1000)), quint32(27999438u));
}

void PackNetworkTest::fingerprintFileStreaming()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray pattern = QByteArrayLiteral("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-.mod-pack-data");
    QByteArray big;
    while (big.size() < 150000) big += pattern;
    QList<QByteArray> fixtures;
    fixtures << QByteArray() << QByteArrayLiteral("a") << QByteArrayLiteral("ab") << QByteArrayLiteral("abc")
             << QByteArrayLiteral("abcd") << QByteArrayLiteral("abcde") << QByteArrayLiteral("z").repeated(65535)
             << QByteArrayLiteral("z").repeated(65536) << QByteArrayLiteral("z").repeated(65537) << big;
    for (int i = 0; i < fixtures.size(); ++i) {
        const QString path = dir.filePath(QStringLiteral("f%1.bin").arg(i));
        putFile(path, fixtures.at(i));
        qint64 size = -1;
        QString error;
        const quint32 fp = curseFingerprintFile(path, &size, &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(size, qint64(fixtures.at(i).size()));
        QCOMPARE(fp, curseFingerprint(fixtures.at(i)));
    }
    QString error;
    curseFingerprintFile(dir.filePath(QStringLiteral("missing.bin")), nullptr, &error);
    QVERIFY(!error.isEmpty());
}

// ---------------------------------------------------------------- fetchPack

void PackNetworkTest::fetchPackSuccess()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("download.7z"));
    const QByteArray payload = QByteArrayLiteral("7").repeated(200000) + QByteArrayLiteral("7z-pack");
    fake.serveDownload(payload);
    QList<QPair<QString, qint64>> progress;
    Context ctx = defaultContext();
    ctx.progress = [&progress](const QString &message, qint64 done, qint64) { progress.append({message, done}); };
    QString error;
    QVERIFY2(fetchPack(QUrl(QStringLiteral("https://cdn.example.org/packs/demo.7z")), output, ctx, &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(fake.downloadUrls.size(), 1);
    QCOMPARE(fake.downloadUrls.at(0), QUrl(QStringLiteral("https://cdn.example.org/packs/demo.7z")));
    QCOMPARE(fake.downloadCaps.at(0), kMaxPackBytes);
    QCOMPARE(readFile(output), payload);
    QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("download.7z")});
    QVERIFY(!progress.isEmpty());
    QCOMPARE(progress.last().second, qint64(payload.size()));
}

void PackNetworkTest::fetchPackRejectsBadUrls()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("x.7z"));
    const QStringList bad = {
        QStringLiteral("http://cdn.example.org/packs/demo.7z"),
        QStringLiteral("https://127.0.0.1/packs/demo.7z"),
        QStringLiteral("https://localhost/packs/demo.7z"),
        QStringLiteral("https://192.168.1.2/packs/demo.7z"),
        QStringLiteral("https://10.0.0.3/packs/demo.7z"),
        QStringLiteral("https://user:pass@cdn.example.org/packs/demo.7z"),
        QStringLiteral("file:///tmp/demo.7z"),
    };
    for (const auto &raw : bad) {
        fake.reset();
        Context ctx = defaultContext();
        QString error;
        QVERIFY2(!fetchPack(QUrl(raw), output, ctx, &error), qPrintable(raw));
        QVERIFY2(!error.isEmpty(), qPrintable(raw));
        QVERIFY2(error.contains(QStringLiteral("HTTPS")), qPrintable(error));
        QVERIFY2(fake.downloadUrls.isEmpty(), qPrintable(raw));
        QVERIFY(!QFileInfo::exists(output));
    }
}

void PackNetworkTest::fetchPackRefusesExistingOutput()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("download.7z"));
    putFile(output, QByteArrayLiteral("keep-me"));
    fake.serveDownload(QByteArrayLiteral("new-pack"));
    QString error;
    QVERIFY(!fetchPack(QUrl(QStringLiteral("https://cdn.example.org/packs/demo.7z")), output, defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("已存在")), qPrintable(error));
    QVERIFY(fake.downloadUrls.isEmpty());
    QCOMPARE(readFile(output), QByteArrayLiteral("keep-me"));
}

void PackNetworkTest::fetchPackFailureLeavesNoResidue()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("download.7z"));
    fake.onDownload = [](const QUrl &, const QString &partPath, qint64, const DownloadCancelPtr &, const ByteProgress &, qint64 *, QString *error) {
        putFile(partPath, QByteArrayLiteral("partial-bytes"));
        if (error) *error = QStringLiteral("下载失败（HTTP 404）");
        return false;
    };
    QString error;
    QVERIFY(!fetchPack(QUrl(QStringLiteral("https://cdn.example.org/packs/demo.7z")), output, defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("下载失败")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(output));
    QCOMPARE(filesUnder(dir.path()), QStringList());
}

void PackNetworkTest::fetchPackCancel()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("download.7z"));
    {
        fake.serveDownload(QByteArrayLiteral("payload"));
        Context ctx = defaultContext();
        ctx.cancel->cancel();
        QString error;
        QVERIFY(!fetchPack(QUrl(QStringLiteral("https://cdn.example.org/packs/demo.7z")), output, ctx, &error));
        QCOMPARE(error, QStringLiteral("已取消"));
        QVERIFY(fake.downloadUrls.isEmpty());
        QVERIFY(!QFileInfo::exists(output));
    }
    {
        fake.reset();
        Context ctx = defaultContext();
        fake.onDownload = [&ctx](const QUrl &, const QString &partPath, qint64, const DownloadCancelPtr &, const ByteProgress &, qint64 *, QString *error) {
            putFile(partPath, QByteArrayLiteral("half"));
            ctx.cancel->cancel();
            if (error) *error = QStringLiteral("已取消");
            return false;
        };
        QString error;
        QVERIFY(!fetchPack(QUrl(QStringLiteral("https://cdn.example.org/packs/demo.7z")), output, ctx, &error));
        QCOMPARE(error, QStringLiteral("已取消"));
        QCOMPARE(fake.downloadUrls.size(), 1);
        QCOMPARE(filesUnder(dir.path()), QStringList());
    }
}

void PackNetworkTest::fetchPackEmptyDownloadRejected()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("download.7z"));
    fake.onDownload = [](const QUrl &, const QString &partPath, qint64, const DownloadCancelPtr &, const ByteProgress &, qint64 *written, QString *) {
        putFile(partPath, QByteArray());
        if (written) *written = 0;
        return true;
    };
    QString error;
    QVERIFY(!fetchPack(QUrl(QStringLiteral("https://cdn.example.org/packs/demo.7z")), output, defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("为空")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(output));
    QCOMPARE(filesUnder(dir.path()), QStringList());
}

void PackNetworkTest::fetchPackAllowedWhenLockedToBmclApi()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("download.7z"));
    const QByteArray payload = QByteArrayLiteral("7").repeated(10000) + QByteArrayLiteral("locked-pack");
    fake.serveDownload(payload);
    Context ctx = defaultContext();
    ctx.policy = bmclApiOnlyPolicy();
    QString error;
    // 用户自己指定的整包 HTTPS 直链不参与下载源锁定。
    QVERIFY2(fetchPack(QUrl(QStringLiteral("https://cdn.example.org/packs/locked.7z")), output, ctx, &error),
             qPrintable(error));
    QVERIFY(error.isEmpty());
    QVERIFY(fake.sent.isEmpty());
    QCOMPARE(fake.downloadUrls.size(), 1);
    QCOMPARE(fake.downloadUrls.at(0), QUrl(QStringLiteral("https://cdn.example.org/packs/locked.7z")));
    QCOMPARE(readFile(output), payload);
    QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("download.7z")});
}

// ---------------------------------------------------------------- materialize：Modrinth

const QString kModrinthProject = QStringLiteral("AANobbMI");
const QString kModrinthVersion = QStringLiteral("abc12345");

void PackNetworkTest::materializeModrinthByVersionId()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("M").repeated(4000) + QByteArrayLiteral("sodium");
    const QString url = QStringLiteral("https://cdn.modrinth.com/data/AANobbMI/versions/abc12345/sodium-0.5.8.jar");
    QJsonArray files;
    files.append(modrinthFile(bytes, QStringLiteral("sodium-0.5.8.jar"), url, true));
    files.append(modrinthFile(QByteArrayLiteral("sources"), QStringLiteral("sodium-sources.jar"), QStringLiteral("https://cdn.modrinth.com/sources.jar"), false));
    const QByteArray body = modrinthVersionJson(kModrinthProject, kModrinthVersion, QStringLiteral("Sodium 0.5.8"), files);
    fake.onSend = [&body](const Request &req, Response *res, QString *) {
        if (req.method == QByteArrayLiteral("GET") && req.url == QUrl(QStringLiteral("https://api.modrinth.com/v2/version/abc12345"))) {
            res->status = 200; res->body = body; return true;
        }
        return false;
    };
    fake.serveDownload(bytes);
    File file;
    file.platform = QStringLiteral("modrinth");
    file.versionId = kModrinthVersion;
    QList<QPair<QString, qint64>> progress;
    Context ctx = defaultContext();
    ctx.progress = [&progress](const QString &message, qint64 done, qint64) { progress.append({message, done}); };
    QString error;
    QVERIFY2(materialize(&file, {}, dir.path(), ctx, &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(file.path, QStringLiteral("mods/sodium-0.5.8.jar"));
    QCOMPARE(file.platform, QStringLiteral("modrinth"));
    QCOMPARE(file.projectId, kModrinthProject);
    QCOMPARE(file.versionId, kModrinthVersion);
    QCOMPARE(file.title, QStringLiteral("Sodium 0.5.8"));
    QCOMPARE(file.sha1, sha1Hex(bytes));
    QCOMPARE(file.sha512, sha512Hex(bytes));
    QCOMPARE(file.sha256, sha256Hex(bytes));
    QCOMPARE(file.size, qint64(bytes.size()));
    QCOMPARE(fake.sent.size(), 1);
    QCOMPARE(fake.sent.at(0).method, QByteArrayLiteral("GET"));
    QCOMPARE(fake.sent.at(0).url, QUrl(QStringLiteral("https://api.modrinth.com/v2/version/abc12345")));
    QCOMPARE(fake.downloadUrls.size(), 1);
    QCOMPARE(fake.downloadUrls.at(0), QUrl(url));
    QCOMPARE(fake.downloadCaps.at(0), qint64(bytes.size()));
    QCOMPARE(readFile(dir.filePath(QStringLiteral("mods/sodium-0.5.8.jar"))), bytes);
    QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("mods/sodium-0.5.8.jar")});
    QVERIFY(!progress.isEmpty());
}

void PackNetworkTest::materializeModrinthPicksFileByDeclaredSha1()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray mainBytes = QByteArrayLiteral("M").repeated(3000) + QByteArrayLiteral("main");
    const QByteArray extraBytes = QByteArrayLiteral("E").repeated(1500) + QByteArrayLiteral("extra");
    QJsonArray files;
    files.append(modrinthFile(mainBytes, QStringLiteral("main-1.0.jar"), QStringLiteral("https://cdn.modrinth.com/data/p/versions/v/main-1.0.jar"), true));
    files.append(modrinthFile(extraBytes, QStringLiteral("extra-1.0.jar"), QStringLiteral("https://cdn.modrinth.com/data/p/versions/v/extra-1.0.jar"), false));
    const QByteArray body = modrinthVersionJson(QStringLiteral("proj1111"), QStringLiteral("ver22222"), QStringLiteral("Dual Files 1.0"), files);
    fake.onSend = [&body](const Request &, Response *res, QString *) { res->status = 200; res->body = body; return true; };
    fake.serveDownload(extraBytes);
    File file;
    file.platform = QStringLiteral("modrinth");
    file.projectId = QStringLiteral("proj1111");
    file.versionId = QStringLiteral("ver22222");
    file.sha1 = sha1Hex(extraBytes);
    file.size = extraBytes.size();
    QString error;
    QVERIFY2(materialize(&file, {}, dir.path(), defaultContext(), &error), qPrintable(error));
    QCOMPARE(file.path, QStringLiteral("mods/extra-1.0.jar"));
    QCOMPARE(fake.downloadUrls.size(), 1);
    QCOMPARE(fake.downloadUrls.at(0), QUrl(QStringLiteral("https://cdn.modrinth.com/data/p/versions/v/extra-1.0.jar")));
    QCOMPARE(readFile(dir.filePath(QStringLiteral("mods/extra-1.0.jar"))), extraBytes);
    QCOMPARE(file.projectId, QStringLiteral("proj1111"));
    QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("mods/extra-1.0.jar")});
}

void PackNetworkTest::materializeModrinthDeclaredSha1Conflict()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray mainBytes = QByteArrayLiteral("M").repeated(3000) + QByteArrayLiteral("main");
    const QByteArray extraBytes = QByteArrayLiteral("E").repeated(1500) + QByteArrayLiteral("extra");
    QJsonArray files;
    files.append(modrinthFile(mainBytes, QStringLiteral("main-1.0.jar"), QStringLiteral("https://cdn.modrinth.com/data/p/versions/v/main-1.0.jar"), true));
    files.append(modrinthFile(extraBytes, QStringLiteral("extra-1.0.jar"), QStringLiteral("https://cdn.modrinth.com/data/p/versions/v/extra-1.0.jar"), false));
    const QByteArray body = modrinthVersionJson(QStringLiteral("proj1111"), QStringLiteral("ver22222"), QStringLiteral("Dual Files 1.0"), files);
    fake.onSend = [&body](const Request &, Response *res, QString *) { res->status = 200; res->body = body; return true; };
    fake.serveDownload(mainBytes);
    File file;
    file.platform = QStringLiteral("modrinth");
    file.versionId = QStringLiteral("ver22222");
    file.sha1 = sha1Hex(QByteArrayLiteral("something-else"));
    QString error;
    QVERIFY(!materialize(&file, {}, dir.path(), defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("SHA-1")) && error.contains(QStringLiteral("不一致")), qPrintable(error));
    QVERIFY(fake.downloadUrls.isEmpty());
    QCOMPARE(filesUnder(dir.path()), QStringList());
    QCOMPARE(file.path, QString());
}

void PackNetworkTest::materializeHashMismatchRejected()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray expectedBytes = QByteArrayLiteral("E").repeated(2000) + QByteArrayLiteral("expected");
    const QByteArray wrongBytes = QByteArrayLiteral("W").repeated(2000) + QByteArrayLiteral("wrongxxx");
    fake.serveDownload(wrongBytes);
    File file;
    file.platform = QStringLiteral("direct");
    file.urls = QStringList{QStringLiteral("https://cdn.example.org/mod.jar")};
    file.path = QStringLiteral("mods/foo.jar");
    file.sha1 = sha1Hex(expectedBytes);
    file.size = expectedBytes.size();
    QString error;
    QVERIFY(!materialize(&file, {}, dir.path(), defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("SHA-1 校验失败")), qPrintable(error));
    QCOMPARE(file.path, QStringLiteral("mods/foo.jar"));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("mods/foo.jar"))));
    QCOMPARE(filesUnder(dir.path()), QStringList());

    fake.reset();
    fake.serveDownload(wrongBytes);
    File second;
    second.platform = QStringLiteral("direct");
    second.urls = QStringList{QStringLiteral("https://cdn.example.org/mod2.jar")};
    second.sha256 = sha256Hex(expectedBytes);
    second.size = expectedBytes.size();
    error.clear();
    QVERIFY(!materialize(&second, {}, dir.path(), defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("SHA-256 校验失败")), qPrintable(error));
    QCOMPARE(filesUnder(dir.path()), QStringList());
}

void PackNetworkTest::materializeSizeMismatchRejected()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("S").repeated(1000) + QByteArrayLiteral("size");
    {
        fake.serveDownload(bytes);
        File file;
        file.platform = QStringLiteral("direct");
        file.urls = QStringList{QStringLiteral("https://cdn.example.org/mod.jar")};
        file.size = bytes.size() + 10;
        QString error;
        QVERIFY(!materialize(&file, {}, dir.path(), defaultContext(), &error));
        QVERIFY2(error.contains(QStringLiteral("大小与期望不符")), qPrintable(error));
        QCOMPARE(filesUnder(dir.path()), QStringList());
        QCOMPARE(fake.downloadCaps.at(0), qint64(bytes.size() + 10));
    }
    {
        fake.reset();
        fake.serveDownload(bytes);
        File file;
        file.platform = QStringLiteral("direct");
        file.urls = QStringList{QStringLiteral("https://cdn.example.org/mod.jar")};
        file.size = bytes.size() - 10;
        QString error;
        QVERIFY(!materialize(&file, {}, dir.path(), defaultContext(), &error));
        QVERIFY2(error.contains(QStringLiteral("超过大小上限")), qPrintable(error));
        QCOMPARE(fake.downloadCaps.at(0), qint64(bytes.size() - 10));
        QCOMPARE(filesUnder(dir.path()), QStringList());
    }
}

void PackNetworkTest::materializeEmptyDownloadRejected()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    fake.onDownload = [](const QUrl &, const QString &partPath, qint64, const DownloadCancelPtr &, const ByteProgress &, qint64 *written, QString *) {
        putFile(partPath, QByteArray());
        if (written) *written = 0;
        return true;
    };
    File file;
    file.platform = QStringLiteral("direct");
    file.urls = QStringList{QStringLiteral("https://cdn.example.org/empty.jar")};
    QString error;
    QVERIFY(!materialize(&file, {}, dir.path(), defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("为空")), qPrintable(error));
    QCOMPARE(filesUnder(dir.path()), QStringList());
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("mods/"))));
}

void PackNetworkTest::materializeApiSizeConflict()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("A").repeated(800) + QByteArrayLiteral("api");
    QJsonArray files;
    files.append(modrinthFile(bytes, QStringLiteral("api-mod.jar"), QStringLiteral("https://cdn.modrinth.com/api-mod.jar"), true));
    const QByteArray body = modrinthVersionJson(kModrinthProject, kModrinthVersion, QStringLiteral("API Mod"), files);
    fake.onSend = [&body](const Request &, Response *res, QString *) { res->status = 200; res->body = body; return true; };
    fake.serveDownload(bytes);
    File file;
    file.platform = QStringLiteral("modrinth");
    file.versionId = kModrinthVersion;
    file.path = QStringLiteral("mods/api-mod.jar");
    file.size = bytes.size() + 5;
    QString error;
    QVERIFY(!materialize(&file, {}, dir.path(), defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("不一致")), qPrintable(error));
    QVERIFY(fake.downloadUrls.isEmpty());
    QCOMPARE(filesUnder(dir.path()), QStringList());
}

void PackNetworkTest::materializeInvalidIdsRejected()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString tooLong = QStringLiteral("a").repeated(65);
    struct Case { QString platform; QString versionId; bool withKey; };
    const QList<Case> cases = {
        {QStringLiteral("modrinth"), QStringLiteral("../etc/passwd"), false},
        {QStringLiteral("modrinth"), QStringLiteral("abc/def"), false},
        {QStringLiteral("modrinth"), tooLong, false},
        {QStringLiteral("curseforge"), QStringLiteral("12/../x"), true},
        {QStringLiteral("curseforge"), QStringLiteral("abc"), true},
        {QStringLiteral("curseforge"), QStringLiteral("123 456"), true},
    };
    for (const auto &item : cases) {
        fake.reset();
        File file;
        file.platform = item.platform;
        file.versionId = item.versionId;
        Context ctx = defaultContext();
        if (item.withKey) ctx.curseKey = QStringLiteral("good-key-123");
        QString error;
        QVERIFY2(!materialize(&file, {}, dir.path(), ctx, &error), qPrintable(item.versionId));
        QVERIFY2(error.contains(QStringLiteral("格式无效")), qPrintable(error));
        QVERIFY2(fake.sent.isEmpty(), qPrintable(error));
        QVERIFY(fake.downloadUrls.isEmpty());
        QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("mods"))));
    }
}

void PackNetworkTest::materializeUnsafePathsRejected()
{
    QTemporaryDir dir;
    QTemporaryDir src;
    QVERIFY(dir.isValid() && src.isValid());
    const QString local = src.filePath(QStringLiteral("local.jar"));
    putFile(local, QByteArrayLiteral("local-bytes"));
    QStringList paths = {
        QStringLiteral("../evil.jar"),
        QStringLiteral("mods/../../evil.jar"),
        QStringLiteral("/abs/evil.jar"),
        QStringLiteral("mods\\evil.jar"),
        QStringLiteral("C:/evil.jar"),
        QStringLiteral("mods/evil:stream.jar"),
        QStringLiteral("libraries/evil.jar"),
        QStringLiteral("versions/1.20.1/evil.jar"),
        QStringLiteral("assets/evil.jar"),
        QStringLiteral("launcher_accounts.json"),
        QStringLiteral(" mods/evil.jar"),
        QStringLiteral("mods/evil.jar "),
        QStringLiteral("mods//evil.jar"),
        QStringLiteral("mods/./evil.jar"),
        QStringLiteral("mods/CON.txt"),
        QStringLiteral("."),
        QStringLiteral(".."),
    };
    for (const auto &path : paths) {
        File file;
        file.path = path;
        file.title = QStringLiteral("Evil");
        QString error;
        QVERIFY2(!materialize(&file, local, dir.path(), defaultContext(), &error), qPrintable(path));
        QVERIFY2(!error.isEmpty(), qPrintable(path));
        QVERIFY2(fake.downloadUrls.isEmpty(), qPrintable(path));
        QCOMPARE(filesUnder(dir.path()), QStringList());
        QCOMPARE(file.path, path);
    }
}

void PackNetworkTest::materializePathConflictNotOverwritten()
{
    QTemporaryDir dir;
    QTemporaryDir src;
    QVERIFY(dir.isValid() && src.isValid());
    const QString target = dir.filePath(QStringLiteral("mods/foo.jar"));
    putFile(target, QByteArrayLiteral("keep-me"));
    const QString local = src.filePath(QStringLiteral("replacement.jar"));
    putFile(local, QByteArrayLiteral("new-content"));
    {
        File file;
        file.path = QStringLiteral("mods/foo.jar");
        QString error;
        QVERIFY(!materialize(&file, local, dir.path(), defaultContext(), &error));
        QVERIFY2(error.contains(QStringLiteral("已存在")), qPrintable(error));
        QCOMPARE(readFile(target), QByteArrayLiteral("keep-me"));
        QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("mods/foo.jar")});
    }
    {
        fake.reset();
        fake.serveDownload(QByteArrayLiteral("remote-content"));
        File file;
        file.platform = QStringLiteral("direct");
        file.urls = QStringList{QStringLiteral("https://cdn.example.org/foo.jar")};
        file.path = QStringLiteral("mods/foo.jar");
        QString error;
        QVERIFY(!materialize(&file, {}, dir.path(), defaultContext(), &error));
        QVERIFY2(error.contains(QStringLiteral("已存在")), qPrintable(error));
        QVERIFY(fake.downloadUrls.isEmpty());
        QCOMPARE(readFile(target), QByteArrayLiteral("keep-me"));
    }
}

void PackNetworkTest::materializeDirectUrlFallbackForRecordedApi()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("B").repeated(900) + QByteArrayLiteral("fallback");
    fake.onSend = [](const Request &, Response *res, QString *) { res->status = 404; res->body = QByteArrayLiteral("{}"); return true; };
    fake.serveDownload(bytes);
    File file;
    file.platform = QStringLiteral("modrinth");
    file.versionId = QStringLiteral("gone9999");
    file.urls = QStringList{QStringLiteral("https://cdn.example.org/fallback.jar")};
    // 未声明哈希时仍先解析平台 ID；API 失败后再回退到清单直链。
    QString error;
    QVERIFY2(materialize(&file, {}, dir.path(), defaultContext(), &error), qPrintable(error));
    QCOMPARE(file.path, QStringLiteral("mods/fallback.jar"));
    QCOMPARE(file.platform, QStringLiteral("modrinth"));
    QCOMPARE(file.versionId, QStringLiteral("gone9999"));
    QCOMPARE(fake.sent.size(), 1);
    QCOMPARE(fake.downloadUrls.size(), 1);
    QCOMPARE(fake.downloadUrls.at(0), QUrl(QStringLiteral("https://cdn.example.org/fallback.jar")));
    QCOMPARE(readFile(dir.filePath(QStringLiteral("mods/fallback.jar"))), bytes);
    QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("mods/fallback.jar")});
}

void PackNetworkTest::materializeModrinthDirectLinkWithKnownHashSkipsApi()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("H").repeated(1400) + QByteArrayLiteral("hash-direct");
    const QString url = QStringLiteral("https://cdn.modrinth.com/data/AANobbMI/versions/abc12345/sodium-0.5.8.jar");
    // 若被无谓请求，API 会返回同版本号但属于其他项目的文件（项目 ID 与声明不一致）。
    QJsonArray files;
    files.append(modrinthFile(bytes, QStringLiteral("sodium-0.5.8.jar"), url, true));
    const QByteArray body = modrinthVersionJson(QStringLiteral("otherProject"), kModrinthVersion,
                                                QStringLiteral("Other 0.5.8"), files);
    fake.onSend = [&body](const Request &, Response *res, QString *) { res->status = 200; res->body = body; return true; };
    fake.serveDownload(bytes);
    File file;
    file.platform = QStringLiteral("modrinth");
    file.projectId = kModrinthProject;
    file.versionId = kModrinthVersion;
    file.urls = QStringList{url};
    file.sha1 = sha1Hex(bytes);
    file.sha256 = sha256Hex(bytes);
    file.size = bytes.size();
    QString error;
    QVERIFY2(materialize(&file, {}, dir.path(), defaultContext(), &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    // 已知哈希的清单直链直接下载并按哈希校验，不请求 Modrinth API。
    QVERIFY(fake.sent.isEmpty());
    QCOMPARE(fake.downloadUrls.size(), 1);
    QCOMPARE(fake.downloadUrls.at(0), QUrl(url));
    QCOMPARE(fake.downloadCaps.at(0), qint64(bytes.size()));
    QCOMPARE(file.path, QStringLiteral("mods/sodium-0.5.8.jar"));
    QCOMPARE(file.platform, QStringLiteral("modrinth"));
    QCOMPARE(file.projectId, kModrinthProject);
    QCOMPARE(file.versionId, kModrinthVersion);
    QCOMPARE(file.sha1, sha1Hex(bytes));
    QCOMPARE(readFile(dir.filePath(QStringLiteral("mods/sodium-0.5.8.jar"))), bytes);
    QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("mods/sodium-0.5.8.jar")});
}

void PackNetworkTest::materializeModrinthProjectIdMismatchRejected()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("P").repeated(1200) + QByteArrayLiteral("other-project");
    const QString returnedUrl = QStringLiteral("https://cdn.modrinth.com/data/otherProj/versions/sharedVer/other-1.0.jar");
    QJsonArray files;
    files.append(modrinthFile(bytes, QStringLiteral("other-1.0.jar"), returnedUrl, true));
    const QByteArray body = modrinthVersionJson(QStringLiteral("otherProj"), QStringLiteral("sharedVer"),
                                                QStringLiteral("Other Project 1.0"), files);
    fake.onSend = [&body](const Request &req, Response *res, QString *) {
        if (req.url == QUrl(QStringLiteral("https://api.modrinth.com/v2/version/sharedVer"))) {
            res->status = 200; res->body = body; return true;
        }
        return false;
    };
    fake.serveDownload(bytes);
    File file;
    file.platform = QStringLiteral("modrinth");
    file.projectId = QStringLiteral("expectedProj");
    file.versionId = QStringLiteral("sharedVer");
    QString error;
    QVERIFY(!materialize(&file, {}, dir.path(), defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("项目 ID")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("不一致")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("expectedProj")) && error.contains(QStringLiteral("otherProj")), qPrintable(error));
    QCOMPARE(fake.sent.size(), 1);
    QVERIFY(fake.downloadUrls.isEmpty());
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("mods/other-1.0.jar"))));
    QCOMPARE(filesUnder(dir.path()), QStringList());
    // 失败不得改动 File，也不能悄悄下载同版本号的其他项目。
    QCOMPARE(file.path, QString());
    QCOMPARE(file.platform, QStringLiteral("modrinth"));
    QCOMPARE(file.projectId, QStringLiteral("expectedProj"));
    QCOMPARE(file.versionId, QStringLiteral("sharedVer"));
    QVERIFY(file.sha1.isEmpty());
}

void PackNetworkTest::materializeModrinthProjectIdMismatchFallsBackToAlternate()
{
    const QByteArray bytes = QByteArrayLiteral("P").repeated(1300) + QByteArrayLiteral("alternate");
    const QString wrongUrl = QStringLiteral("https://cdn.modrinth.com/data/otherProj/versions/sharedVer/wrong.jar");
    QJsonArray wrongFiles;
    wrongFiles.append(modrinthFile(bytes, QStringLiteral("wrong.jar"), wrongUrl, true));
    const QByteArray wrongBody = modrinthVersionJson(QStringLiteral("otherProj"), QStringLiteral("sharedVer"),
                                                     QStringLiteral("Other Project 1.0"), wrongFiles);
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cfUrl = QStringLiteral("https://edge.forgecdn.net/files/9/9/alt.jar");
        const QJsonObject cfFile = curseFileObject(QStringLiteral("alt.jar"), 999, 888, bytes, cfUrl);
        QJsonArray data;
        data.append(cfFile);
        const QByteArray cfBody = curseFilesJson(data);
        fake.onSend = [&wrongBody, &cfBody](const Request &req, Response *res, QString *) {
            if (req.url.host() == QStringLiteral("api.modrinth.com")) { res->status = 200; res->body = wrongBody; return true; }
            if (req.url.host() == QStringLiteral("api.curseforge.com")) { res->status = 200; res->body = cfBody; return true; }
            return false;
        };
        fake.serveDownload(bytes);
        File file;
        file.platform = QStringLiteral("modrinth");
        file.projectId = QStringLiteral("expectedProj");
        file.versionId = QStringLiteral("sharedVer");
        file.alternatePlatform = QStringLiteral("curseforge");
        file.alternateProjectId = QStringLiteral("888");
        file.alternateVersionId = QStringLiteral("999");
        Context ctx = defaultContext();
        ctx.curseKey = QStringLiteral("alt-key");
        QString error;
        QVERIFY2(materialize(&file, {}, dir.path(), ctx, &error), qPrintable(error));
        QVERIFY(error.isEmpty());
        // 主来源项目 ID 不符时拒绝该尝试，自动模式仍继续尝试备用来源。
        QCOMPARE(fake.sent.size(), 2);
        QCOMPARE(fake.sent.at(0).url.host(), QStringLiteral("api.modrinth.com"));
        QCOMPARE(fake.sent.at(1).url.host(), QStringLiteral("api.curseforge.com"));
        QCOMPARE(fake.sent.at(1).headers.value(QByteArrayLiteral("x-api-key")), QByteArrayLiteral("alt-key"));
        QCOMPARE(fake.downloadUrls.size(), 1);
        QCOMPARE(fake.downloadUrls.at(0), QUrl(cfUrl));
        QCOMPARE(file.path, QStringLiteral("mods/alt.jar"));
        QCOMPARE(file.platform, QStringLiteral("modrinth"));
        QCOMPARE(file.projectId, QStringLiteral("expectedProj"));
        QCOMPARE(file.versionId, QStringLiteral("sharedVer"));
        QCOMPARE(file.alternatePlatform, QStringLiteral("curseforge"));
        QCOMPARE(readFile(dir.filePath(QStringLiteral("mods/alt.jar"))), bytes);
        QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("mods/alt.jar")});
    }
    {
        // 备用来源也是 Modrinth 时同样核对备用声明的项目 ID，匹配后才可使用。
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        fake.reset();
        const QString altUrl = QStringLiteral("https://cdn.modrinth.com/data/altProj/versions/altVer/alt-1.0.jar");
        QJsonArray altFiles;
        altFiles.append(modrinthFile(bytes, QStringLiteral("alt-1.0.jar"), altUrl, true));
        const QByteArray altBody = modrinthVersionJson(QStringLiteral("altProj"), QStringLiteral("altVer"),
                                                       QStringLiteral("Alternate 1.0"), altFiles);
        fake.onSend = [&altBody](const Request &req, Response *res, QString *) {
            if (req.url == QUrl(QStringLiteral("https://api.modrinth.com/v2/version/gonePrimary"))) {
                res->status = 404; res->body = QByteArrayLiteral("{}"); return true;
            }
            if (req.url == QUrl(QStringLiteral("https://api.modrinth.com/v2/version/altVer"))) {
                res->status = 200; res->body = altBody; return true;
            }
            return false;
        };
        fake.serveDownload(bytes);
        File file;
        file.platform = QStringLiteral("modrinth");
        file.projectId = QStringLiteral("primaryProj");
        file.versionId = QStringLiteral("gonePrimary");
        file.alternatePlatform = QStringLiteral("modrinth");
        file.alternateProjectId = QStringLiteral("altProj");
        file.alternateVersionId = QStringLiteral("altVer");
        QString error;
        QVERIFY2(materialize(&file, {}, dir.path(), defaultContext(), &error), qPrintable(error));
        QVERIFY(error.isEmpty());
        QCOMPARE(fake.sent.size(), 2);
        QCOMPARE(fake.sent.at(1).url, QUrl(QStringLiteral("https://api.modrinth.com/v2/version/altVer")));
        QCOMPARE(fake.downloadUrls.size(), 1);
        QCOMPARE(fake.downloadUrls.at(0), QUrl(altUrl));
        QCOMPARE(file.path, QStringLiteral("mods/alt-1.0.jar"));
        QCOMPARE(file.platform, QStringLiteral("modrinth"));
        QCOMPARE(file.projectId, QStringLiteral("primaryProj"));
        QCOMPARE(file.versionId, QStringLiteral("gonePrimary"));
        QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("mods/alt-1.0.jar")});
    }
}

void PackNetworkTest::materializeModrinthAlternateProjectIdMismatchRejected()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("Q").repeated(700) + QByteArrayLiteral("alt-mismatch");
    QJsonArray files;
    files.append(modrinthFile(bytes, QStringLiteral("other.jar"),
                              QStringLiteral("https://cdn.modrinth.com/data/otherProj/versions/altVer/other.jar"), true));
    const QByteArray body = modrinthVersionJson(QStringLiteral("otherProj"), QStringLiteral("altVer"),
                                                QStringLiteral("Other 1.0"), files);
    fake.onSend = [&body](const Request &req, Response *res, QString *) {
        if (req.url == QUrl(QStringLiteral("https://api.modrinth.com/v2/version/gonePrimary"))) {
            res->status = 404; res->body = QByteArrayLiteral("{}"); return true;
        }
        if (req.url == QUrl(QStringLiteral("https://api.modrinth.com/v2/version/altVer"))) {
            res->status = 200; res->body = body; return true;
        }
        return false;
    };
    fake.serveDownload(bytes);
    File file;
    file.platform = QStringLiteral("modrinth");
    file.projectId = QStringLiteral("primaryProj");
    file.versionId = QStringLiteral("gonePrimary");
    file.alternatePlatform = QStringLiteral("modrinth");
    file.alternateProjectId = QStringLiteral("altProj");
    file.alternateVersionId = QStringLiteral("altVer");
    QString error;
    QVERIFY(!materialize(&file, {}, dir.path(), defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("项目 ID")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("不一致")) && error.contains(QStringLiteral("altProj")), qPrintable(error));
    QCOMPARE(fake.sent.size(), 2);
    QVERIFY(fake.downloadUrls.isEmpty());
    QCOMPARE(filesUnder(dir.path()), QStringList());
    QCOMPARE(file.path, QString());
    QCOMPARE(file.projectId, QStringLiteral("primaryProj"));
    QCOMPARE(file.alternateProjectId, QStringLiteral("altProj"));
}

void PackNetworkTest::materializePathGivenPreserved()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("K").repeated(500) + QByteArrayLiteral("config");
    fake.serveDownload(bytes);
    File file;
    file.platform = QStringLiteral("direct");
    file.urls = QStringList{QStringLiteral("https://cdn.example.org/some-name.jar")};
    file.path = QStringLiteral("config/custom-name.toml");
    file.sha1 = sha1Hex(bytes);
    file.size = bytes.size();
    QString error;
    QVERIFY2(materialize(&file, {}, dir.path(), defaultContext(), &error), qPrintable(error));
    QCOMPARE(file.path, QStringLiteral("config/custom-name.toml"));
    QCOMPARE(readFile(dir.filePath(QStringLiteral("config/custom-name.toml"))), bytes);
    QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("config/custom-name.toml")});
}

void PackNetworkTest::materializeInvalidRoot()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    File file;
    file.platform = QStringLiteral("direct");
    file.urls = QStringList{QStringLiteral("https://cdn.example.org/a.jar")};
    QString error;
    QVERIFY(!materialize(&file, {}, dir.filePath(QStringLiteral("missing")), defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("暂存目录")), qPrintable(error));
    const QString notDir = dir.filePath(QStringLiteral("not-a-dir.txt"));
    putFile(notDir, QByteArrayLiteral("x"));
    error.clear();
    QVERIFY(!materialize(&file, {}, notDir, defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("暂存目录")), qPrintable(error));
    const QString realDir = dir.filePath(QStringLiteral("real-root"));
    QVERIFY(QDir().mkpath(realDir));
    const QString linkDir = dir.filePath(QStringLiteral("link-root"));
    QVERIFY(QFile::link(realDir, linkDir));
    if (!QFileInfo(linkDir).isSymLink()) QSKIP("当前平台无法创建符号链接，跳过符号链接子项");
    error.clear();
    QVERIFY(!materialize(&file, {}, linkDir, defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("暂存目录")), qPrintable(error));
    error.clear();
    QVERIFY(!materialize(nullptr, {}, realDir, defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("缺少文件信息")), qPrintable(error));
    QVERIFY(fake.sent.isEmpty());
    QVERIFY(fake.downloadUrls.isEmpty());
}

void PackNetworkTest::materializeRejectsSymlinkParent()
{
    QTemporaryDir dir;
    QTemporaryDir outside;
    QTemporaryDir src;
    QVERIFY(dir.isValid() && outside.isValid() && src.isValid());
    QVERIFY(QFile::link(outside.path(), dir.filePath(QStringLiteral("mods"))));
    if (!QFileInfo(dir.filePath(QStringLiteral("mods"))).isSymLink()) QSKIP("当前平台无法创建符号链接，跳过该用例");
    const QByteArray bytes = QByteArrayLiteral("L").repeated(400) + QByteArrayLiteral("symlink-parent");
    const QString local = src.filePath(QStringLiteral("local.jar"));
    putFile(local, bytes);
    File file;
    file.path = QStringLiteral("mods/evil.jar");
    QString error;
    QVERIFY(!materialize(&file, local, dir.path(), defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
    QCOMPARE(filesUnder(outside.path()), QStringList());
    QCOMPARE(filesUnder(dir.path()), QStringList());
}

void PackNetworkTest::materializeRejectsSymlinkTarget()
{
    QTemporaryDir dir;
    QTemporaryDir outside;
    QTemporaryDir src;
    QVERIFY(dir.isValid() && outside.isValid() && src.isValid());
    const QString victim = outside.filePath(QStringLiteral("victim.jar"));
    putFile(victim, QByteArrayLiteral("victim-content"));
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("mods"))));
    QVERIFY(QFile::link(victim, dir.filePath(QStringLiteral("mods/evil.jar"))));
    if (!QFileInfo(dir.filePath(QStringLiteral("mods/evil.jar"))).isSymLink()) QSKIP("当前平台无法创建符号链接，跳过该用例");
    const QString local = src.filePath(QStringLiteral("local.jar"));
    putFile(local, QByteArrayLiteral("new-content"));
    File file;
    file.path = QStringLiteral("mods/evil.jar");
    QString error;
    QVERIFY(!materialize(&file, local, dir.path(), defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("已存在")), qPrintable(error));
    QCOMPARE(readFile(victim), QByteArrayLiteral("victim-content"));
}

// ---------------------------------------------------------------- materialize：CurseForge

void PackNetworkTest::materializeCurseForgeWithoutKey()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    for (const QString &key : {QString(), QStringLiteral("   ")}) {
        fake.reset();
        File file;
        file.platform = QStringLiteral("curseforge");
        file.versionId = QStringLiteral("4567");
        Context ctx = defaultContext();
        ctx.curseKey = key;
        QString error;
        QVERIFY(!materialize(&file, {}, dir.path(), ctx, &error));
        QVERIFY2(error.contains(QStringLiteral("CurseForge API Key")), qPrintable(error));
        QVERIFY2(error.contains(QStringLiteral("手动")), qPrintable(error));
        QVERIFY(fake.sent.isEmpty());
        QVERIFY(fake.downloadUrls.isEmpty());
        QCOMPARE(filesUnder(dir.path()), QStringList());
    }
}

void PackNetworkTest::materializeCurseForgeWithKey()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("C").repeated(3000) + QByteArrayLiteral("cf-mod");
    const QString cfUrl = QStringLiteral("https://edge.forgecdn.net/files/4567/890/sodium-0.5.8.jar");
    const QJsonObject cfFile = curseFileObject(QStringLiteral("sodium-0.5.8.jar"), 4567, 394, bytes, cfUrl);
    QJsonArray data;
    data.append(cfFile);
    const QByteArray body = curseFilesJson(data);
    fake.onSend = [&body](const Request &req, Response *res, QString *) {
        if (req.method == QByteArrayLiteral("POST") && req.url == QUrl(QStringLiteral("https://api.curseforge.com/v1/mods/files"))) {
            res->status = 200; res->body = body; return true;
        }
        return false;
    };
    fake.serveDownload(bytes);
    File file;
    file.platform = QStringLiteral("curseforge");
    file.versionId = QStringLiteral("4567");
    Context ctx = defaultContext();
    ctx.curseKey = QStringLiteral("test-key-1234567890");
    QString error;
    QVERIFY2(materialize(&file, {}, dir.path(), ctx, &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(file.path, QStringLiteral("mods/sodium-0.5.8.jar"));
    QCOMPARE(file.platform, QStringLiteral("curseforge"));
    QCOMPARE(file.projectId, QStringLiteral("394"));
    QCOMPARE(file.versionId, QStringLiteral("4567"));
    QCOMPARE(file.title, QStringLiteral("sodium-0.5.8.jar 显示名"));
    QCOMPARE(file.sha1, sha1Hex(bytes));
    QCOMPARE(file.size, qint64(bytes.size()));
    QCOMPARE(fake.sent.size(), 1);
    QCOMPARE(fake.sent.at(0).method, QByteArrayLiteral("POST"));
    QCOMPARE(fake.sent.at(0).url, QUrl(QStringLiteral("https://api.curseforge.com/v1/mods/files")));
    QCOMPARE(fake.sent.at(0).headers.value(QByteArrayLiteral("x-api-key")), QByteArrayLiteral("test-key-1234567890"));
    QCOMPARE(fake.sent.at(0).headers.value(QByteArrayLiteral("Accept")), QByteArrayLiteral("application/json"));
    const auto posted = QJsonDocument::fromJson(fake.sent.at(0).body).object();
    QCOMPARE(posted.value(QStringLiteral("fileIds")).toArray().size(), 1);
    QCOMPARE(posted.value(QStringLiteral("fileIds")).toArray().at(0).toInteger(), qint64(4567));
    QCOMPARE(fake.downloadUrls.size(), 1);
    QCOMPARE(fake.downloadUrls.at(0), QUrl(cfUrl));
    QCOMPARE(fake.downloadCaps.at(0), qint64(bytes.size()));
    QCOMPARE(readFile(dir.filePath(QStringLiteral("mods/sodium-0.5.8.jar"))), bytes);
    QVERIFY(!error.contains(QStringLiteral("test-key-1234567890")));
    QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("mods/sodium-0.5.8.jar")});
}

void PackNetworkTest::materializeCurseForgeNoDownloadUrl()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QJsonObject cfFile = curseFileObject(QStringLiteral("nodist.jar"), 4567, 394, QByteArrayLiteral("x"), QString());
    QJsonArray data;
    data.append(cfFile);
    const QByteArray body = curseFilesJson(data);
    fake.onSend = [&body](const Request &req, Response *res, QString *) {
        if (req.url.host() == QStringLiteral("api.curseforge.com")) { res->status = 200; res->body = body; return true; }
        return false;
    };
    fake.serveDownload(QByteArrayLiteral("x"));
    File file;
    file.platform = QStringLiteral("curseforge");
    file.versionId = QStringLiteral("4567");
    Context ctx = defaultContext();
    ctx.curseKey = QStringLiteral("some-key");
    QString error;
    QVERIFY(!materialize(&file, {}, dir.path(), ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("没有提供该文件的直接下载地址")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("手动")), qPrintable(error));
    QVERIFY(fake.downloadUrls.isEmpty());
    QCOMPARE(filesUnder(dir.path()), QStringList());
    QCOMPARE(file.path, QString());
}

void PackNetworkTest::materializeCurseForgeInvalidKeyNotSent()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QStringList keys;
    keys << QStringLiteral("bad key") << QStringLiteral("line1") + QChar(10) + QStringLiteral("line2")
         << QStringLiteral("tab") + QChar(9) + QStringLiteral("key") << QStringLiteral("k").repeated(600);
    for (const auto &key : keys) {
        fake.reset();
        File file;
        file.platform = QStringLiteral("curseforge");
        file.versionId = QStringLiteral("4567");
        Context ctx = defaultContext();
        ctx.curseKey = key;
        QString error;
        QVERIFY2(!materialize(&file, {}, dir.path(), ctx, &error), qPrintable(key));
        QVERIFY2(error.contains(QStringLiteral("格式无效")), qPrintable(error));
        QVERIFY2(!error.contains(key), qPrintable(error));
        QVERIFY2(fake.sent.isEmpty(), qPrintable(error));
        QCOMPARE(filesUnder(dir.path()), QStringList());
    }
}

void PackNetworkTest::materializeCurseForgeApiErrors()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    struct Case { int status; QString expected; };
    const QList<Case> cases = {
        {401, QStringLiteral("API Key 无效")},
        {403, QStringLiteral("API Key 无效")},
        {404, QStringLiteral("未找到文件 ID 4567")},
        {429, QStringLiteral("频繁")},
        {500, QStringLiteral("暂时不可用")},
        {400, QStringLiteral("异常状态")},
    };
    for (const auto &item : cases) {
        fake.reset();
        const int status = item.status;
        fake.onSend = [status](const Request &, Response *res, QString *) {
            res->status = status; res->body = QByteArrayLiteral("{\"error\":\"boom\"}"); return true;
        };
        File file;
        file.platform = QStringLiteral("curseforge");
        file.versionId = QStringLiteral("4567");
        Context ctx = defaultContext();
        ctx.curseKey = QStringLiteral("good-key-9876");
        QString error;
        QVERIFY2(!materialize(&file, {}, dir.path(), ctx, &error), qPrintable(item.expected));
        QVERIFY2(error.contains(item.expected), qPrintable(error));
        QVERIFY2(!error.contains(QStringLiteral("good-key-9876")), qPrintable(error));
        QCOMPARE(fake.sent.size(), 1);
        QVERIFY(fake.downloadUrls.isEmpty());
        QCOMPARE(filesUnder(dir.path()), QStringList());
    }
}

void PackNetworkTest::materializeLocalReplacementWithoutKey()
{
    QTemporaryDir dir;
    QTemporaryDir src;
    QVERIFY(dir.isValid() && src.isValid());
    const QByteArray bytes = QByteArrayLiteral("L").repeated(700) + QByteArrayLiteral("manual");
    const QString local = src.filePath(QStringLiteral("manual-mod.jar"));
    putFile(local, bytes);
    {
        File file;
        file.platform = QStringLiteral("curseforge");
        file.versionId = QStringLiteral("4567");
        file.path = QStringLiteral("mods/manual.jar");
        file.sha1 = sha1Hex(bytes);
        file.size = bytes.size();
        QString error;
        QVERIFY2(materialize(&file, local, dir.path(), defaultContext(), &error), qPrintable(error));
        QCOMPARE(file.path, QStringLiteral("mods/manual.jar"));
        QCOMPARE(file.platform, QStringLiteral("curseforge"));
        QCOMPARE(readFile(dir.filePath(QStringLiteral("mods/manual.jar"))), bytes);
        QVERIFY(fake.sent.isEmpty());
        QVERIFY(fake.downloadUrls.isEmpty());
        QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("mods/manual.jar")});
    }
    {
        QTemporaryDir other;
        QVERIFY(other.isValid());
        File file;
        file.platform = QStringLiteral("curseforge");
        file.versionId = QStringLiteral("4567");
        QString error;
        QVERIFY2(materialize(&file, local, other.path(), defaultContext(), &error), qPrintable(error));
        QCOMPARE(file.path, QStringLiteral("mods/manual-mod.jar"));
        QCOMPARE(readFile(other.filePath(QStringLiteral("mods/manual-mod.jar"))), bytes);
    }
}

// ---------------------------------------------------------------- materialize：直链 / FTB / 本地替换

void PackNetworkTest::materializeDirectUrl()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("D").repeated(2500) + QByteArrayLiteral("direct");
    const QString url = QStringLiteral("https://cdn.example.org/files/Example%20Mod-1.2.jar");
    fake.serveDownload(bytes);
    File file;
    file.platform = QStringLiteral("direct");
    file.urls = QStringList{url};
    file.sha256 = sha256Hex(bytes);
    file.size = bytes.size();
    QString error;
    QVERIFY2(materialize(&file, {}, dir.path(), defaultContext(), &error), qPrintable(error));
    QCOMPARE(file.path, QStringLiteral("mods/Example Mod-1.2.jar"));
    QCOMPARE(file.platform, QStringLiteral("direct"));
    QVERIFY(fake.sent.isEmpty());
    QCOMPARE(fake.downloadUrls.size(), 1);
    QCOMPARE(fake.downloadUrls.at(0), QUrl(url));
    QCOMPARE(fake.downloadCaps.at(0), qint64(bytes.size()));
    QCOMPARE(readFile(dir.filePath(QStringLiteral("mods/Example Mod-1.2.jar"))), bytes);
    QCOMPARE(file.sha1, sha1Hex(bytes));
    QCOMPARE(file.sha512, sha512Hex(bytes));
    QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("mods/Example Mod-1.2.jar")});
}

void PackNetworkTest::materializeDirectNameFallbacks()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("N").repeated(500) + QByteArrayLiteral("name");
    {
        const QString root = dir.filePath(QStringLiteral("by-title"));
        QVERIFY(QDir().mkpath(root));
        fake.serveDownload(bytes);
        File file;
        file.platform = QStringLiteral("direct");
        file.urls = QStringList{QStringLiteral("https://cdn.example.org/")};
        file.title = QStringLiteral("我的模组");
        QString error;
        QVERIFY2(materialize(&file, {}, root, defaultContext(), &error), qPrintable(error));
        QCOMPARE(file.path, QStringLiteral("mods/我的模组.jar"));
        QCOMPARE(readFile(root + QStringLiteral("/mods/我的模组.jar")), bytes);
    }
    {
        const QString root = dir.filePath(QStringLiteral("by-ids"));
        QVERIFY(QDir().mkpath(root));
        fake.reset();
        fake.serveDownload(bytes);
        File file;
        file.platform = QStringLiteral("direct");
        file.urls = QStringList{QStringLiteral("https://cdn.example.org/")};
        file.projectId = QStringLiteral("demo");
        file.versionId = QStringLiteral("v2");
        QString error;
        QVERIFY2(materialize(&file, {}, root, defaultContext(), &error), qPrintable(error));
        QCOMPARE(file.path, QStringLiteral("mods/demo-v2.jar"));
    }
    {
        const QString root = dir.filePath(QStringLiteral("by-fallback"));
        QVERIFY(QDir().mkpath(root));
        fake.reset();
        fake.serveDownload(bytes);
        File file;
        file.platform = QStringLiteral("direct");
        file.urls = QStringList{QStringLiteral("https://cdn.example.org/")};
        QString error;
        QVERIFY2(materialize(&file, {}, root, defaultContext(), &error), qPrintable(error));
        QCOMPARE(file.path, QStringLiteral("mods/mod.jar"));
    }
}

void PackNetworkTest::materializeDirectUnsafeUrlsRejected()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    struct Case { File file; };
    QList<File> cases;
    {
        File f;
        f.platform = QStringLiteral("direct");
        f.urls = QStringList{QStringLiteral("http://cdn.example.org/a.jar")};
        cases.append(f);
    }
    {
        File f;
        f.platform = QStringLiteral("direct");
        f.urls = QStringList{QStringLiteral("https://127.0.0.1/a.jar"), QStringLiteral("https://192.168.1.2/a.jar")};
        cases.append(f);
    }
    {
        File f;
        f.platform = QStringLiteral("ftb");
        f.urls = QStringList{QStringLiteral("http://localhost/a.jar")};
        cases.append(f);
    }
    {
        File f;
        f.platform = QString();
        f.urls = QStringList{QStringLiteral("http://10.0.0.2/a.jar")};
        cases.append(f);
    }
    {
        File f;
        f.platform = QStringLiteral("direct");
        f.urls = QStringList{QStringLiteral("https://[::1]/a.jar")};
        f.path = QStringLiteral("mods/a.jar");
        cases.append(f);
    }
    for (const auto &item : cases) {
        fake.reset();
        File file = item;
        QString error;
        QVERIFY2(!materialize(&file, {}, dir.path(), defaultContext(), &error), qPrintable(file.urls.join(QStringLiteral(","))));
        QVERIFY2(error.contains(QStringLiteral("不安全")), qPrintable(error));
        QVERIFY2(fake.downloadUrls.isEmpty(), qPrintable(error));
        QCOMPARE(filesUnder(dir.path()), QStringList());
    }
}

void PackNetworkTest::materializeDirectMixedUrlsUsesSafeOnly()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("G").repeated(600) + QByteArrayLiteral("good");
    fake.serveDownload(bytes);
    File file;
    file.platform = QStringLiteral("direct");
    file.urls = QStringList{QStringLiteral("http://127.0.0.1/bad.jar"), QStringLiteral("https://cdn.example.org/good.jar")};
    file.sha1 = sha1Hex(bytes);
    file.size = bytes.size();
    QString error;
    QVERIFY2(materialize(&file, {}, dir.path(), defaultContext(), &error), qPrintable(error));
    QCOMPARE(file.path, QStringLiteral("mods/good.jar"));
    QCOMPARE(fake.downloadUrls.size(), 1);
    QCOMPARE(fake.downloadUrls.at(0), QUrl(QStringLiteral("https://cdn.example.org/good.jar")));
    QCOMPARE(readFile(dir.filePath(QStringLiteral("mods/good.jar"))), bytes);
}

void PackNetworkTest::materializeFTB()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("F").repeated(1200) + QByteArrayLiteral("ftb");
    {
        const QString root = dir.filePath(QStringLiteral("direct"));
        QVERIFY(QDir().mkpath(root));
        fake.serveDownload(bytes);
        File file;
        file.platform = QStringLiteral("ftb");
        file.urls = QStringList{QStringLiteral("https://cdn.example.org/ftb/mod-1.0.jar")};
        file.sha1 = sha1Hex(bytes);
        file.size = bytes.size();
        file.versionId = QStringLiteral("123456");
        Context ctx = defaultContext();
        ctx.curseKey = QStringLiteral("unused-key");
        QString error;
        QVERIFY2(materialize(&file, {}, root, ctx, &error), qPrintable(error));
        QCOMPARE(file.path, QStringLiteral("mods/mod-1.0.jar"));
        QCOMPARE(file.platform, QStringLiteral("ftb"));
        QVERIFY(fake.sent.isEmpty());
        QCOMPARE(fake.downloadUrls.size(), 1);
        QCOMPARE(fake.downloadUrls.at(0), QUrl(QStringLiteral("https://cdn.example.org/ftb/mod-1.0.jar")));
        QCOMPARE(readFile(root + QStringLiteral("/mods/mod-1.0.jar")), bytes);
    }
    {
        const QString root = dir.filePath(QStringLiteral("curse-id"));
        QVERIFY(QDir().mkpath(root));
        fake.reset();
        const QString cfUrl = QStringLiteral("https://edge.forgecdn.net/files/123456/1/ftb-mod-2.0.jar");
        const QJsonObject cfFile = curseFileObject(QStringLiteral("ftb-mod-2.0.jar"), 123456, 777, bytes, cfUrl);
        QJsonArray data;
        data.append(cfFile);
        const QByteArray body = curseFilesJson(data);
        fake.onSend = [&body](const Request &req, Response *res, QString *) {
            if (req.url.host() == QStringLiteral("api.curseforge.com") && req.url.path() == QStringLiteral("/v1/mods/files")) {
                res->status = 200; res->body = body; return true;
            }
            return false;
        };
        fake.serveDownload(bytes);
        File file;
        file.platform = QStringLiteral("ftb");
        file.versionId = QStringLiteral("123456");
        Context ctx = defaultContext();
        ctx.curseKey = QStringLiteral("ftb-key");
        QString error;
        QVERIFY2(materialize(&file, {}, root, ctx, &error), qPrintable(error));
        QCOMPARE(file.path, QStringLiteral("mods/ftb-mod-2.0.jar"));
        QCOMPARE(file.platform, QStringLiteral("ftb"));
        QCOMPARE(file.projectId, QStringLiteral("777"));
        QCOMPARE(file.versionId, QStringLiteral("123456"));
        QCOMPARE(file.title, QStringLiteral("ftb-mod-2.0.jar 显示名"));
        QCOMPARE(fake.sent.size(), 1);
        QCOMPARE(fake.downloadUrls.size(), 1);
        QCOMPARE(fake.downloadUrls.at(0), QUrl(cfUrl));
        QCOMPARE(readFile(root + QStringLiteral("/mods/ftb-mod-2.0.jar")), bytes);
    }
    {
        const QString root = dir.filePath(QStringLiteral("bad-id"));
        QVERIFY(QDir().mkpath(root));
        fake.reset();
        File file;
        file.platform = QStringLiteral("ftb");
        file.versionId = QStringLiteral("not-a-number");
        QString error;
        QVERIFY(!materialize(&file, {}, root, defaultContext(), &error));
        QVERIFY2(error.contains(QStringLiteral("FTB 文件缺少")), qPrintable(error));
        QVERIFY(fake.sent.isEmpty());
        QVERIFY(fake.downloadUrls.isEmpty());
    }
}

void PackNetworkTest::materializeMissingSourceErrors()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    struct Case { File file; QString expected; };
    QList<Case> cases;
    {
        File f; f.platform = QStringLiteral("modrinth");
        cases.append({f, QStringLiteral("Modrinth 版本 ID")});
    }
    {
        File f; f.platform = QStringLiteral("curseforge");
        cases.append({f, QStringLiteral("CurseForge 文件 ID")});
    }
    {
        File f; f.platform = QStringLiteral("direct"); f.versionId = QStringLiteral("v1");
        cases.append({f, QStringLiteral("缺少下载来源")});
    }
    {
        File f;
        cases.append({f, QStringLiteral("缺少下载来源")});
    }
    {
        File f; f.platform = QStringLiteral("spigot"); f.urls = QStringList{QStringLiteral("https://cdn.example.org/a.jar")};
        cases.append({f, QStringLiteral("不支持的下载平台")});
    }
    for (const auto &item : cases) {
        fake.reset();
        File file = item.file;
        QString error;
        QVERIFY2(!materialize(&file, {}, dir.path(), defaultContext(), &error), qPrintable(item.expected));
        QVERIFY2(error.contains(item.expected), qPrintable(error));
        QVERIFY(fake.sent.isEmpty());
        QVERIFY(fake.downloadUrls.isEmpty());
        QCOMPARE(filesUnder(dir.path()), QStringList());
    }
}

void PackNetworkTest::materializeLocalReplacement()
{
    QTemporaryDir dir;
    QTemporaryDir src;
    QVERIFY(dir.isValid() && src.isValid());
    const QByteArray bytes = QByteArrayLiteral("R").repeated(1800) + QByteArrayLiteral("replacement");
    const QString local = src.filePath(QStringLiteral("custom.jar"));
    putFile(local, bytes);
    {
        File file;
        file.path = QStringLiteral("mods/custom.jar");
        file.title = QStringLiteral("已有标题");
        file.sha1 = sha1Hex(bytes);
        file.size = bytes.size();
        QList<QPair<QString, qint64>> progress;
        Context ctx = defaultContext();
        ctx.progress = [&progress](const QString &message, qint64 done, qint64) { progress.append({message, done}); };
        QString error;
        QVERIFY2(materialize(&file, local, dir.path(), ctx, &error), qPrintable(error));
        QVERIFY(error.isEmpty());
        QCOMPARE(file.path, QStringLiteral("mods/custom.jar"));
        QCOMPARE(file.title, QStringLiteral("已有标题"));
        QCOMPARE(file.sha1, sha1Hex(bytes));
        QCOMPARE(file.sha256, sha256Hex(bytes));
        QCOMPARE(file.sha512, sha512Hex(bytes));
        QCOMPARE(file.size, qint64(bytes.size()));
        QCOMPARE(readFile(dir.filePath(QStringLiteral("mods/custom.jar"))), bytes);
        QVERIFY(fake.sent.isEmpty());
        QVERIFY(fake.downloadUrls.isEmpty());
        QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("mods/custom.jar")});
        QVERIFY(!progress.isEmpty());
    }
    {
        const QString root = dir.filePath(QStringLiteral("second"));
        QVERIFY(QDir().mkpath(root));
        const QString named = src.filePath(QStringLiteral("My Mod 1.2.jar"));
        putFile(named, bytes);
        File file;
        file.title = QStringLiteral("我的手选模组");
        QString error;
        QVERIFY2(materialize(&file, named, root, defaultContext(), &error), qPrintable(error));
        QCOMPARE(file.path, QStringLiteral("mods/My Mod 1.2.jar"));
        QCOMPARE(readFile(root + QStringLiteral("/mods/My Mod 1.2.jar")), bytes);
        QCOMPARE(filesUnder(root), QStringList{QStringLiteral("mods/My Mod 1.2.jar")});
    }
}

void PackNetworkTest::materializeLocalReplacementMismatch()
{
    QTemporaryDir dir;
    QTemporaryDir src;
    QVERIFY(dir.isValid() && src.isValid());
    const QByteArray bytes = QByteArrayLiteral("A").repeated(900) + QByteArrayLiteral("actual");
    const QString local = src.filePath(QStringLiteral("actual.jar"));
    putFile(local, bytes);
    {
        File file;
        file.path = QStringLiteral("mods/x.jar");
        file.sha1 = sha1Hex(QByteArrayLiteral("other-bytes"));
        QString error;
        QVERIFY(!materialize(&file, local, dir.path(), defaultContext(), &error));
        QVERIFY2(error.contains(QStringLiteral("SHA-1 校验失败")), qPrintable(error));
        QCOMPARE(filesUnder(dir.path()), QStringList());
    }
    {
        File file;
        file.path = QStringLiteral("mods/x.jar");
        file.size = bytes.size() + 5;
        QString error;
        QVERIFY(!materialize(&file, local, dir.path(), defaultContext(), &error));
        QVERIFY2(error.contains(QStringLiteral("大小与期望不符")), qPrintable(error));
        QCOMPARE(filesUnder(dir.path()), QStringList());
    }
    {
        File file;
        file.path = QStringLiteral("mods/x.jar");
        QString error;
        QVERIFY(!materialize(&file, src.filePath(QStringLiteral("missing.jar")), dir.path(), defaultContext(), &error));
        QVERIFY2(error.contains(QStringLiteral("无法读取手选文件")), qPrintable(error));
    }
    {
        const QString link = src.filePath(QStringLiteral("link.jar"));
        QVERIFY(QFile::link(local, link));
        if (!QFileInfo(link).isSymLink()) QSKIP("当前平台无法创建符号链接，跳过符号链接子项");
        File file;
        file.path = QStringLiteral("mods/x.jar");
        QString error;
        QVERIFY(!materialize(&file, link, dir.path(), defaultContext(), &error));
        QVERIFY2(error.contains(QStringLiteral("无法读取手选文件")), qPrintable(error));
        QCOMPARE(filesUnder(dir.path()), QStringList());
    }
    {
        const QString empty = src.filePath(QStringLiteral("empty.jar"));
        putFile(empty, QByteArray());
        File file;
        file.path = QStringLiteral("mods/x.jar");
        QString error;
        QVERIFY(!materialize(&file, empty, dir.path(), defaultContext(), &error));
        QVERIFY2(error.contains(QStringLiteral("为空")), qPrintable(error));
        QCOMPARE(filesUnder(dir.path()), QStringList());
    }
    {
        File file;
        file.path = QStringLiteral("mods/x.jar");
        QString error;
        QVERIFY(!materialize(&file, src.path(), dir.path(), defaultContext(), &error));
        QVERIFY2(error.contains(QStringLiteral("无法读取手选文件")), qPrintable(error));
    }
}

void PackNetworkTest::materializeLocalReplacementWithoutKnownHashes()
{
    QTemporaryDir dir;
    QTemporaryDir src;
    QVERIFY(dir.isValid() && src.isValid());
    const QByteArray bytes = QByteArrayLiteral("U").repeated(1100) + QByteArrayLiteral("unknown");
    const QString local = src.filePath(QStringLiteral("unknown.jar"));
    putFile(local, bytes);
    File file;
    file.path = QStringLiteral("mods/raw.jar");
    QString error;
    QVERIFY2(materialize(&file, local, dir.path(), defaultContext(), &error), qPrintable(error));
    QCOMPARE(file.path, QStringLiteral("mods/raw.jar"));
    QCOMPARE(file.sha1, sha1Hex(bytes));
    QCOMPARE(file.sha256, sha256Hex(bytes));
    QCOMPARE(file.sha512, sha512Hex(bytes));
    QCOMPARE(file.size, qint64(bytes.size()));
    QCOMPARE(readFile(dir.filePath(QStringLiteral("mods/raw.jar"))), bytes);
    QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("mods/raw.jar")});
}

// ---------------------------------------------------------------- materialize：备用来源、下载锁定与取消

void PackNetworkTest::materializeAlternateSourceInAutoMode()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("X").repeated(1600) + QByteArrayLiteral("alt");
    const QString cfUrl = QStringLiteral("https://edge.forgecdn.net/files/9/9/alt-mod-2.0.jar");
    const QJsonObject cfFile = curseFileObject(QStringLiteral("alt-mod-2.0.jar"), 999, 888, bytes, cfUrl);
    QJsonArray data;
    data.append(cfFile);
    const QByteArray cfBody = curseFilesJson(data);
    fake.onSend = [&cfBody](const Request &req, Response *res, QString *) {
        if (req.url.host() == QStringLiteral("api.modrinth.com")) {
            res->status = 404; res->body = QByteArrayLiteral("{}"); return true;
        }
        if (req.url.host() == QStringLiteral("api.curseforge.com")) {
            res->status = 200; res->body = cfBody; return true;
        }
        return false;
    };
    fake.serveDownload(bytes);
    File file;
    file.platform = QStringLiteral("modrinth");
    file.versionId = QStringLiteral("gone1234");
    file.alternatePlatform = QStringLiteral("curseforge");
    file.alternateProjectId = QStringLiteral("888");
    file.alternateVersionId = QStringLiteral("999");
    Context ctx = defaultContext();
    ctx.curseKey = QStringLiteral("auto-key");
    QString error;
    QVERIFY2(materialize(&file, {}, dir.path(), ctx, &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(file.path, QStringLiteral("mods/alt-mod-2.0.jar"));
    QCOMPARE(file.platform, QStringLiteral("modrinth"));
    QCOMPARE(file.projectId, QString());
    QCOMPARE(file.versionId, QStringLiteral("gone1234"));
    QCOMPARE(file.alternatePlatform, QStringLiteral("curseforge"));
    QCOMPARE(file.alternateProjectId, QStringLiteral("888"));
    QCOMPARE(file.alternateVersionId, QStringLiteral("999"));
    QCOMPARE(fake.sent.size(), 2);
    QCOMPARE(fake.sent.at(0).url.host(), QStringLiteral("api.modrinth.com"));
    QCOMPARE(fake.sent.at(1).url.host(), QStringLiteral("api.curseforge.com"));
    QCOMPARE(fake.sent.at(1).headers.value(QByteArrayLiteral("x-api-key")), QByteArrayLiteral("auto-key"));
    QCOMPARE(fake.downloadUrls.size(), 1);
    QCOMPARE(fake.downloadUrls.at(0), QUrl(cfUrl));
    QCOMPARE(readFile(dir.filePath(QStringLiteral("mods/alt-mod-2.0.jar"))), bytes);
    QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("mods/alt-mod-2.0.jar")});
}

void PackNetworkTest::materializeAlternateSourceBlockedWhenLocked()
{
    const QByteArray bytes = QByteArrayLiteral("Y").repeated(1000) + QByteArrayLiteral("locked");
    const QString cfUrl = QStringLiteral("https://edge.forgecdn.net/files/9/9/locked.jar");
    const QJsonObject cfFile = curseFileObject(QStringLiteral("locked.jar"), 999, 888, bytes, cfUrl);
    QJsonArray data;
    data.append(cfFile);
    const QByteArray cfBody = curseFilesJson(data);
    auto configure = [&]() {
        fake.reset();
        fake.onSend = [&cfBody](const Request &req, Response *res, QString *) {
            if (req.url.host() == QStringLiteral("api.modrinth.com")) {
                res->status = 404; res->body = QByteArrayLiteral("{}"); return true;
            }
            if (req.url.host() == QStringLiteral("api.curseforge.com")) {
                res->status = 200; res->body = cfBody; return true;
            }
            return false;
        };
        fake.serveDownload(bytes);
    };
    {
        // 仅官方源：主平台 API 属于官方侧允许；备用来源仍不能自动切换。
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        configure();
        File file;
        file.platform = QStringLiteral("modrinth");
        file.versionId = QStringLiteral("gone1234");
        file.alternatePlatform = QStringLiteral("curseforge");
        file.alternateProjectId = QStringLiteral("888");
        file.alternateVersionId = QStringLiteral("999");
        Context ctx = defaultContext();
        ctx.curseKey = QStringLiteral("locked-key");
        ctx.policy = officialOnlyPolicy();
        QString error;
        QVERIFY(!materialize(&file, {}, dir.path(), ctx, &error));
        QVERIFY2(error.contains(QStringLiteral("锁定")), qPrintable(error));
        QVERIFY2(error.contains(QStringLiteral("备用")), qPrintable(error));
        QVERIFY2(error.contains(QStringLiteral("手动")), qPrintable(error));
        QCOMPARE(fake.sent.size(), 1);
        QCOMPARE(fake.sent.at(0).url.host(), QStringLiteral("api.modrinth.com"));
        QVERIFY(fake.downloadUrls.isEmpty());
        QCOMPARE(filesUnder(dir.path()), QStringList());
        QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("mods"))));
    }
    {
        // 仅 BMCLAPI：主平台 API 与备用来源都不自动访问，并提示换源或手动补件。
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        configure();
        File file;
        file.platform = QStringLiteral("modrinth");
        file.projectId = kModrinthProject;
        file.versionId = QStringLiteral("gone1234");
        file.alternatePlatform = QStringLiteral("curseforge");
        file.alternateProjectId = QStringLiteral("888");
        file.alternateVersionId = QStringLiteral("999");
        Context ctx = defaultContext();
        ctx.curseKey = QStringLiteral("locked-key");
        ctx.policy = bmclApiOnlyPolicy();
        QString error;
        QVERIFY(!materialize(&file, {}, dir.path(), ctx, &error));
        QVERIFY2(error.contains(QStringLiteral("锁定")), qPrintable(error));
        QVERIFY2(error.contains(QStringLiteral("BMCLAPI")), qPrintable(error));
        QVERIFY2(error.contains(QStringLiteral("手动")), qPrintable(error));
        QVERIFY2(error.contains(QStringLiteral("官方")), qPrintable(error));
        QVERIFY(fake.sent.isEmpty());
        QVERIFY(fake.downloadUrls.isEmpty());
        QCOMPARE(filesUnder(dir.path()), QStringList());
        QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("mods"))));
    }
}

void PackNetworkTest::materializeAlternateNotUsedWhenPrimarySucceeds()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("P").repeated(1300) + QByteArrayLiteral("primary");
    QJsonArray files;
    files.append(modrinthFile(bytes, QStringLiteral("primary-mod.jar"), QStringLiteral("https://cdn.modrinth.com/primary-mod.jar"), true));
    const QByteArray body = modrinthVersionJson(kModrinthProject, kModrinthVersion, QStringLiteral("Primary 1.0"), files);
    fake.onSend = [&body](const Request &req, Response *res, QString *) {
        if (req.url.host() == QStringLiteral("api.modrinth.com")) { res->status = 200; res->body = body; return true; }
        if (req.url.host() == QStringLiteral("api.curseforge.com")) { res->status = 500; res->body = QByteArrayLiteral("{}"); return true; }
        return false;
    };
    fake.serveDownload(bytes);
    File file;
    file.platform = QStringLiteral("modrinth");
    file.versionId = kModrinthVersion;
    file.alternatePlatform = QStringLiteral("curseforge");
    file.alternateProjectId = QStringLiteral("888");
    file.alternateVersionId = QStringLiteral("999");
    Context ctx = defaultContext();
    ctx.curseKey = QStringLiteral("auto-key");
    QString error;
    QVERIFY2(materialize(&file, {}, dir.path(), ctx, &error), qPrintable(error));
    QCOMPARE(file.path, QStringLiteral("mods/primary-mod.jar"));
    QCOMPARE(fake.sent.size(), 1);
    QCOMPARE(fake.sent.at(0).url.host(), QStringLiteral("api.modrinth.com"));
    QCOMPARE(fake.downloadUrls.size(), 1);
    QCOMPARE(readFile(dir.filePath(QStringLiteral("mods/primary-mod.jar"))), bytes);
}

void PackNetworkTest::materializeBmclLockBlocksAutomaticDownloads()
{
    const QByteArray bytes = QByteArrayLiteral("L").repeated(900) + QByteArrayLiteral("locked-bmcl");
    struct Case { File file; bool withKey; };
    QList<Case> cases;
    {
        File f;
        f.platform = QStringLiteral("modrinth");
        f.projectId = kModrinthProject;
        f.versionId = kModrinthVersion;
        cases.append({f, false});
    }
    {
        File f;
        f.platform = QStringLiteral("curseforge");
        f.projectId = QStringLiteral("888");
        f.versionId = QStringLiteral("999");
        cases.append({f, true});
    }
    {
        File f;
        f.platform = QStringLiteral("direct");
        f.urls = QStringList{QStringLiteral("https://cdn.example.org/locked-direct.jar")};
        f.sha1 = sha1Hex(bytes);
        f.size = bytes.size();
        cases.append({f, false});
    }
    {
        File f;
        f.platform = QStringLiteral("ftb");
        f.versionId = QStringLiteral("999");
        f.urls = QStringList{QStringLiteral("https://cdn.example.org/locked-ftb.jar")};
        cases.append({f, false});
    }
    {
        File f;
        f.platform = QStringLiteral("modrinth");
        f.projectId = kModrinthProject;
        f.versionId = kModrinthVersion;
        f.alternatePlatform = QStringLiteral("curseforge");
        f.alternateProjectId = QStringLiteral("888");
        f.alternateVersionId = QStringLiteral("999");
        cases.append({f, true});
    }
    for (int i = 0; i < cases.size(); ++i) {
        const auto &item = cases.at(i);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        fake.reset();
        fake.onSend = [](const Request &, Response *, QString *) { return false; };
        fake.serveDownload(bytes);
        File file = item.file;
        Context ctx = defaultContext();
        ctx.policy = bmclApiOnlyPolicy();
        if (item.withKey) ctx.curseKey = QStringLiteral("locked-key");
        QString error;
        QVERIFY2(!materialize(&file, {}, dir.path(), ctx, &error), qPrintable(QString::number(i)));
        QVERIFY2(error.contains(QStringLiteral("锁定")), qPrintable(error));
        QVERIFY2(error.contains(QStringLiteral("BMCLAPI")), qPrintable(error));
        QVERIFY2(error.contains(QStringLiteral("手动")), qPrintable(error));
        QVERIFY2(error.contains(QStringLiteral("官方")), qPrintable(error));
        QVERIFY2(!error.contains(QStringLiteral("locked-key")), qPrintable(error));
        // 锁定仅 BMCLAPI 时不发起任何外部请求（包括主平台 API、清单直链与备用来源）。
        QVERIFY(fake.sent.isEmpty());
        QVERIFY(fake.downloadUrls.isEmpty());
        QCOMPARE(filesUnder(dir.path()), QStringList());
        QCOMPARE(file.path, item.file.path);
        QCOMPARE(file.platform, item.file.platform);
        QCOMPARE(file.projectId, item.file.projectId);
        QCOMPARE(file.versionId, item.file.versionId);
        QCOMPARE(file.urls, item.file.urls);
    }
}

void PackNetworkTest::materializeBmclLockAllowsLocalReplacement()
{
    QTemporaryDir dir;
    QTemporaryDir src;
    QVERIFY(dir.isValid() && src.isValid());
    const QByteArray bytes = QByteArrayLiteral("M").repeated(800) + QByteArrayLiteral("manual-locked");
    const QString local = src.filePath(QStringLiteral("manual.jar"));
    putFile(local, bytes);
    fake.onSend = [](const Request &, Response *, QString *) { return false; };
    fake.serveDownload(bytes);
    File file;
    file.platform = QStringLiteral("modrinth");
    file.projectId = kModrinthProject;
    file.versionId = kModrinthVersion;
    file.path = QStringLiteral("mods/manual.jar");
    file.sha1 = sha1Hex(bytes);
    file.size = bytes.size();
    Context ctx = defaultContext();
    ctx.policy = bmclApiOnlyPolicy();
    QString error;
    // 锁定仅 BMCLAPI 时，玩家手选的本地补件始终允许，并照常做哈希与大小校验。
    QVERIFY2(materialize(&file, local, dir.path(), ctx, &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QVERIFY(fake.sent.isEmpty());
    QVERIFY(fake.downloadUrls.isEmpty());
    QCOMPARE(file.path, QStringLiteral("mods/manual.jar"));
    QCOMPARE(file.platform, QStringLiteral("modrinth"));
    QCOMPARE(file.projectId, kModrinthProject);
    QCOMPARE(file.versionId, kModrinthVersion);
    QCOMPARE(readFile(dir.filePath(QStringLiteral("mods/manual.jar"))), bytes);
    QCOMPARE(filesUnder(dir.path()), QStringList{QStringLiteral("mods/manual.jar")});
}

void PackNetworkTest::materializeOfficialLockAllowsPrimaryAndDirect()
{
    // Modrinth 主平台 API 与清单直链属于官方侧外部来源，锁定「仅官方源」时仍可使用。
    const QByteArray bytes = QByteArrayLiteral("O").repeated(1100) + QByteArrayLiteral("official");
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString url = QStringLiteral("https://cdn.modrinth.com/data/AANobbMI/versions/abc12345/official.jar");
        QJsonArray files;
        files.append(modrinthFile(bytes, QStringLiteral("official.jar"), url, true));
        const QByteArray body = modrinthVersionJson(kModrinthProject, kModrinthVersion, QStringLiteral("Official 1.0"), files);
        fake.onSend = [&body](const Request &req, Response *res, QString *) {
            if (req.url == QUrl(QStringLiteral("https://api.modrinth.com/v2/version/abc12345"))) {
                res->status = 200; res->body = body; return true;
            }
            return false;
        };
        fake.serveDownload(bytes);
        File file;
        file.platform = QStringLiteral("modrinth");
        file.projectId = kModrinthProject;
        file.versionId = kModrinthVersion;
        Context ctx = defaultContext();
        ctx.policy = officialOnlyPolicy();
        QString error;
        QVERIFY2(materialize(&file, {}, dir.path(), ctx, &error), qPrintable(error));
        QCOMPARE(fake.sent.size(), 1);
        QCOMPARE(fake.downloadUrls.size(), 1);
        QCOMPARE(file.path, QStringLiteral("mods/official.jar"));
        QCOMPARE(readFile(dir.filePath(QStringLiteral("mods/official.jar"))), bytes);
    }
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        fake.reset();
        fake.serveDownload(bytes);
        File file;
        file.platform = QStringLiteral("direct");
        file.urls = QStringList{QStringLiteral("https://cdn.example.org/official-direct.jar")};
        file.sha256 = sha256Hex(bytes);
        file.size = bytes.size();
        Context ctx = defaultContext();
        ctx.policy = officialOnlyPolicy();
        QString error;
        QVERIFY2(materialize(&file, {}, dir.path(), ctx, &error), qPrintable(error));
        QVERIFY(fake.sent.isEmpty());
        QCOMPARE(fake.downloadUrls.size(), 1);
        QCOMPARE(file.path, QStringLiteral("mods/official-direct.jar"));
        QCOMPARE(readFile(dir.filePath(QStringLiteral("mods/official-direct.jar"))), bytes);
    }
}

void PackNetworkTest::materializeCancel()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("C").repeated(1000) + QByteArrayLiteral("cancel");
    QJsonArray files;
    files.append(modrinthFile(bytes, QStringLiteral("cancel-mod.jar"), QStringLiteral("https://cdn.modrinth.com/cancel-mod.jar"), true));
    const QByteArray body = modrinthVersionJson(kModrinthProject, kModrinthVersion, QStringLiteral("Cancel 1.0"), files);
    {
        fake.onSend = [&body](const Request &, Response *res, QString *) { res->status = 200; res->body = body; return true; };
        fake.serveDownload(bytes);
        Context ctx = defaultContext();
        ctx.cancel->cancel();
        File file;
        file.platform = QStringLiteral("modrinth");
        file.versionId = kModrinthVersion;
        QString error;
        QVERIFY(!materialize(&file, {}, dir.path(), ctx, &error));
        QCOMPARE(error, QStringLiteral("已取消"));
        QVERIFY(fake.sent.isEmpty());
        QVERIFY(fake.downloadUrls.isEmpty());
        QCOMPARE(filesUnder(dir.path()), QStringList());
    }
    {
        fake.reset();
        Context ctx = defaultContext();
        fake.onSend = [&ctx](const Request &, Response *, QString *error) {
            ctx.cancel->cancel();
            if (error) *error = QStringLiteral("已取消");
            return false;
        };
        File file;
        file.platform = QStringLiteral("modrinth");
        file.versionId = kModrinthVersion;
        QString error;
        QVERIFY(!materialize(&file, {}, dir.path(), ctx, &error));
        QCOMPARE(error, QStringLiteral("已取消"));
        QVERIFY(fake.downloadUrls.isEmpty());
        QCOMPARE(filesUnder(dir.path()), QStringList());
    }
    {
        fake.reset();
        Context ctx = defaultContext();
        fake.onSend = [&body](const Request &, Response *res, QString *) { res->status = 200; res->body = body; return true; };
        fake.onDownload = [&ctx](const QUrl &, const QString &partPath, qint64, const DownloadCancelPtr &, const ByteProgress &, qint64 *, QString *error) {
            putFile(partPath, QByteArrayLiteral("half"));
            ctx.cancel->cancel();
            if (error) *error = QStringLiteral("已取消");
            return false;
        };
        File file;
        file.platform = QStringLiteral("modrinth");
        file.versionId = kModrinthVersion;
        QString error;
        QVERIFY(!materialize(&file, {}, dir.path(), ctx, &error));
        QCOMPARE(error, QStringLiteral("已取消"));
        QCOMPARE(fake.downloadUrls.size(), 1);
        QCOMPARE(filesUnder(dir.path()), QStringList());
    }
}

// ---------------------------------------------------------------- identify

const QString kFabricProject = QStringLiteral("P7dR8mSH");
const QString kFabricVersion = QStringLiteral("ver12345");
const QString kFabricUrl = QStringLiteral("https://cdn.modrinth.com/data/P7dR8mSH/versions/ver12345/fabric-api-0.92.jar");
const QString kFabricCfUrl = QStringLiteral("https://edge.forgecdn.net/files/111/222/fabric-api-0.92.jar");

struct IdentifyFixture {
    QByteArray bytes;
    QByteArray modrinthBody;
    QByteArray curseBody;
    QJsonObject curseFile;
};

IdentifyFixture makeIdentifyFixture(const QByteArray &bytes)
{
    IdentifyFixture f;
    f.bytes = bytes;
    QJsonArray files;
    files.append(modrinthFile(bytes, QStringLiteral("fabric-api-0.92.jar"), kFabricUrl, true));
    f.modrinthBody = modrinthVersionJson(kFabricProject, kFabricVersion, QStringLiteral("Fabric API 0.92"), files);
    f.curseFile = curseFileObject(QStringLiteral("fabric-api-0.92.jar"), 111, 222, bytes, kFabricCfUrl);
    f.curseBody = curseFingerprintJson(f.curseFile);
    return f;
}

void PackNetworkTest::identifyModrinthOnly()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("I").repeated(5000) + QByteArrayLiteral("fabric-api");
    const QString modPath = dir.filePath(QStringLiteral("mods/fabric-api.jar"));
    putFile(modPath, bytes);
    const IdentifyFixture fixture = makeIdentifyFixture(bytes);
    fake.onSend = [&fixture](const Request &req, Response *res, QString *) {
        if (req.url.host() == QStringLiteral("api.modrinth.com")) { res->status = 200; res->body = fixture.modrinthBody; return true; }
        if (req.url.host() == QStringLiteral("api.curseforge.com")) { res->status = 500; res->body = QByteArrayLiteral("{}"); return true; }
        return false;
    };
    File file;
    file.path = QStringLiteral("mods/fabric-api.jar");
    QString error;
    QVERIFY2(identify(modPath, &file, defaultContext(), &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(file.path, QStringLiteral("mods/fabric-api.jar"));
    QCOMPARE(file.platform, QStringLiteral("modrinth"));
    QCOMPARE(file.projectId, kFabricProject);
    QCOMPARE(file.versionId, kFabricVersion);
    QCOMPARE(file.title, QStringLiteral("Fabric API 0.92"));
    QCOMPARE(file.sha1, sha1Hex(bytes));
    QCOMPARE(file.sha512, sha512Hex(bytes));
    QCOMPARE(file.sha256, sha256Hex(bytes));
    QCOMPARE(file.size, qint64(bytes.size()));
    QCOMPARE(file.urls, QStringList{kFabricUrl});
    QVERIFY(file.alternatePlatform.isEmpty());
    QVERIFY(file.alternateProjectId.isEmpty());
    QVERIFY(file.alternateVersionId.isEmpty());
    QCOMPARE(fake.sent.size(), 1);
    const auto &request = fake.sent.at(0);
    QCOMPARE(request.method, QByteArrayLiteral("GET"));
    QCOMPARE(request.url.host(), QStringLiteral("api.modrinth.com"));
    QCOMPARE(request.url.path(), QStringLiteral("/v2/version_file/") + sha1Hex(bytes));
    QCOMPARE(QUrlQuery(request.url).queryItemValue(QStringLiteral("algorithm")), QStringLiteral("sha1"));
    QVERIFY(!request.headers.contains(QByteArrayLiteral("x-api-key")));
}

void PackNetworkTest::identifyDualSourceModrinthPrimary()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("J").repeated(4200) + QByteArrayLiteral("dual");
    const QString modPath = dir.filePath(QStringLiteral("mods/fabric-api.jar"));
    putFile(modPath, bytes);
    const IdentifyFixture fixture = makeIdentifyFixture(bytes);
    const QString key = QStringLiteral("cf-key-dual-001");
    fake.onSend = [&fixture](const Request &req, Response *res, QString *) {
        if (req.url.host() == QStringLiteral("api.modrinth.com") && req.method == QByteArrayLiteral("GET")) {
            res->status = 200; res->body = fixture.modrinthBody; return true;
        }
        if (req.url.host() == QStringLiteral("api.curseforge.com") && req.method == QByteArrayLiteral("POST")) {
            res->status = 200; res->body = fixture.curseBody; return true;
        }
        return false;
    };
    File file;
    file.path = QStringLiteral("mods/fabric-api.jar");
    Context ctx = defaultContext();
    ctx.curseKey = key;
    QString error;
    QVERIFY2(identify(modPath, &file, ctx, &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(file.platform, QStringLiteral("modrinth"));
    QCOMPARE(file.projectId, kFabricProject);
    QCOMPARE(file.versionId, kFabricVersion);
    QCOMPARE(file.alternatePlatform, QStringLiteral("curseforge"));
    QCOMPARE(file.alternateProjectId, QStringLiteral("222"));
    QCOMPARE(file.alternateVersionId, QStringLiteral("111"));
    QCOMPARE(file.title, QStringLiteral("Fabric API 0.92"));
    QCOMPARE(fake.sent.size(), 2);
    QCOMPARE(fake.sent.at(0).url.host(), QStringLiteral("api.modrinth.com"));
    QVERIFY(!fake.sent.at(0).headers.contains(QByteArrayLiteral("x-api-key")));
    const auto &curseRequest = fake.sent.at(1);
    QCOMPARE(curseRequest.method, QByteArrayLiteral("POST"));
    QCOMPARE(curseRequest.url, QUrl(QStringLiteral("https://api.curseforge.com/v1/fingerprints")));
    QCOMPARE(curseRequest.headers.value(QByteArrayLiteral("x-api-key")), key.toUtf8());
    const auto posted = QJsonDocument::fromJson(curseRequest.body).object();
    const auto prints = posted.value(QStringLiteral("fingerprints")).toArray();
    QCOMPARE(prints.size(), 1);
    const auto entry = prints.at(0).toObject();
    QCOMPARE(entry.value(QStringLiteral("fingerprint")).toInteger(), qint64(curseFingerprint(bytes)));
    QCOMPARE(entry.value(QStringLiteral("size")).toInteger(), qint64(bytes.size()));
    QVERIFY(!error.contains(key));
}

void PackNetworkTest::identifyDualSourceCursePrimary()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("K").repeated(4200) + QByteArrayLiteral("dual");
    const QString modPath = dir.filePath(QStringLiteral("mods/fabric-api.jar"));
    putFile(modPath, bytes);
    const IdentifyFixture fixture = makeIdentifyFixture(bytes);
    fake.onSend = [&fixture](const Request &req, Response *res, QString *) {
        if (req.url.host() == QStringLiteral("api.modrinth.com")) { res->status = 200; res->body = fixture.modrinthBody; return true; }
        if (req.url.host() == QStringLiteral("api.curseforge.com")) { res->status = 200; res->body = fixture.curseBody; return true; }
        return false;
    };
    File file;
    file.platform = QStringLiteral("curseforge");
    file.path = QStringLiteral("mods/fabric-api.jar");
    Context ctx = defaultContext();
    ctx.curseKey = QStringLiteral("cf-key-curse-primary");
    QString error;
    QVERIFY2(identify(modPath, &file, ctx, &error), qPrintable(error));
    QCOMPARE(file.platform, QStringLiteral("curseforge"));
    QCOMPARE(file.projectId, QStringLiteral("222"));
    QCOMPARE(file.versionId, QStringLiteral("111"));
    QCOMPARE(file.title, QStringLiteral("fabric-api-0.92.jar 显示名"));
    QCOMPARE(file.urls, QStringList{kFabricCfUrl});
    QCOMPARE(file.alternatePlatform, QStringLiteral("modrinth"));
    QCOMPARE(file.alternateProjectId, kFabricProject);
    QCOMPARE(file.alternateVersionId, kFabricVersion);
}

void PackNetworkTest::identifyCurseOnly()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("Q").repeated(3600) + QByteArrayLiteral("curse-only");
    const QString modPath = dir.filePath(QStringLiteral("mods/fabric-api.jar"));
    putFile(modPath, bytes);
    const IdentifyFixture fixture = makeIdentifyFixture(bytes);
    fake.onSend = [&fixture](const Request &req, Response *res, QString *) {
        if (req.url.host() == QStringLiteral("api.modrinth.com")) { res->status = 404; res->body = QByteArrayLiteral("{}"); return true; }
        if (req.url.host() == QStringLiteral("api.curseforge.com")) { res->status = 200; res->body = fixture.curseBody; return true; }
        return false;
    };
    File file;
    file.path = QStringLiteral("mods/fabric-api.jar");
    Context ctx = defaultContext();
    ctx.curseKey = QStringLiteral("cf-key-curse-only");
    QString error;
    QVERIFY2(identify(modPath, &file, ctx, &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(file.platform, QStringLiteral("curseforge"));
    QCOMPARE(file.projectId, QStringLiteral("222"));
    QCOMPARE(file.versionId, QStringLiteral("111"));
    QCOMPARE(file.title, QStringLiteral("fabric-api-0.92.jar 显示名"));
    QCOMPARE(file.urls, QStringList{kFabricCfUrl});
    QVERIFY(file.alternatePlatform.isEmpty());
    QVERIFY(file.alternateProjectId.isEmpty());
    QVERIFY(file.alternateVersionId.isEmpty());
    QCOMPARE(fake.sent.size(), 2);
}

void PackNetworkTest::identifyNotFound()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("Z").repeated(900) + QByteArrayLiteral("unknown");
    const QString modPath = dir.filePath(QStringLiteral("mods/unknown.jar"));
    putFile(modPath, bytes);
    fake.onSend = [](const Request &req, Response *res, QString *) {
        if (req.url.host() == QStringLiteral("api.modrinth.com")) { res->status = 404; res->body = QByteArrayLiteral("{}"); return true; }
        if (req.url.host() == QStringLiteral("api.curseforge.com")) { res->status = 200; res->body = emptyFingerprintJson(); return true; }
        return false;
    };
    File file;
    file.path = QStringLiteral("mods/unknown.jar");
    file.title = QStringLiteral("未知模组");
    Context ctx = defaultContext();
    ctx.curseKey = QStringLiteral("cf-key-notfound");
    QString error;
    QVERIFY(!identify(modPath, &file, ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("未识别该模组")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("手动")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("来源 ID")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("随包保存")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("Modrinth 未找到匹配")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("CurseForge 未找到匹配")), qPrintable(error));
    QVERIFY2(!error.contains(QStringLiteral("cf-key-notfound")), qPrintable(error));
    // 未识别时不得改动任何字段。
    QCOMPARE(file.platform, QString());
    QCOMPARE(file.projectId, QString());
    QCOMPARE(file.versionId, QString());
    QCOMPARE(file.path, QStringLiteral("mods/unknown.jar"));
    QCOMPARE(file.title, QStringLiteral("未知模组"));
    QVERIFY(file.sha1.isEmpty());
    QVERIFY(file.sha256.isEmpty());
    QVERIFY(file.urls.isEmpty());
    QVERIFY(file.alternatePlatform.isEmpty());
    QCOMPARE(fake.sent.size(), 2);
}

void PackNetworkTest::identifyWithoutKeyNotFound()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("W").repeated(800) + QByteArrayLiteral("nokey");
    const QString modPath = dir.filePath(QStringLiteral("mods/nokey.jar"));
    putFile(modPath, bytes);
    fake.onSend = [](const Request &req, Response *res, QString *) {
        if (req.url.host() == QStringLiteral("api.modrinth.com")) { res->status = 404; res->body = QByteArrayLiteral("{}"); return true; }
        return false;
    };
    File file;
    file.path = QStringLiteral("mods/nokey.jar");
    file.title = QStringLiteral("无 Key 模组");
    QString error;
    QVERIFY(!identify(modPath, &file, defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("未配置 CurseForge API Key")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("Modrinth 未找到匹配")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("手动")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("随包保存")), qPrintable(error));
    QCOMPARE(fake.sent.size(), 1);
    QCOMPARE(fake.sent.at(0).url.host(), QStringLiteral("api.modrinth.com"));
    QVERIFY(file.platform.isEmpty());
    QVERIFY(file.projectId.isEmpty());
    QCOMPARE(file.title, QStringLiteral("无 Key 模组"));
}

void PackNetworkTest::identifyNetworkFailure()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("V").repeated(700) + QByteArrayLiteral("netfail");
    const QString modPath = dir.filePath(QStringLiteral("mods/netfail.jar"));
    putFile(modPath, bytes);
    fake.onSend = [](const Request &, Response *, QString *error) {
        if (error) *error = QStringLiteral("网络请求失败：连接被拒绝");
        return false;
    };
    File file;
    file.path = QStringLiteral("mods/netfail.jar");
    file.title = QStringLiteral("网络失败模组");
    QString error;
    QVERIFY(!identify(modPath, &file, defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("Modrinth 查询失败")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("网络请求失败：连接被拒绝")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("手动")), qPrintable(error));
    QCOMPARE(fake.sent.size(), 1);
    QCOMPARE(file.title, QStringLiteral("网络失败模组"));
    QVERIFY(file.platform.isEmpty());
    QVERIFY(file.projectId.isEmpty());
}

void PackNetworkTest::identifyInvalidLocalFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    File file;
    QString error;
    QVERIFY(!identify(dir.filePath(QStringLiteral("mods/missing.jar")), &file, defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("找不到")), qPrintable(error));
    error.clear();
    QVERIFY(!identify(dir.path(), &file, defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("找不到")), qPrintable(error));
    const QString empty = dir.filePath(QStringLiteral("mods/empty.jar"));
    putFile(empty, QByteArray());
    error.clear();
    QVERIFY(!identify(empty, &file, defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("为空")), qPrintable(error));
    const QString real = dir.filePath(QStringLiteral("mods/real.jar"));
    putFile(real, QByteArrayLiteral("real-bytes"));
    const QString link = dir.filePath(QStringLiteral("mods/link.jar"));
    QVERIFY(QFile::link(real, link));
    if (!QFileInfo(link).isSymLink()) QSKIP("当前平台无法创建符号链接，跳过符号链接子项");
    error.clear();
    QVERIFY(!identify(link, &file, defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("找不到")), qPrintable(error));
    error.clear();
    QVERIFY(!identify(real, nullptr, defaultContext(), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(fake.sent.isEmpty());
}

void PackNetworkTest::identifyModrinthHashMismatch()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("H").repeated(1000) + QByteArrayLiteral("local");
    const QByteArray otherBytes = QByteArrayLiteral("O").repeated(1000) + QByteArrayLiteral("other");
    const QString modPath = dir.filePath(QStringLiteral("mods/local.jar"));
    putFile(modPath, bytes);
    QJsonArray files;
    files.append(modrinthFile(otherBytes, QStringLiteral("local.jar"), kFabricUrl, true));
    const QByteArray body = modrinthVersionJson(kFabricProject, kFabricVersion, QStringLiteral("Wrong Mod"), files);
    fake.onSend = [&body](const Request &req, Response *res, QString *) {
        if (req.url.host() == QStringLiteral("api.modrinth.com")) { res->status = 200; res->body = body; return true; }
        return false;
    };
    File file;
    file.path = QStringLiteral("mods/local.jar");
    file.title = QStringLiteral("保留标题");
    QString error;
    QVERIFY(!identify(modPath, &file, defaultContext(), &error));
    QVERIFY2(error.contains(QStringLiteral("Modrinth 查询失败")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("SHA-1 不一致")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("手动")), qPrintable(error));
    QCOMPARE(fake.sent.size(), 1);
    QVERIFY(file.platform.isEmpty());
    QCOMPARE(file.title, QStringLiteral("保留标题"));
    QVERIFY(file.sha1.isEmpty());
}

void PackNetworkTest::identifyBlockedWhenLockedToBmclApi()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("I").repeated(600) + QByteArrayLiteral("locked-identify");
    const QString modPath = dir.filePath(QStringLiteral("mods/locked.jar"));
    putFile(modPath, bytes);
    fake.onSend = [](const Request &, Response *, QString *) { return false; };
    File file;
    file.path = QStringLiteral("mods/locked.jar");
    file.title = QStringLiteral("锁定模组");
    Context ctx = defaultContext();
    ctx.policy = bmclApiOnlyPolicy();
    ctx.curseKey = QStringLiteral("locked-identify-key");
    QString error;
    QVERIFY(!identify(modPath, &file, ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("锁定")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("BMCLAPI")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("手动")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("来源 ID")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("随包保存")), qPrintable(error));
    QVERIFY2(!error.contains(QStringLiteral("locked-identify-key")), qPrintable(error));
    // 锁定仅 BMCLAPI 时不访问任何外部 API，也不得改动 File。
    QVERIFY(fake.sent.isEmpty());
    QCOMPARE(file.path, QStringLiteral("mods/locked.jar"));
    QCOMPARE(file.platform, QString());
    QCOMPARE(file.projectId, QString());
    QCOMPARE(file.versionId, QString());
    QCOMPARE(file.title, QStringLiteral("锁定模组"));
    QVERIFY(file.sha1.isEmpty());
    QVERIFY(file.urls.isEmpty());
}

void PackNetworkTest::identifyAllowedWhenLockedToOfficial()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bytes = QByteArrayLiteral("O").repeated(900) + QByteArrayLiteral("official-identify");
    const QString modPath = dir.filePath(QStringLiteral("mods/official.jar"));
    putFile(modPath, bytes);
    const IdentifyFixture fixture = makeIdentifyFixture(bytes);
    fake.onSend = [&fixture](const Request &req, Response *res, QString *) {
        if (req.url.host() == QStringLiteral("api.modrinth.com")) { res->status = 200; res->body = fixture.modrinthBody; return true; }
        if (req.url.host() == QStringLiteral("api.curseforge.com")) { res->status = 200; res->body = fixture.curseBody; return true; }
        return false;
    };
    File file;
    file.path = QStringLiteral("mods/official.jar");
    Context ctx = defaultContext();
    ctx.policy = officialOnlyPolicy();
    ctx.curseKey = QStringLiteral("official-identify-key");
    QString error;
    QVERIFY2(identify(modPath, &file, ctx, &error), qPrintable(error));
    QCOMPARE(file.platform, QStringLiteral("modrinth"));
    QCOMPARE(file.projectId, kFabricProject);
    QCOMPARE(file.versionId, kFabricVersion);
    QCOMPARE(fake.sent.size(), 2);
    QCOMPARE(fake.sent.at(0).url.host(), QStringLiteral("api.modrinth.com"));
    QCOMPARE(fake.sent.at(1).url.host(), QStringLiteral("api.curseforge.com"));
    QCOMPARE(fake.sent.at(1).headers.value(QByteArrayLiteral("x-api-key")), QByteArrayLiteral("official-identify-key"));
}

QTEST_GUILESS_MAIN(PackNetworkTest)
#include "tst_packnetwork.moc"

