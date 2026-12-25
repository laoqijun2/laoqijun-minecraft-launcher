#include "install.h"

#include "download.h"
#include "downloadsupport.h"
#include "forgeinstall.h"
#include "instances.h"
#include "neoforgeinstall.h"
#include "neoforgemeta.h"
#include "readiness.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <algorithm>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QElapsedTimer>
#include <QScopeGuard>
#include <QSharedPointer>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>
#include <zlib.h>

namespace {

QByteArray digest(const QByteArray &data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex();
}

void writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("测试文件写入失败");
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

void put32(QByteArray &out, quint32 value)
{
    for (int shift = 0; shift < 32; shift += 8) out.append(char((value >> shift) & 0xff));
}

void put16(QByteArray &out, quint16 value)
{
    for (int shift = 0; shift < 16; shift += 8) out.append(char((value >> shift) & 0xff));
}

// 测试用的最小 stored zip：构造带 install_profile.json / version.json 的假 NeoForge 安装器。
QByteArray storedZip(const QVector<QPair<QByteArray, QByteArray>> &entries)
{
    struct Record {
        QByteArray name;
        quint32 crc;
        quint32 size;
        quint32 offset;
    };
    QVector<Record> records;
    QByteArray out;
    for (const auto &entry : entries) {
        Record record;
        record.name = entry.first;
        record.size = quint32(entry.second.size());
        record.crc = quint32(crc32(0, reinterpret_cast<const Bytef *>(entry.second.constData()),
                                  uInt(entry.second.size())));
        record.offset = quint32(out.size());
        put32(out, 0x04034b50);
        put16(out, 20);
        put16(out, 0);
        put16(out, 0);
        put16(out, 0);
        put16(out, 0);
        put32(out, record.crc);
        put32(out, record.size);
        put32(out, record.size);
        put16(out, quint16(record.name.size()));
        put16(out, 0);
        out.append(record.name);
        out.append(entry.second);
        records.append(record);
    }
    const quint32 centralOffset = quint32(out.size());
    for (const auto &record : records) {
        put32(out, 0x02014b50);
        put16(out, 20);
        put16(out, 20);
        put16(out, 0);
        put16(out, 0);
        put16(out, 0);
        put16(out, 0);
        put32(out, record.crc);
        put32(out, record.size);
        put32(out, record.size);
        put16(out, quint16(record.name.size()));
        put16(out, 0);
        put16(out, 0);
        put16(out, 0);
        put16(out, 0);
        put32(out, 0);
        put32(out, record.offset);
        out.append(record.name);
    }
    const quint32 centralSize = quint32(out.size()) - centralOffset;
    put32(out, 0x06054b50);
    put16(out, 0);
    put16(out, 0);
    put16(out, quint16(records.size()));
    put16(out, quint16(records.size()));
    put32(out, centralSize);
    put32(out, centralOffset);
    put16(out, 0);
    return out;
}

QByteArray catalogFixture(const QString &name)
{
    static const QString anchor = QFINDTESTDATA("fixtures/catalog/version_manifest_v2.json");
    QFile file(QFileInfo(anchor).absolutePath() + '/' + name);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

// 模拟上次中断时随 .part 一起落盘的续传状态（工单 10 的 sidecar 格式）。
void writeResumeMeta(const QString &target, const QByteArray &validator, qint64 totalSize)
{
    const QJsonObject object{{QStringLiteral("schema"), 1},
                             {QStringLiteral("validator"), QString::fromUtf8(validator)},
                             {QStringLiteral("totalSize"), totalSize}};
    writeFile(target + QStringLiteral(".part.meta"),
              QJsonDocument(object).toJson(QJsonDocument::Compact));
}

QJsonObject downloadEntry(const QUrl &url, const QByteArray &content, const QString &path = {})
{
    QJsonObject object{{"url", url.toString()},
                       {"sha1", QString::fromLatin1(digest(content))},
                       {"size", content.size()}};
    if (!path.isEmpty()) object.insert(QStringLiteral("path"), path);
    return object;
}

class FakeNet {
public:
    QHash<QString, QByteArray> bodies;  // 完整 url -> 内容
    mutable QHash<QString, int> downloadFailTimes;      // 完整 url -> 前几次失败的次数
    mutable QHash<QString, QString> downloadFailError;  // 完整 url -> 失败时的错误文本
    mutable QHash<QString, int> downloadCorruptTimes;   // 完整 url -> 前几次返回损坏内容的次数
    mutable QHash<QString, int> downloadAttempts;
    mutable QStringList downloadUrls;
    mutable QVector<DownloadResume> downloadResumes;    // 每次下载请求带的断点条件
    mutable QHash<QString, QByteArray> downloadEtags;   // 完整 url -> 内容标识
    bool supportsRanges = true;
    mutable QStringList jsonUrls;
    mutable int jsonRequests = 0;
    mutable int downloadRequests = 0;
    // 并发与时序观测：默认 0 延迟不影响既有用例；用于验证元数据并行与 Java/游戏重叠。
    int jsonDelayMs = 0;
    mutable int jsonInFlight = 0;
    mutable int jsonMaxInFlight = 0;
    int downloadDelayMs = 0;
    mutable int downloadInFlight = 0;
    mutable int downloadMaxInFlight = 0;
    mutable int gameDownloadInFlight = 0;
    mutable int javaDownloadInFlight = 0;
    mutable int maxOverlappedGameAndJava = 0;
    QStringList failed;

    CatalogFetch catalogFetch() const
    {
        return [this](const QUrl &url, QByteArray *body, QString *error) {
            {
                QMutexLocker lock(mutex.data());
                ++jsonRequests;
                ++jsonInFlight;
                jsonMaxInFlight = qMax(jsonMaxInFlight, jsonInFlight);
                jsonUrls << url.toString();
            }
            const auto leave = qScopeGuard([this] {
                QMutexLocker lock(mutex.data());
                --jsonInFlight;
            });
            if (jsonDelayMs > 0) {
                const auto cancel = currentMetadataCancel();
                for (int waited = 0; waited < jsonDelayMs; waited += 5) {
                    if (cancel && cancel->isCancelled()) {
                        *error = QStringLiteral("已取消");
                        return false;
                    }
                    QThread::msleep(static_cast<unsigned long>(qMin(5, jsonDelayMs - waited)));
                }
            }
            QMutexLocker lock(mutex.data());
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            *body = bodies.value(url.toString());
            return true;
        };
    }

    DownloadFetch downloadFetch() const
    {
        return [this](const QUrl &url, const DownloadResume &resume, DownloadResponse *response,
                      QString *error) {
            const auto key = url.toString();
            const bool javaUrl = key.contains(QStringLiteral("objects/java"))
                || key.contains(QStringLiteral("objects/release"));
            // 运行时清单取数同样走 DownloadFetch：不计入慢速文件下载延迟。
            const bool metadataFetch = key.contains(QStringLiteral("manifest.json"))
                || key.contains(QStringLiteral("/products/java-runtime/"));
            {
                QMutexLocker lock(mutex.data());
                ++downloadRequests;
                ++downloadInFlight;
                downloadMaxInFlight = qMax(downloadMaxInFlight, downloadInFlight);
                if (javaUrl) ++javaDownloadInFlight;
                else ++gameDownloadInFlight;
                if (gameDownloadInFlight > 0 && javaDownloadInFlight > 0)
                    maxOverlappedGameAndJava = qMax(maxOverlappedGameAndJava,
                                                    qMin(gameDownloadInFlight,
                                                         javaDownloadInFlight));
                downloadUrls << key;
                ++downloadAttempts[key];
                downloadResumes.append(resume);
            }
            const auto leave = qScopeGuard([this, javaUrl] {
                QMutexLocker lock(mutex.data());
                --downloadInFlight;
                if (javaUrl) --javaDownloadInFlight;
                else --gameDownloadInFlight;
            });
            // 可取消的延迟：取消令牌置位后 5 ms 内中止，模拟真实取数 abort 在途请求。
            if (downloadDelayMs > 0 && !metadataFetch) {
                for (int waited = 0; waited < downloadDelayMs; waited += 5) {
                    if (resume.cancel && resume.cancel->isCancelled()) {
                        *error = QStringLiteral("已取消");
                        response->cancelled = true;
                        return false;
                    }
                    QThread::msleep(static_cast<unsigned long>(qMin(5, downloadDelayMs - waited)));
                }
            }
            QMutexLocker lock(mutex.data());
            const int failures = downloadFailTimes.value(key);
            if (failures > 0) {
                downloadFailTimes[key] = failures - 1;
                *error = downloadFailError.value(key, QStringLiteral("模拟网络超时"));
                return false;
            }
            if (!bodies.contains(key) || failed.contains(key)) {
                *error = QStringLiteral("HTTP 404：%1").arg(key);
                return false;
            }
            auto content = bodies.value(key);
            const int corrupt = downloadCorruptTimes.value(key);
            if (corrupt > 0) {
                downloadCorruptTimes[key] = corrupt - 1;
                content = QByteArray(content.size(), 'z');
            }
            const auto etag = downloadEtags.value(key);
            const auto offset = resume.offset;
            if (offset > 0) {
                // 内容标识对不上时按真实服务端的 If-Range 语义返回完整内容。
                if (!resume.validator.isEmpty() && resume.validator != etag) {
                    response->body = content;
                    response->partial = false;
                    response->validator = etag;
                    response->totalSize = content.size();
                    return true;
                }
                if (!supportsRanges) {
                    response->body = content;
                    response->partial = false;
                    response->validator = etag;
                    response->totalSize = content.size();
                    return true;
                }
                if (offset >= content.size()) {
                    *error = QStringLiteral("HTTP 416");
                    return false;
                }
                response->body = content.mid(offset);
                response->partial = true;
            } else {
                response->body = content;
                response->partial = false;
            }
            response->validator = etag;
            response->totalSize = content.size();
            return true;
        };
    }

    int count() const { return jsonRequests + downloadRequests; }

private:
    QSharedPointer<QMutex> mutex = QSharedPointer<QMutex>::create();
};

struct Sample {
    QTemporaryDir temp;
    QString installRoot = temp.filePath("managed");
    QString reuseRoot = temp.filePath("existing");
    QString javaRoot = temp.filePath("java");
    QByteArray versionBody;
    QByteArray indexBody;
    QByteArray client = "client jar bytes";
    QByteArray library = "library jar bytes";
    QByteArray natives = "natives jar bytes";
    QByteArray legacyNatives = "legacy natives bytes";
    QByteArray logging = "<configuration/>";
    QByteArray assetA = "alpha asset";
    QByteArray assetB = "beta asset";
    QJsonObject javaAll;
    QByteArray javaManifest;
    QByteArray javaRelease = "JAVA_VERSION=\"17.0.21.1\"\nOS_ARCH=\"amd64\"\n";
    QByteArray javaBinary = "#!/bin/sh\necho java\n";

    CatalogVersion version;
    QString projectUrl;

    Sample()
    {
        projectUrl = QStringLiteral(
            "https://piston-meta.mojang.com/v1/packages/aaaa/1.20.1.json");
        const QString assetIndexUrl = QStringLiteral(
            "https://piston-meta.mojang.com/v1/packages/bbbb/5.json");
        const QString clientUrl = QStringLiteral(
            "https://piston-data.mojang.com/v1/objects/cccc/client.jar");
        const QString libraryUrl = QStringLiteral(
            "https://libraries.minecraft.net/com/example/example/1.0/example-1.0.jar");
        const QString nativesUrl = QStringLiteral(
            "https://libraries.minecraft.net/com/example/example/1.0/example-1.0-natives-linux.jar");
        const QString legacyUrl = QStringLiteral(
            "https://libraries.minecraft.net/com/example/legacy/1.0/legacy-1.0-natives-linux.jar");
        const QString loggingUrl = QStringLiteral(
            "https://piston-data.mojang.com/v1/objects/dddd/client-1.12.xml");
        const QString assetUrlA = QStringLiteral("https://resources.download.minecraft.net/")
            + QString::fromLatin1(digest(assetA).left(2)) + QLatin1Char('/')
            + QString::fromLatin1(digest(assetA));
        const QString assetUrlB = QStringLiteral("https://resources.download.minecraft.net/")
            + QString::fromLatin1(digest(assetB).left(2)) + QLatin1Char('/')
            + QString::fromLatin1(digest(assetB));
        const auto hashA = QString::fromLatin1(digest(assetA));
        const auto hashB = QString::fromLatin1(digest(assetB));

        QJsonObject objects{
            {"music/a.ogg", QJsonObject{{"hash", hashA}, {"size", assetA.size()}}},
            {"sound/a.ogg", QJsonObject{{"hash", hashA}, {"size", assetA.size()}}},
            {"text/b.txt", QJsonObject{{"hash", hashB}, {"size", assetB.size()}}}};
        indexBody = QJsonDocument(QJsonObject{{"objects", objects}}).toJson();

        const auto operatingSystem = mcmeta::platformName();
        QJsonArray libraries;
        {
            QJsonObject libraryObject;
            libraryObject.insert(QStringLiteral("name"), QStringLiteral("com.example:example:1.0"));
            libraryObject.insert(QStringLiteral("downloads"),
                           QJsonObject{{"artifact",
                               downloadEntry(QUrl(libraryUrl), library,
                                             "com/example/example/1.0/example-1.0.jar")}});
            libraries.append(libraryObject);
        }
        {
            QJsonObject libraryObject;
            libraryObject.insert(QStringLiteral("name"), QStringLiteral("com.example:mac-only:1.0"));
            libraryObject.insert(QStringLiteral("downloads"),
                           QJsonObject{{"artifact",
                               downloadEntry(QUrl(QStringLiteral("https://example.invalid/mac.jar")),
                                             "mac", "com/example/mac/1.0/mac-1.0.jar")}});
            libraryObject.insert(QStringLiteral("rules"),
                           QJsonArray{QJsonObject{{"action", "allow"},
                                                  {"os", QJsonObject{{"name", "osx"}}}}});
            libraries.append(libraryObject);
        }
        {
            QJsonObject libraryObject;
            libraryObject.insert(QStringLiteral("name"),
                           QStringLiteral("com.example:example-natives:1.0:natives-")
                               + operatingSystem);
            libraryObject.insert(QStringLiteral("downloads"),
                           QJsonObject{{"artifact",
                               downloadEntry(QUrl(nativesUrl), natives,
                                             "com/example/example/1.0/example-1.0-natives-"
                                                 + operatingSystem + ".jar")}});
            libraryObject.insert(QStringLiteral("rules"),
                           QJsonArray{QJsonObject{{"action", "allow"},
                                                  {"os", QJsonObject{{"name", operatingSystem}}}}});
            libraries.append(libraryObject);
        }
        {
            QJsonObject libraryObject;
            libraryObject.insert(QStringLiteral("name"), QStringLiteral("com.example:legacy:1.0"));
            libraryObject.insert(
                QStringLiteral("downloads"),
                QJsonObject{{"classifiers",
                             QJsonObject{{"natives-" + operatingSystem,
                                 downloadEntry(QUrl(legacyUrl), legacyNatives,
                                               "com/example/legacy/1.0/legacy-1.0-natives-"
                                                   + operatingSystem + ".jar")}}}});
            libraryObject.insert(QStringLiteral("natives"),
                           QJsonObject{{operatingSystem, "natives-" + operatingSystem}});
            libraries.append(libraryObject);
        }

        const QJsonObject versionJson{
            {"id", "1.20.1"},
            {"type", "release"},
            {"mainClass", "net.minecraft.client.main.Main"},
            {"arguments", QJsonObject{{"game", QJsonArray{}}, {"jvm", QJsonArray{}}}},
            {"javaVersion", QJsonObject{{"majorVersion", 17},
                                        {"component", "java-runtime-gamma"}}},
            {"downloads", QJsonObject{{"client", downloadEntry(QUrl(clientUrl), client)}}},
            {"libraries", libraries},
            {"assetIndex", QJsonObject{{"id", "5"},
                                       {"sha1", QString::fromLatin1(digest(indexBody))},
                                       {"size", indexBody.size()},
                                       {"url", assetIndexUrl}}},
            {"logging", QJsonObject{{"client", QJsonObject{{"file",
                QJsonObject{{"id", "client-1.12.xml"},
                            {"sha1", QString::fromLatin1(digest(logging))},
                            {"size", logging.size()},
                            {"url", loggingUrl}}}}}}}};
        versionBody = QJsonDocument(versionJson).toJson();

        version.id = QStringLiteral("1.20.1");
        version.type = QStringLiteral("release");
        version.url = QUrl(projectUrl);
        version.sha1 = QString::fromLatin1(digest(versionBody));

        const auto platformKey =
            javaPlatformKey(mcmeta::platformName(), mcmeta::nativeArchitecture());
        const QString manifestUrl =
            QStringLiteral("https://piston-meta.mojang.com/v1/packages/eeee/manifest.json");
        const QJsonObject runtimeFiles{
            {"bin", QJsonObject{{"type", "directory"}}},
            {"bin/java", QJsonObject{{"type", "file"}, {"executable", true},
                {"downloads", QJsonObject{{"raw",
                    downloadEntry(QUrl(QStringLiteral("https://piston-data.mojang.com/v1/objects/java")),
                                  javaBinary)}}}}},
            {"release", QJsonObject{{"type", "file"},
                {"downloads", QJsonObject{{"raw",
                    downloadEntry(QUrl(QStringLiteral("https://piston-data.mojang.com/v1/objects/release")),
                                  javaRelease)}}}}}};
        javaManifest = QJsonDocument(QJsonObject{{"files", runtimeFiles}}).toJson();
        javaAll = QJsonObject{{platformKey,
            QJsonObject{{"java-runtime-gamma",
                QJsonArray{QJsonObject{
                    {"version", QJsonObject{{"name", "17.0.21.1-1"}}},
                    {"manifest", QJsonObject{{"url", manifestUrl},
                                             {"sha1", QString::fromLatin1(digest(javaManifest))},
                                             {"size", javaManifest.size()}}},
                    {"availability", QJsonObject{{"progress", 100}}}}}}}}};

        auto &bodies = network.bodies;
        bodies.insert(projectUrl, versionBody);
        bodies.insert(assetIndexUrl, indexBody);
        bodies.insert(clientUrl, client);
        bodies.insert(libraryUrl, library);
        bodies.insert(nativesUrl, natives);
        bodies.insert(legacyUrl, legacyNatives);
        bodies.insert(loggingUrl, logging);
        bodies.insert(assetUrlA, assetA);
        bodies.insert(assetUrlB, assetB);
        bodies.insert(manifestUrl, javaManifest);
        bodies.insert(QStringLiteral("https://piston-data.mojang.com/v1/objects/java"), javaBinary);
        bodies.insert(QStringLiteral("https://piston-data.mojang.com/v1/objects/release"),
                      javaRelease);
        bodies.insert(javaRuntimesUrl(), QJsonDocument(javaAll).toJson());
    }

    // 把版本描述改成 1.12.2 这类旧格式：minecraftArguments、classifiers 原生库、
    // 可选地去掉 javaVersion 声明（2013 年的 18 个版本没有该声明）。
    void makeLegacy(bool withoutJava)
    {
        auto data = QJsonDocument::fromJson(versionBody).object();
        data.remove(QStringLiteral("arguments"));
        data.remove(QStringLiteral("javaVersion"));
        data.insert(QStringLiteral("minecraftArguments"),
                    QStringLiteral("--username ${auth_player_name} --gameDir ${game_directory} "
                                   "--assetsDir ${assets_root} --assetIndex ${assets_index_name}"));
        if (!withoutJava)
            data.insert(QStringLiteral("javaVersion"),
                        QJsonObject{{"component", "jre-legacy"}, {"majorVersion", 8}});
        // 额外一个带 ${arch} 的旧式原生库，验证 classifier 展开。
        auto libraries = data.value(QStringLiteral("libraries")).toArray();
        libraries.append(QJsonObject{
            {"name", "com.example:arch-natives:1.0"},
            {"natives", QJsonObject{{"linux", "natives-linux-${arch}"},
                                    {"osx", "natives-osx"},
                                    {"windows", "natives-windows-${arch}"}}},
            {"downloads", QJsonObject{{"classifiers", QJsonObject{
                {"natives-linux-64",
                 downloadEntry(QUrl(QStringLiteral("https://example.invalid/arch-natives.jar")),
                               "arch natives", "com/example/arch-natives/1.0/"
                                               "arch-natives-1.0-natives-linux-64.jar")}}}}}});
        data.insert(QStringLiteral("libraries"), libraries);
        versionBody = QJsonDocument(data).toJson();
        version.sha1 = QString::fromLatin1(digest(versionBody));
        network.bodies.insert(projectUrl, versionBody);
        network.bodies.insert(QStringLiteral("https://example.invalid/arch-natives.jar"),
                              "arch natives");
    }

    // 官方远古 Alpha / Beta 描述的等价形状：launchwrapper 主类、精简旧参数、
    // pre-1.6 资源索引与 Java 8 声明。用于验证安装与运行时缺项路径。
    void makeAlphaBeta(const QString &id, const QString &type)
    {
        auto data = QJsonDocument::fromJson(versionBody).object();
        data.remove(QStringLiteral("arguments"));
        data.remove(QStringLiteral("logging"));
        data.insert(QStringLiteral("id"), id);
        data.insert(QStringLiteral("type"), type);
        data.insert(QStringLiteral("assets"), QStringLiteral("pre-1.6"));
        data.insert(QStringLiteral("mainClass"),
                    QStringLiteral("net.minecraft.launchwrapper.Launch"));
        data.insert(QStringLiteral("minecraftArguments"),
                    QStringLiteral("${auth_player_name} ${auth_session} --gameDir "
                                   "${game_directory} --assetsDir ${game_assets}"));
        data.insert(QStringLiteral("javaVersion"),
                    QJsonObject{{"component", "jre-legacy"}, {"majorVersion", 8}});
        versionBody = QJsonDocument(data).toJson();
        version.id = id;
        version.type = type;
        version.sha1 = QString::fromLatin1(digest(versionBody));
        network.bodies.insert(projectUrl, versionBody);
    }

    FakeNet network;

    InstallRequest request(bool java = false) const
    {
        InstallRequest request;
        request.version = version;
        request.cache = CatalogCache{temp.filePath("catalog")};
        request.fetch = network.catalogFetch();
        request.download = network.downloadFetch();
        request.gameRoot = installRoot;
        request.javaRoot = javaRoot;
        request.installJava = java;
        return request;
    }

    void makeSystemJava(const QString &version) const
    {
        const auto executable = temp.filePath("system-jdk/bin/java");
        writeFile(executable, "#!/bin/sh\n");
        QFile::setPermissions(executable, QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        writeFile(temp.filePath("system-jdk/release"),
                  QStringLiteral("JAVA_VERSION=\"%1\"\nOS_ARCH=\"%2\"\n")
                      .arg(version, mcmeta::nativeArchitecture())
                      .toUtf8());
    }

    // 旧格式的 classifiers-only 依赖库没有 artifact 路径，检查流程会如实报缺项。
    // 验证「安装清单 → 可启动实例」时用与真实 1.20.1 相同的现代描述。
    void dropLegacyLibrary()
    {
        auto root = QJsonDocument::fromJson(versionBody).object();
        QJsonArray kept;
        for (const auto &entry : root.value(QStringLiteral("libraries")).toArray()) {
            if (entry.toObject().value(QStringLiteral("name")).toString()
                == QStringLiteral("com.example:legacy:1.0"))
                continue;
            kept.append(entry);
        }
        root.insert(QStringLiteral("libraries"), kept);
        versionBody = QJsonDocument(root).toJson();
        version.sha1 = QString::fromLatin1(digest(versionBody));
        network.bodies.insert(
            QStringLiteral("https://piston-meta.mojang.com/v1/packages/aaaa/1.20.1.json"),
            versionBody);
    }

    // 把官方地址的响应也复制到 BMCLAPI 地址，用来验证锁定 BMCLAPI 时的真实目的地。
    void mirrorAllBodies()
    {
        const auto copy = network.bodies;
        for (auto it = copy.constBegin(); it != copy.constEnd(); ++it) {
            const auto mirror = sourceUrl(QUrl(it.key()), DownloadSource::BmclApi);
            if (mirror != QUrl(it.key()))
                network.bodies.insert(mirror.toString(), it.value());
        }
    }
};

InstallResult run(const InstallRequest &request)
{
    auto future = installVersion(request);
    future.waitForFinished();
    return future.result();
}

QString managedFile(const Sample &sample, const QString &relative)
{
    return sample.installRoot + QLatin1Char('/') + relative;
}

} // namespace

RuntimeEnvironment simulatedArm64(TranslationSupport translation)
{
    RuntimeEnvironment environment;
    environment.capabilities = platformCapabilities(QStringLiteral("linux"), QStringLiteral("arm64"));
    environment.capabilities.translation = translation;
    environment.capabilities.translationDetail = translation == TranslationSupport::Supported
        ? QStringLiteral("测试注入：系统支持 x64 转译")
        : QStringLiteral("Linux ARM64 没有系统级 x64 转译");
    return environment;
}

NativeFallbackArtifact compatArtifact(const QString &family, const QString &path,
                                      const QByteArray &bytes)
{
    NativeFallbackArtifact fallback;
    fallback.family = family;
    fallback.classifier = QStringLiteral("natives-linux-arm64");
    fallback.relativePath = path;
    fallback.url = QUrl(QStringLiteral("https://repo1.maven.org/maven2/") + path);
    fallback.sha1 = QString::fromLatin1(
        QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
    fallback.size = bytes.size();
    fallback.source = QStringLiteral("test");
    return fallback;
}

void writeArm64SystemJava(const QString &directory, const QString &version)
{
    const auto executable = directory + QStringLiteral("/bin/java");
    writeFile(executable, "#!/bin/sh\n");
    QFile::setPermissions(executable, QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    writeFile(directory + QStringLiteral("/release"),
              QStringLiteral("JAVA_VERSION=\"%1\"\nOS_ARCH=\"aarch64\"\n").arg(version).toUtf8());
}


class TestInstall : public QObject {
    Q_OBJECT

private slots:
    void buildsPlanFromVersionDescription()
    {
        Sample sample;
        InstallPlan plan;
        QString error;
        QVERIFY2(buildInstallPlan(sample.version, sample.network.catalogFetch(),
                                  CatalogCache{sample.temp.filePath("catalog")},
                                  DownloadSource::Official, sample.installRoot, {}, &plan, &error),
                 qPrintable(error));
        QVERIFY(plan.loaded);
        QCOMPARE(plan.versionId, QStringLiteral("1.20.1"));
        QCOMPARE(plan.javaMajor, 17);
        QCOMPARE(plan.javaComponent, QStringLiteral("java-runtime-gamma"));
        QCOMPARE(plan.files.size(), 9);
        QCOMPARE(plan.category(QStringLiteral("客户端"))->count, 1);
        // 当前平台的普通依赖库、原生库条目和旧格式原生库各一个；osx 专用库被排除。
        QCOMPARE(plan.category(QStringLiteral("依赖库"))->count, 3);
        QCOMPARE(plan.category(QStringLiteral("资源对象"))->count, 2);
        QCOMPARE(plan.category(QStringLiteral("资源索引"))->count, 1);
        QCOMPARE(plan.category(QStringLiteral("日志配置"))->count, 1);
        QCOMPARE(plan.category(QStringLiteral("版本描述"))->count, 1);
        QCOMPARE(plan.unknownSizes, 0);
        QVERIFY(plan.totalBytes > 0);
        QCOMPARE(plan.reusableFiles, 0);
        QCOMPARE(plan.downloadBytes(), plan.totalBytes);
        QVERIFY(!plan.versionBody.isEmpty());
        QVERIFY(!plan.indexBody.isEmpty());
    }

    void planCountsReusableFilesFromExistingGameDirectory()
    {
        Sample sample;
        // 现有游戏目录里已有一个通过校验的客户端和一个资源对象。
        writeFile(sample.reuseRoot + "/versions/1.20.1/1.20.1.jar", sample.client);
        const auto hashA = QString::fromLatin1(digest(sample.assetA));
        writeFile(sample.reuseRoot + "/assets/objects/" + hashA.left(2) + "/" + hashA,
                  sample.assetA);
        InstallPlan plan;
        QString error;
        QVERIFY2(buildInstallPlan(sample.version, sample.network.catalogFetch(),
                                  CatalogCache{sample.temp.filePath("catalog")},
                                  DownloadSource::Official, sample.installRoot, sample.reuseRoot,
                                  &plan, &error),
                 qPrintable(error));
        QCOMPARE(plan.reusableFiles, 2);
        QCOMPARE(plan.category(QStringLiteral("客户端"))->reusable, 1);
        QCOMPARE(plan.category(QStringLiteral("资源对象"))->reusable, 1);
        QVERIFY(plan.downloadBytes() < plan.totalBytes);
    }

    void installsFilesAndVersionDescription()
    {
        Sample sample;
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
        QCOMPARE(result.files, 9);
        // 版本描述与资源索引在下载前写入，引擎按 SHA1 校验后计为复用。
        QCOMPARE(result.downloaded, 7);
        QCOMPARE(result.reused, 2);
        QCOMPARE(result.versionDirectory, sample.installRoot + "/versions/1.20.1");
        QCOMPARE(readFile(managedFile(sample, "versions/1.20.1/1.20.1.json")), sample.versionBody);
        QCOMPARE(readFile(managedFile(sample, "versions/1.20.1/1.20.1.jar")), sample.client);
        QCOMPARE(readFile(managedFile(sample, "libraries/com/example/example/1.0/example-1.0.jar")),
                 sample.library);
        QCOMPARE(readFile(managedFile(sample, "assets/indexes/5.json")), sample.indexBody);
        QCOMPARE(readFile(managedFile(sample, "assets/log_configs/client-1.12.xml")), sample.logging);
        QVERIFY(mcmeta::gameRootFor(result.versionDirectory) == sample.installRoot);
        // 未要求 Java 时不会下载运行时。
        QVERIFY(!result.java.isValid());
        QCOMPARE(result.sourceName, QStringLiteral("官方源"));
    }

    void secondInstallReusesEverything()
    {
        Sample sample;
        QVERIFY(run(sample.request()).ok);
        const int requests = sample.network.downloadRequests;
        const auto second = run(sample.request());
        QVERIFY2(second.ok, qPrintable(second.error));
        QCOMPARE(second.downloaded, 0);
        QCOMPARE(second.reused, 9);
        QCOMPARE(second.downloadedBytes, 0);
        QCOMPARE(sample.network.downloadRequests, requests);
    }

    void corruptFileIsRedownloadedOnlyThatFile()
    {
        Sample sample;
        QVERIFY(run(sample.request()).ok);
        const auto libraryPath = managedFile(sample, "libraries/com/example/example/1.0/example-1.0.jar");
        writeFile(libraryPath, QByteArray(sample.library.size(), '!'));
        const auto requests = sample.network.downloadRequests;
        const auto second = run(sample.request());
        QVERIFY2(second.ok, qPrintable(second.error));
        QCOMPARE(second.downloaded, 1);
        QCOMPARE(second.reused, 8);
        QCOMPARE(sample.network.downloadRequests, requests + 1);
        QCOMPARE(readFile(libraryPath), sample.library);
    }

    void failedDownloadIsNotReportedAsInstalled()
    {
        Sample sample;
        auto request = sample.request();
        const QString clientUrl =
            QStringLiteral("https://piston-data.mojang.com/v1/objects/cccc/client.jar");
        sample.network.failed << clientUrl;
        const auto result = run(request);
        QVERIFY(!result.ok);
        QVERIFY(result.error.contains(QStringLiteral("未能安装")));
        QVERIFY(!QFileInfo::exists(managedFile(sample, "versions/1.20.1/1.20.1.jar")));
        QVERIFY(!QFileInfo::exists(managedFile(sample, "versions/1.20.1/1.20.1.jar.part")));
    }

    void installsJavaRuntimeWhenNoneAvailable()
    {
        Sample sample;
        const auto result = run(sample.request(true));
        QVERIFY2(result.ok, qPrintable(result.error));
        QVERIFY(result.java.isValid());
        QCOMPARE(result.java.major, 17);
        QCOMPARE(result.java.source, QStringLiteral("managed"));
        QVERIFY(result.javaDownloaded);
        QVERIFY(!result.javaReused);
        QVERIFY(QFileInfo(result.java.executable).isExecutable());
        QCOMPARE(result.javaComponent, QStringLiteral("java-runtime-gamma"));
        QVERIFY(result.notes.join('\n').contains(QStringLiteral("下载")));
    }

    void prefersCompatibleSystemJava()
    {
        Sample sample;
        sample.makeSystemJava(QStringLiteral("27.0.1"));
        auto request = sample.request(true);
        request.systemJava = sample.temp.filePath("system-jdk");
        const auto result = run(request);
        QVERIFY2(result.ok, qPrintable(result.error));
        QVERIFY(result.javaReused);
        QCOMPARE(result.java.source, QStringLiteral("system"));
        QCOMPARE(result.java.major, 27);
        // 运行时目录保持原样：没有把 Java 下载到启动器管理的目录。
        QVERIFY(!QFileInfo::exists(sample.javaRoot + "/java-runtime-gamma-linux"));
        QVERIFY(result.notes.join('\n').contains(QStringLiteral("优先复用本机 Java")));
    }

    void incompatibleSystemJavaFallsBackToDownload()
    {
        Sample sample;
        sample.makeSystemJava(QStringLiteral("1.8.0_202"));
        auto request = sample.request(true);
        request.systemJava = sample.temp.filePath("system-jdk");
        const auto result = run(request);
        QVERIFY2(result.ok, qPrintable(result.error));
        QCOMPARE(result.java.major, 17);
        QVERIFY(result.javaDownloaded);
    }

    void managedJavaIsReusedOnSecondInstall()
    {
        Sample sample;
        QVERIFY(run(sample.request(true)).ok);
        const auto requests = sample.network.downloadRequests;
        const auto second = run(sample.request(true));
        QVERIFY2(second.ok, qPrintable(second.error));
        QVERIFY(second.javaReused);
        QVERIFY(!second.javaDownloaded);
        QCOMPARE(sample.network.downloadRequests, requests);
    }

    void missingJavaIsReportedWhenDownloadNotAllowed()
    {
        Sample sample;
        auto request = sample.request(true);
        request.allowJavaDownload = false;
        const auto result = run(request);
        QVERIFY(!result.ok);
        QVERIFY(result.error.contains(QStringLiteral("Java")));
        // 游戏文件已安装并通过校验，失败只针对运行时。
        QVERIFY(QFileInfo::exists(managedFile(sample, "versions/1.20.1/1.20.1.jar")));
    }

    // 1.12.2 这类旧格式；没有 javaVersion 的 2013 年版本按官方默认 Java 8 兜底，
    // 且 classifier 里的 ${arch} 要按游戏运行架构展开。
    void legacyPlanFallsBackToJava8AndExpandsClassifierArch()
    {
        Sample sample;
        sample.makeLegacy(true);
        InstallPlan plan;
        QString error;
        QVERIFY2(buildInstallPlan(sample.version, sample.network.catalogFetch(),
                                  CatalogCache{sample.temp.filePath("catalog")},
                                  DownloadSource::Official, sample.installRoot, {}, &plan,
                                  &error),
                 qPrintable(error));
        QVERIFY(plan.loaded);
        QCOMPARE(plan.javaMajor, 8);
        QCOMPARE(plan.javaComponent, QStringLiteral("jre-legacy"));
        const auto notes = plan.notes.join('\n');
        QVERIFY2(notes.contains(QStringLiteral("未声明")), qPrintable(notes));
        QVERIFY2(notes.contains(QStringLiteral("jre-legacy")), qPrintable(notes));
        QVERIFY2(notes.contains(QStringLiteral("兼容兜底")), qPrintable(notes));
        QStringList paths;
        for (const auto &item : plan.files) paths << item.relativePath;
        if (mcmeta::nativeArchitecture() == QStringLiteral("x86_64"))
            QVERIFY2(paths.join('\n').contains("arch-natives-1.0-natives-linux-64.jar"),
                     qPrintable(paths.join('\n')));
        else
            QVERIFY2(notes.contains(QStringLiteral("原生库不适用于本机架构")),
                     qPrintable(notes));
    }

    void legacyInstallReusesCompatibleJava8ForUndeclaredVersion()
    {
        if (mcmeta::nativeArchitecture() != QStringLiteral("x86_64"))
            QSKIP("The sample Java 8 runtime records OS_ARCH=amd64.");
        Sample sample;
        sample.makeLegacy(true);
        sample.makeSystemJava(QStringLiteral("1.8.0_202"));
        auto request = sample.request(true);
        request.systemJava = sample.temp.filePath("system-jdk");
        const auto result = run(request);
        QVERIFY2(result.ok, qPrintable(result.error));
        QVERIFY(result.javaReused);
        QCOMPARE(result.java.major, 8);
        QCOMPARE(result.java.source, QStringLiteral("system"));
        QVERIFY(result.notes.join('\n').contains(QStringLiteral("Java 8")));
    }

    void legacyInstallWithoutJava8ExplainsTheMissingFallbackRuntime()
    {
        if (mcmeta::nativeArchitecture() != QStringLiteral("x86_64"))
            QSKIP("The sample Java runtime records OS_ARCH=amd64.");
        Sample sample;
        sample.makeLegacy(true);
        sample.makeSystemJava(QStringLiteral("17.0.9"));
        auto request = sample.request(true);
        request.systemJava = sample.temp.filePath("system-jdk");
        request.allowJavaDownload = false;
        const auto result = run(request);
        QVERIFY(!result.ok);
        QVERIFY2(result.error.contains(QStringLiteral("Java 8")), qPrintable(result.error));
        QVERIFY(QFileInfo::exists(managedFile(sample, "versions/1.20.1/1.20.1.jar")));
    }

    // 官方 a1.2.6 / b1.7.3 描述本身就是安装输入：保留原始标识、Java 8 声明、
    // pre-1.6 资源索引与 9 个依赖库（重复的 jinput classifier 只装一份）。
    void officialAlphaAndBetaPlansKeepLegacyIdentityAndJava8_data()
    {
        QTest::addColumn<QString>("id");
        QTest::addColumn<QString>("type");
        QTest::newRow("alpha-a1.2.6") << QStringLiteral("a1.2.6") << QStringLiteral("old_alpha");
        QTest::newRow("beta-b1.7.3") << QStringLiteral("b1.7.3") << QStringLiteral("old_beta");
    }

    void officialAlphaAndBetaPlansKeepLegacyIdentityAndJava8()
    {
        QFETCH(QString, id);
        QFETCH(QString, type);
        const auto body = catalogFixture(id + QStringLiteral(".json"));
        const auto index = catalogFixture(QStringLiteral("pre-1.6.json"));
        QVERIFY(!body.isEmpty());
        QVERIFY(!index.isEmpty());
        QTemporaryDir temp;
        CatalogVersion version;
        version.id = id;
        version.type = type;
        version.url = QUrl(QStringLiteral("https://piston-meta.mojang.com/v1/packages/0000/")
                           + id + QStringLiteral(".json"));
        version.sha1 = QString::fromLatin1(digest(body));
        CatalogFetch fetch = [body, index, id](const QUrl &url, QByteArray *out, QString *error) {
            const auto name = url.fileName(QUrl::FullyDecoded);
            if (name == id + QStringLiteral(".json")) {
                *out = body;
                return true;
            }
            if (name == QStringLiteral("pre-1.6.json")) {
                *out = index;
                return true;
            }
            *error = QStringLiteral("unexpected fetch ") + url.toString();
            return false;
        };
        InstallPlan plan;
        QString error;
        const auto ok = buildInstallPlan(version, fetch, CatalogCache{temp.filePath("catalog")},
                                         DownloadSource::Official, temp.filePath("game"), {},
                                         &plan, &error);
        QVERIFY2(ok, qPrintable(error));
        QVERIFY(plan.loaded);
        QCOMPARE(plan.versionId, id);
        QCOMPARE(plan.versionType, type);
        QCOMPARE(plan.javaMajor, 8);
        QCOMPARE(plan.javaComponent, QStringLiteral("jre-legacy"));
        const auto notes = plan.notes.join('\n');
        QVERIFY2(notes.contains(QStringLiteral("版本声明使用 Java 8")), qPrintable(notes));
        QVERIFY2(!notes.contains(QStringLiteral("兼容兜底")), qPrintable(notes));
        QCOMPARE(plan.assetIndexId, QStringLiteral("pre-1.6"));
        QCOMPARE(plan.clientPath, QStringLiteral("versions/%1/%1.jar").arg(id));
        QStringList paths;
        int assets = 0;
        int libraries = 0;
        for (const auto &item : plan.files) {
            paths << item.relativePath;
            if (item.relativePath.startsWith(QStringLiteral("assets/objects/"))) ++assets;
            if (item.relativePath.startsWith(QStringLiteral("libraries/"))) ++libraries;
        }
        QCOMPARE(plan.files.size(), 480);
        QCOMPARE(assets, 468);
        QCOMPARE(libraries, 9);
        QSet<QString> unique;
        for (const auto &path : paths) unique.insert(path);
        QCOMPARE(unique.size(), paths.size());
        QVERIFY(paths.contains(QStringLiteral("versions/%1/%1.json").arg(id)));
        QVERIFY(paths.contains(
            QStringLiteral("libraries/net/minecraft/launchwrapper/1.5/launchwrapper-1.5.jar")));
        QVERIFY(paths.contains(QStringLiteral(
            "libraries/org/lwjgl/lwjgl/lwjgl-platform/2.9.0/lwjgl-platform-2.9.0-natives-%1.jar")
                                   .arg(mcmeta::platformName())));
        QVERIFY(!paths.join('\n').contains(QStringLiteral("assets/log_configs")));
    }

    // 远古 Alpha 声明需要 Java 8；本机只有 Java 17 且禁止下载时指出缺项，
    // 已经下载并校验通过的游戏文件保留在实例目录里。
    void alphaInstallWithoutJava8KeepsVerifiedGameFiles()
    {
        if (mcmeta::nativeArchitecture() != QStringLiteral("x86_64"))
            QSKIP("The sample legacy libraries only target x86_64.");
        Sample sample;
        sample.makeAlphaBeta(QStringLiteral("a1.2.6"), QStringLiteral("old_alpha"));
        sample.makeSystemJava(QStringLiteral("17.0.9"));
        auto request = sample.request(true);
        request.systemJava = sample.temp.filePath("system-jdk");
        request.allowJavaDownload = false;
        const auto result = run(request);
        QVERIFY(!result.ok);
        QVERIFY2(result.error.contains(QStringLiteral("Java 8")), qPrintable(result.error));
        QVERIFY(QFileInfo::exists(managedFile(sample, "versions/a1.2.6/a1.2.6.jar")));
        QVERIFY(QFileInfo::exists(managedFile(sample, "assets/indexes/5.json")));
        const auto assetHash = QString::fromLatin1(digest("alpha asset"));
        QVERIFY(QFileInfo::exists(managedFile(
            sample, QStringLiteral("assets/objects/%1/%2").arg(assetHash.left(2), assetHash))));
    }

    void reusesExistingGameDirectoryFiles()
    {
        Sample sample;
        writeFile(sample.reuseRoot + "/versions/1.20.1/1.20.1.jar", sample.client);
        auto request = sample.request();
        request.reuseRoot = sample.reuseRoot;
        const auto result = run(request);
        QVERIFY2(result.ok, qPrintable(result.error));
        // 版本描述、资源索引与复用目录中的客户端都不需要下载。
        QCOMPARE(result.reused, 3);
        QCOMPARE(result.downloaded, 6);
        QCOMPARE(readFile(managedFile(sample, "versions/1.20.1/1.20.1.jar")), sample.client);
        // 复用不修改原来的游戏目录。
        QCOMPARE(readFile(sample.reuseRoot + "/versions/1.20.1/1.20.1.jar"), sample.client);
    }

    void reusesRelativeReuseRootWithoutBrokenLinks()
    {
        Sample sample;
        writeFile(sample.reuseRoot + "/versions/1.20.1/1.20.1.jar", sample.client);
        const auto previous = QDir::currentPath();
        QVERIFY(QDir::setCurrent(sample.temp.path()));
        auto request = sample.request();
        request.reuseRoot = QStringLiteral("existing");
        const auto result = run(request);
        QDir::setCurrent(previous);
        QVERIFY2(result.ok, qPrintable(result.error));
        QVERIFY(result.reused >= 1);
        // 相对复用目录必须生成可解析的链接，否则内容会被当成缺失并重新下载。
        const auto target = managedFile(sample, "versions/1.20.1/1.20.1.jar");
        QVERIFY(QFileInfo(target).isFile());
        QCOMPARE(readFile(target), sample.client);
        QCOMPARE(readFile(sample.reuseRoot + "/versions/1.20.1/1.20.1.jar"), sample.client);
    }

    void replansFromCacheWithoutFetchingVersionDescription()
    {
        Sample sample;
        QVERIFY(run(sample.request()).ok);
        const auto jsonRequests = sample.network.jsonRequests;
        const auto second = run(sample.request());
        QVERIFY(second.ok);
        // 版本描述与资源索引都从目标目录读取，不再取数。
        QCOMPARE(sample.network.jsonRequests, jsonRequests);
    }

    void translatedInstallUsesX8664JavaAndNatives()
    {
#ifndef Q_OS_LINUX
        QSKIP("The Java platform keys in this sample are Linux ones.");
#endif
        if (QSysInfo::currentCpuArchitecture() != QStringLiteral("x86_64"))
            QSKIP("The recorded Java manifest in this sample is keyed by the host platform.");
        Sample sample;
        InstallPlan plan;
        QString error;
        QVERIFY2(buildInstallPlan(sample.version, sample.network.catalogFetch(),
                                  CatalogCache{sample.temp.filePath("catalog")},
                                  DownloadSource::Official, sample.installRoot, {}, &plan, &error,
                                  simulatedArm64(TranslationSupport::Supported)),
                 qPrintable(error));
        QCOMPARE(plan.gameArchitecture, QStringLiteral("x86_64"));
        QVERIFY(plan.translated);
        QCOMPARE(plan.runtimeChoice, QStringLiteral("转译"));
        QVERIFY2(plan.runtimeNotes.join('\n').contains(QStringLiteral("转译")),
                 qPrintable(plan.runtimeNotes.join('\n')));

        auto request = sample.request(true);
        request.runtime = simulatedArm64(TranslationSupport::Supported);
        const auto result = run(request);
        QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
        QCOMPARE(result.gameArchitecture, QStringLiteral("x86_64"));
        QVERIFY(result.translated);
        QVERIFY(result.java.isValid());
        QCOMPARE(result.java.major, 17);
        QVERIFY2(result.notes.join('\n').contains(QStringLiteral("转译")),
                 qPrintable(result.notes.join('\n')));
    }

    void unavailableRuntimeStopsBeforeWritingAnything()
    {
        Sample sample;
        InstallPlan plan;
        QString error;
        QVERIFY(!buildInstallPlan(sample.version, sample.network.catalogFetch(),
                                  CatalogCache{sample.temp.filePath("catalog")},
                                  DownloadSource::Official, sample.installRoot, {}, &plan, &error,
                                  simulatedArm64(TranslationSupport::Unsupported)));
        QVERIFY(!plan.loaded);
        QVERIFY2(error.contains(QStringLiteral("没有可用的游戏运行架构")), qPrintable(error));
        QVERIFY2(error.contains(QStringLiteral("转译")), qPrintable(error));
        QVERIFY(!QFileInfo(sample.installRoot).exists());
    }

    void verifiedCompatibleLibrariesAreInstalledForTheNativeArchitecture()
    {
        Sample sample;
        const QByteArray compatExample = "arm64 example natives";
        const QByteArray compatLegacy = "arm64 legacy natives";
        const auto examplePath = QStringLiteral("com/example/example-natives/1.0/"
                                                "example-1.0-natives-linux-arm64.jar");
        const auto legacyPath = QStringLiteral("com/example/legacy/1.0/"
                                               "legacy-1.0-natives-linux-arm64.jar");
        sample.network.bodies.insert(QStringLiteral("https://repo1.maven.org/maven2/") + examplePath,
                                     compatExample);
        sample.network.bodies.insert(QStringLiteral("https://repo1.maven.org/maven2/") + legacyPath,
                                     compatLegacy);
        auto environment = simulatedArm64(TranslationSupport::Unsupported);
        environment.fallbacks = {
            compatArtifact(QStringLiteral("com.example:example-natives:1.0"), examplePath,
                           compatExample),
            compatArtifact(QStringLiteral("com.example:legacy:1.0"), legacyPath, compatLegacy)};

        auto request = sample.request(true);
        request.runtime = environment;
        writeArm64SystemJava(sample.temp.filePath("system-arm64"), QStringLiteral("17.0.21.1"));
        request.systemJava = sample.temp.filePath("system-arm64");
        const auto result = run(request);
        QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
        QCOMPARE(result.gameArchitecture, QStringLiteral("arm64"));
        QCOMPARE(result.plan.runtimeChoice, QStringLiteral("兼容库"));
        QVERIFY(!result.translated);
        QCOMPARE(readFile(managedFile(sample, QStringLiteral("libraries/") + examplePath)),
                 compatExample);
        QCOMPARE(readFile(managedFile(sample, QStringLiteral("libraries/") + legacyPath)),
                 compatLegacy);
    }

    void nativeArm64WithoutOfficialJavaSaysWhatIsMissing()
    {
        Sample sample;
        const QByteArray compatExample = "arm64 example natives";
        const QByteArray compatLegacy = "arm64 legacy natives";
        const auto examplePath = QStringLiteral("com/example/example-natives/1.0/"
                                                "example-1.0-natives-linux-arm64.jar");
        const auto legacyPath = QStringLiteral("com/example/legacy/1.0/"
                                               "legacy-1.0-natives-linux-arm64.jar");
        sample.network.bodies.insert(QStringLiteral("https://repo1.maven.org/maven2/") + examplePath,
                                     compatExample);
        sample.network.bodies.insert(QStringLiteral("https://repo1.maven.org/maven2/") + legacyPath,
                                     compatLegacy);
        auto request = sample.request(true);
        request.runtime = simulatedArm64(TranslationSupport::Unsupported);
        request.runtime.fallbacks = {
            compatArtifact(QStringLiteral("com.example:example-natives:1.0"), examplePath,
                           compatExample),
            compatArtifact(QStringLiteral("com.example:legacy:1.0"), legacyPath, compatLegacy)};
        const auto result = run(request);
        QVERIFY(!result.ok);
        QVERIFY2(result.error.contains(QStringLiteral("Java")), qPrintable(result.error));
        QVERIFY2(result.error.contains(QStringLiteral("arm64")), qPrintable(result.error));
        // 游戏文件已经就位，只是运行时缺项；不谎报安装成功。
        QVERIFY(QFileInfo(managedFile(sample, QStringLiteral("versions/1.20.1/1.20.1.json")))
                    .isFile());
    }

    void switchesFromMirrorToOfficialForMissingContent()
    {
        Sample sample;
        // 假网络只有官方源内容：首选 BMCLAPI 时清单与文件都会 404，应由官方源补齐。
        auto request = sample.request();
        request.source = DownloadSource::BmclApi;
        auto options = request.downloadOptions;
        options.retryDelayMs = 0;
        options.sourceSwitchDelayMs = 0;
        options.rateLimitDelayMs = 0;
        request.downloadOptions = options;
        const auto result = run(request);
        QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
        // 版本描述与资源索引改从官方源取得，预览/安装结果里说明实际来源。
        QVERIFY(result.plan.notes.join('\n').contains(QStringLiteral("官方源")));
        QVERIFY(result.downloadedOfficial > 0);
        QCOMPARE(result.downloadedBmclapi, 0);
        QVERIFY(result.switched > 0);
        QVERIFY(result.sourceSummary.contains(QStringLiteral("官方源")));
        QVERIFY(result.sourceSummary.contains(QStringLiteral("换源")));
        // 日志配置只有官方源提供：从未向 BMCLAPI 发过该文件的请求。
        const auto logUrl = QStringLiteral(
            "https://piston-data.mojang.com/v1/objects/dddd/client-1.12.xml");
        const auto mirrorLogUrl = sourceUrl(QUrl(logUrl), DownloadSource::BmclApi).toString();
        QVERIFY(!sample.network.downloadUrls.contains(mirrorLogUrl));
        QCOMPARE(readFile(managedFile(sample, "versions/1.20.1/1.20.1.jar")), sample.client);
    }

    void switchesOfficialTimeoutsToMirrorPerFile()
    {
        Sample sample;
        const auto clientUrl = QStringLiteral(
            "https://piston-data.mojang.com/v1/objects/cccc/client.jar");
        const auto mirrorClient = sourceUrl(QUrl(clientUrl), DownloadSource::BmclApi).toString();
        sample.network.bodies.insert(mirrorClient, sample.client);
        sample.network.downloadFailTimes.insert(clientUrl, 100);
        sample.network.downloadFailError.insert(clientUrl, QStringLiteral("模拟网络超时"));
        auto request = sample.request();
        auto options = request.downloadOptions;
        options.retryDelayMs = 0;
        options.sourceSwitchDelayMs = 0;
        request.downloadOptions = options;
        const auto result = run(request);
        QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
        QCOMPARE(sample.network.downloadAttempts.value(clientUrl), 4);
        QCOMPARE(sample.network.downloadAttempts.value(mirrorClient), 1);
        QCOMPARE(result.downloadedBmclapi, 1);
        QVERIFY(result.downloadedOfficial > 0);
        QVERIFY(result.sourceSummary.contains(QStringLiteral("BMCLAPI")));
        // 每个文件的最终来源都有记录：只有客户端换源，其余仍是官方源。
        bool clientFromMirror = false;
        int officialFiles = 0;
        for (const auto &file : result.fileOutcomes) {
            if (file.relativePath.endsWith(QStringLiteral("1.20.1.jar"))) {
                clientFromMirror = file.source == DownloadSource::BmclApi && file.switched;
            } else if (!file.reused) {
                QCOMPARE(file.source, DownloadSource::Official);
                ++officialFiles;
            }
        }
        QVERIFY(clientFromMirror);
        QVERIFY(officialFiles > 0);
        QCOMPARE(readFile(managedFile(sample, "versions/1.20.1/1.20.1.jar")), sample.client);
    }

    void rateLimitedMirrorIsRetriedWithBackoff()
    {
        Sample sample;
        auto request = sample.request();
        request.source = DownloadSource::BmclApi;
        const auto clientUrl = QStringLiteral(
            "https://piston-data.mojang.com/v1/objects/cccc/client.jar");
        const auto mirrorClient = sourceUrl(QUrl(clientUrl), DownloadSource::BmclApi).toString();
        sample.network.bodies.insert(mirrorClient, sample.client);
        sample.network.downloadFailTimes.insert(mirrorClient, 1);
        sample.network.downloadFailError.insert(mirrorClient,
                                                QStringLiteral("HTTP 429：Too Many Requests"));
        auto options = request.downloadOptions;
        options.retryDelayMs = 0;
        options.rateLimitDelayMs = 5;
        options.sourceSwitchDelayMs = 0;
        request.downloadOptions = options;
        const auto result = run(request);
        QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
        // 429 先在同一来源退避重试，成功后来源仍是 BMCLAPI，没有无谓换源。
        QCOMPARE(sample.network.downloadAttempts.value(mirrorClient), 2);
        bool clientFromMirror = false;
        for (const auto &file : result.fileOutcomes) {
            if (file.relativePath.endsWith(QStringLiteral("1.20.1.jar")))
                clientFromMirror = file.source == DownloadSource::BmclApi && !file.switched;
        }
        QVERIFY(clientFromMirror);
        QVERIFY(result.sourceSummary.contains(QStringLiteral("BMCLAPI")));
    }

    void isolatesChecksumFailuresAndKeepsVerifiedFiles()
    {
        Sample sample;
        QVERIFY(run(sample.request()).ok);
        const auto libraryPath =
            managedFile(sample, "libraries/com/example/example/1.0/example-1.0.jar");
        writeFile(libraryPath, QByteArray(sample.library.size(), '!'));
        const auto libraryUrl = QStringLiteral(
            "https://libraries.minecraft.net/com/example/example/1.0/example-1.0.jar");
        const auto mirrorLibrary = sourceUrl(QUrl(libraryUrl), DownloadSource::BmclApi).toString();
        const auto corrupt = QByteArray(sample.library.size(), 'z');
        sample.network.bodies.insert(libraryUrl, corrupt);
        sample.network.bodies.insert(mirrorLibrary, corrupt);
        const auto verifyRequests = sample.network.downloadRequests;
        auto request = sample.request();
        auto options = request.downloadOptions;
        options.retries = 0;
        options.retryDelayMs = 0;
        options.sourceSwitchDelayMs = 0;
        request.downloadOptions = options;
        const auto second = run(request);
        QVERIFY(!second.ok);
        QCOMPARE(second.failures.size(), 1);
        QVERIFY(second.failures.first().contains(QStringLiteral("example-1.0.jar")));
        QVERIFY(second.failures.first().contains(QStringLiteral("SHA1")));
        // 失败说明写了出错文件与恢复办法；其余已验证内容保留。
        QVERIFY(second.error.contains(QStringLiteral("未能安装")));
        QVERIFY(second.error.contains(QStringLiteral("保留")));
        QVERIFY(second.error.contains(QStringLiteral("重试")));
        QCOMPARE(second.reused, 8);
        // 原有目标文件在替换失败时保留原样：不删除，也不写入未通过校验的内容。
        QCOMPARE(readFile(libraryPath), QByteArray(sample.library.size(), '!'));
        QVERIFY(!QFileInfo::exists(libraryPath + ".part"));
        QVERIFY(!QFileInfo::exists(libraryPath + ".old"));
        QVERIFY(sample.network.downloadRequests > verifyRequests);
        QVERIFY(QFileInfo::exists(managedFile(sample, "versions/1.20.1/1.20.1.jar")));
        // 来源恢复后重试：只重下失败文件，其他文件不再消耗请求。
        sample.network.bodies.insert(libraryUrl, sample.library);
        sample.network.bodies.remove(mirrorLibrary);
        const auto requestsBefore = sample.network.downloadRequests;
        const auto third = run(sample.request());
        QVERIFY2(third.ok, qPrintable(third.error));
        QCOMPARE(third.reused, 8);
        QCOMPARE(third.downloaded, 1);
        QCOMPARE(sample.network.downloadRequests - requestsBefore, 1);
        QCOMPARE(readFile(libraryPath), sample.library);
    }

    void controlledInstallReachesLaunchableInstance()
    {
        Sample sample;
        // 官方客户端超时、镜像有同一文件：安装按文件换源后仍得到可启动实例。
        const auto clientUrl = QStringLiteral(
            "https://piston-data.mojang.com/v1/objects/cccc/client.jar");
        const auto mirrorClient = sourceUrl(QUrl(clientUrl), DownloadSource::BmclApi).toString();
        sample.network.bodies.insert(mirrorClient, sample.client);
        sample.network.downloadFailTimes.insert(clientUrl, 100);
        sample.network.downloadFailError.insert(clientUrl, QStringLiteral("模拟网络超时"));
        sample.dropLegacyLibrary();
        sample.makeSystemJava(QStringLiteral("17.0.2"));
        auto request = sample.request();
        request.systemJava = sample.temp.filePath("system-jdk");
        auto options = request.downloadOptions;
        options.retryDelayMs = 0;
        options.sourceSwitchDelayMs = 0;
        request.downloadOptions = options;
        const auto result = run(request);
        QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
        const auto readiness =
            checkLocalGame(result.versionDirectory, sample.temp.filePath("system-jdk")).result();
        QVERIFY2(readiness.ready(), qPrintable(readiness.issues.join('\n')));
        // 下载请求不携带身份凭据：只用公开文件地址，URL 里没有用户信息或令牌参数。
        QVERIFY(!sample.network.downloadUrls.isEmpty());
        for (const auto &url : sample.network.downloadUrls) {
            const QUrl parsed(url);
            QVERIFY(parsed.isValid());
            QVERIFY(parsed.userInfo().isEmpty());
            QVERIFY(!url.contains(QStringLiteral("accessToken"), Qt::CaseInsensitive));
            QVERIFY(!url.contains(QStringLiteral("Authorization"), Qt::CaseInsensitive));
            QVERIFY(!url.contains(QStringLiteral("session"), Qt::CaseInsensitive));
        }
    }

    void missingEverywhereBlocksLaunchableInstanceButKeepsVerifiedContent()
    {
        Sample sample;
        const auto libraryUrl = QStringLiteral(
            "https://libraries.minecraft.net/com/example/example/1.0/example-1.0.jar");
        sample.network.failed << libraryUrl;
        sample.network.failed << sourceUrl(QUrl(libraryUrl), DownloadSource::BmclApi).toString();
        sample.makeSystemJava(QStringLiteral("17.0.2"));
        auto request = sample.request();
        request.source = DownloadSource::BmclApi;
        request.systemJava = sample.temp.filePath("system-jdk");
        auto options = request.downloadOptions;
        options.retryDelayMs = 0;
        options.sourceSwitchDelayMs = 0;
        request.downloadOptions = options;
        const auto result = run(request);
        QVERIFY(!result.ok);
        QVERIFY(result.failures.first().contains(QStringLiteral("example-1.0.jar")));
        QVERIFY(result.error.contains(QStringLiteral("未能安装")));
        QVERIFY(result.error.contains(QStringLiteral("保留")));
        QVERIFY(result.error.contains(QStringLiteral("重试")));
        // 已通过校验的客户端保留下来，失败项不会让安装被标成成功。
        QVERIFY(QFileInfo::exists(managedFile(sample, "versions/1.20.1/1.20.1.jar")));
        QVERIFY(!QFileInfo::exists(
            managedFile(sample, "libraries/com/example/example/1.0/example-1.0.jar")));
        const auto readiness =
            checkLocalGame(result.versionDirectory, sample.temp.filePath("system-jdk")).result();
        QVERIFY(!readiness.ready());
        QVERIFY(readiness.issues.join('\n').contains(QStringLiteral("example-1.0.jar")));
    }

    // 统一入口安装 NeoForge：安装器类加载器先取得满足要求的 Java（复用指定运行时），
    // 预置并校验安装器声明的库、以 --offline 运行安装器；失败不冒充成功，重试后发布。
    void installsNeoForgeThroughSharedEntryAndRetriesFailure()
    {
        Sample sample;
        sample.makeSystemJava(QStringLiteral("17.0.19"));
        const auto systemJava = sample.temp.filePath(QStringLiteral("system-jdk"));

        struct Lib {
            QString path;
            QUrl url;
            QByteArray body;
        };
        const QVector<Lib> declaredLibs{
            {QStringLiteral("net/neoforged/fancymodloader/loader/47.2.2/loader-47.2.2.jar"),
             QUrl(QStringLiteral("https://maven.neoforged.net/releases/net/neoforged/fancymodloader/"
                                 "loader/47.2.2/loader-47.2.2.jar")),
             QByteArray("fancymodloader loader jar")},
            {QStringLiteral("com/example/neoforge-dep/1.0/neoforge-dep-1.0.jar"),
             QUrl(QStringLiteral("https://libraries.minecraft.net/com/example/neoforge-dep/1.0/"
                                 "neoforge-dep-1.0.jar")),
             QByteArray("neoforge dependency jar")}};
        QJsonArray libraries;
        for (const auto &lib : declaredLibs) {
            libraries.append(QJsonObject{
                {QStringLiteral("name"), QStringLiteral("test:neoforge-lib:1.0")},
                {QStringLiteral("downloads"),
                 QJsonObject{{QStringLiteral("artifact"),
                              QJsonObject{{QStringLiteral("path"), lib.path},
                                          {QStringLiteral("url"), lib.url.toString()},
                                          {QStringLiteral("sha1"),
                                           QString::fromLatin1(digest(lib.body))},
                                          {QStringLiteral("size"), lib.body.size()}}}}}});
            sample.network.bodies.insert(lib.url.toString(), lib.body);
        }
        ForgeBuild build;
        build.kind = LoaderKind::NeoForge;
        build.gameVersion = QStringLiteral("1.20.1");
        build.build = QStringLiteral("47.1.106");
        build.mavenVersion = QStringLiteral("1.20.1-47.1.106");
        build.fullId = QStringLiteral("1.20.1-forge-47.1.106");
        build.installerUrl = neoforgeInstallerUrl(build.gameVersion, build.mavenVersion);
        build.requiredJavaMajor = 17;
        build.modernInstaller = true;
        const QJsonObject profileJson{
            {QStringLiteral("spec"), 1},
            {QStringLiteral("profile"), QStringLiteral("forge")},
            {QStringLiteral("version"), build.fullId},
            {QStringLiteral("minecraft"), build.gameVersion},
            {QStringLiteral("json"), QStringLiteral("/version.json")},
            {QStringLiteral("libraries"), libraries},
            {QStringLiteral("processors"), QJsonArray{}}};
        const QJsonObject versionJson{
            {QStringLiteral("id"), build.fullId},
            {QStringLiteral("inheritsFrom"), build.gameVersion},
            {QStringLiteral("type"), QStringLiteral("release")},
            {QStringLiteral("mainClass"),
             QStringLiteral("cpw.mods.bootstraplauncher.BootstrapLauncher")},
            {QStringLiteral("arguments"),
             QJsonObject{{QStringLiteral("game"),
                          QJsonArray{QStringLiteral("--launchTarget"),
                                     QStringLiteral("forgeclient")}},
                         {QStringLiteral("jvm"), QJsonArray{}}}},
            {QStringLiteral("libraries"), libraries}};
        const auto installerJar = storedZip(
            {{QByteArray("install_profile.json"), QJsonDocument(profileJson).toJson()},
             {QByteArray("version.json"), QJsonDocument(versionJson).toJson()}});
        sample.network.bodies.insert(build.installerUrl.toString(), installerJar);
        const auto metadataUrl = neoforgeMavenMetadataUrl(build.gameVersion);
        sample.network.bodies.insert(
            metadataUrl.toString(),
            QByteArray("<metadata><versioning><versions><version>1.20.1-47.1.106</version>"
                       "</versions></versioning></metadata>"));
        sample.network.bodies.insert(
            neoforgeInstallerSha1Url(build.gameVersion, build.mavenVersion).toString(),
            digest(installerJar) + "\n");

        struct FakeInstaller {
            int calls = 0;
            int exitCode = 0;
            bool writeProfile = true;
            QString java;
            QStringList extraArguments;
            QStringList sawLibraries;
            QJsonObject versionJson;
            QStringList expectedLibraries;

            ForgeInstallerRunner runner()
            {
                return [this](const QString &javaExecutable, const QString &,
                              const QString &staging, const QStringList &extra,
                              const std::function<void(const QString &)> &phase)
                           -> ForgeInstallerRun {
                    ++calls;
                    java = javaExecutable;
                    extraArguments = extra;
                    if (phase) phase(QStringLiteral("正在运行官方安装器…"));
                    sawLibraries.clear();
                    for (const auto &path : expectedLibraries) {
                        if (QFileInfo::exists(QDir(staging).filePath(QStringLiteral("libraries/")
                                                                     + path)))
                            sawLibraries << path;
                    }
                    ForgeInstallerRun run;
                    run.arguments = QStringList{QStringLiteral("--installClient"), staging} + extra;
                    if (writeProfile) {
                        const auto id = versionJson.value(QStringLiteral("id")).toString();
                        writeFile(QDir(staging).filePath(QStringLiteral("versions/") + id
                                                         + QLatin1Char('/') + id
                                                         + QStringLiteral(".json")),
                                  QJsonDocument(versionJson).toJson());
                    }
                    run.output = "installer output";
                    run.exitCode = exitCode;
                    return run;
                };
            }
        };
        FakeInstaller installer;
        installer.versionJson = versionJson;
        for (const auto &lib : declaredLibs) installer.expectedLibraries << lib.path;

        InstallRequest request = sample.request(true);
        request.systemJava = systemJava;
        request.loader = LoaderSelection{LoaderKind::NeoForge, QStringLiteral("47.1.106")};
        request.installerRunner = installer.runner();

        // 第一次：安装器失败。原版已装好，但加载器不算安装成功；不留下可启动的层。
        installer.exitCode = 1;
        installer.writeProfile = false;
        const auto failed = run(request);
        QVERIFY(!failed.ok);
        QVERIFY(!failed.loaderInstalled);
        QVERIFY2(failed.error.contains(QStringLiteral("NeoForge")), qPrintable(failed.error));
        QCOMPARE(installer.calls, 1);
        QVERIFY(!QFileInfo::exists(managedFile(sample,
            QStringLiteral("versions/1.20.1-forge-47.1.106"))));
        QVERIFY(QFileInfo::exists(managedFile(sample, QStringLiteral("versions/1.20.1/1.20.1.json"))));
        QVERIFY(QFileInfo::exists(managedFile(sample, QStringLiteral("versions/1.20.1/1.20.1.jar"))));

        // 重试：复用已准备的原版与 Java，安装器重新运行并发布。
        installer.exitCode = 0;
        installer.writeProfile = true;
        const auto result = run(request);
        QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
        QCOMPARE(installer.calls, 2);
        QVERIFY(result.loaderInstalled);
        QCOMPARE(result.loaderBuild.kind, LoaderKind::NeoForge);
        QCOMPARE(result.loaderBuild.mavenVersion, QStringLiteral("1.20.1-47.1.106"));
        QCOMPARE(installer.extraArguments, QStringList{QStringLiteral("--offline")});
        QCOMPARE(installer.java, result.java.executable);
        QCOMPARE(result.java.major, 17);
        QCOMPARE(installer.sawLibraries, QStringList({declaredLibs.at(0).path,
                                                       declaredLibs.at(1).path}));
        QVERIFY(result.error.isEmpty());
        QVERIFY(result.versionDirectory.endsWith(QStringLiteral("1.20.1-forge-47.1.106")));
        QVERIFY(QFileInfo::exists(managedFile(sample,
            QStringLiteral("versions/1.20.1-forge-47.1.106/1.20.1-forge-47.1.106.json"))));
        for (const auto &lib : declaredLibs)
            QVERIFY(QFileInfo::exists(managedFile(sample, QStringLiteral("libraries/") + lib.path)));
        QStringList issues;
        QString error;
        QVERIFY2(neoforgeProfileReady(sample.installRoot,
                                      QStringLiteral("1.20.1-forge-47.1.106"), &issues, &error),
                 qPrintable(issues.join(QStringLiteral("；"))));
        QVERIFY(!QFileInfo::exists(managedFile(sample,
            QStringLiteral("versions/1.20.1-forge-47.4.32"))));
        QVERIFY(result.notes.join(QStringLiteral("\n")).contains(QStringLiteral("NeoForge")));
    }

    // 安装器类加载器需要可运行的 Java：没有指定、也不允许下载时不运行安装器。
    void neoForgeInstallerRequiresJava()
    {
        Sample sample;
        InstallRequest request = sample.request(false);
        request.loader = LoaderSelection{LoaderKind::NeoForge, QStringLiteral("47.1.106")};
        const auto metadataUrl = neoforgeMavenMetadataUrl(QStringLiteral("1.20.1"));
        sample.network.bodies.insert(
            metadataUrl.toString(),
            QByteArray("<metadata><versioning><versions><version>1.20.1-47.1.106</version>"
                       "</versions></versioning></metadata>"));
        sample.network.bodies.insert(
            neoforgeInstallerSha1Url(QStringLiteral("1.20.1"),
                                     QStringLiteral("1.20.1-47.1.106")).toString(),
            QByteArray("0123456789abcdef0123456789abcdef01234567\n"));
        int calls = 0;
        request.installerRunner = [&calls](const QString &, const QString &, const QString &,
                                           const QStringList &,
                                           const std::function<void(const QString &)> &) {
            ++calls;
            return ForgeInstallerRun{};
        };
        const auto result = run(request);
        QVERIFY(!result.ok);
        QVERIFY(!result.loaderInstalled);
        QVERIFY2(result.error.contains(QStringLiteral("Java")), qPrintable(result.error));
        QVERIFY(result.error.contains(QStringLiteral("NeoForge")));
        QCOMPARE(calls, 0);
    }

    // 工单 10：中断后重新打开启动器。已校验文件直接复用，未完成文件从断点继续，
    // 最终内容重新核对；没有把半成品当成可用资源。
    void resumesInterruptedInstallAndReusesVerifiedFiles()
    {
        Sample sample;
        const QString clientUrl =
            QStringLiteral("https://piston-data.mojang.com/v1/objects/cccc/client.jar");
        const auto clientPath = managedFile(sample, "versions/1.20.1/1.20.1.jar");
        const qint64 half = sample.client.size() / 2;
        // 上次安装在客户端下载到一半时被中断；依赖库已通过校验落在目标目录。
        writeFile(clientPath + ".part", sample.client.left(half));
        writeResumeMeta(clientPath, QByteArrayLiteral("client-etag"), sample.client.size());
        sample.network.downloadEtags.insert(clientUrl, QByteArrayLiteral("client-etag"));
        const auto libraryPath =
            managedFile(sample, "libraries/com/example/example/1.0/example-1.0.jar");
        writeFile(libraryPath, sample.library);
        const auto result = run(sample.request());
        QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
        // 客户端只请求后半段，并带上上次的来源标识。
        bool resumed = false;
        for (const auto &resume : sample.network.downloadResumes) {
            if (resume.offset == half && resume.validator == QByteArrayLiteral("client-etag"))
                resumed = true;
        }
        QVERIFY(resumed);
        QCOMPARE(readFile(clientPath), sample.client);
        QVERIFY(!QFileInfo::exists(clientPath + ".part"));
        QVERIFY(!QFileInfo::exists(clientPath + ".part.meta"));
        // 已通过校验的依赖库没有被重新请求。
        const QString libraryUrl =
            QStringLiteral("https://libraries.minecraft.net/com/example/example/1.0/example-1.0.jar");
        QVERIFY(!sample.network.downloadUrls.contains(libraryUrl));
        QCOMPARE(readFile(libraryPath), sample.library);
    }

    // 工单 10：安装失败时原有可启动实例与存档保持完整，并给出可执行的恢复操作。
    void failedInstallKeepsExistingInstanceLaunchable()
    {
        Sample sample;
        sample.dropLegacyLibrary();
        // 旧实例使用另一个游戏目录，已经装好并通过检查。
        const auto oldRoot = sample.temp.filePath("old-game");
        auto oldRequest = sample.request();
        oldRequest.gameRoot = oldRoot;
        QVERIFY(run(oldRequest).ok);
        sample.makeSystemJava(QStringLiteral("17.0.2"));
        const auto javaExecutable = sample.temp.filePath("system-jdk/bin/java");
        InstanceStore store(sample.temp.filePath("instances.json"));
        const auto instance = store.create(
            {oldRoot + QStringLiteral("/versions/1.20.1"), QStringLiteral("旧存档实例"),
             javaExecutable});
        QVERIFY(instance.isValid());
        const auto savePath = instance.savesDirectory() + QStringLiteral("/world/level.dat");
        writeFile(savePath, QByteArrayLiteral("old save content"));
        // 新安装失败：两个来源都取不到客户端。
        const QString clientUrl =
            QStringLiteral("https://piston-data.mojang.com/v1/objects/cccc/client.jar");
        sample.network.failed << clientUrl;
        sample.network.failed << sourceUrl(QUrl(clientUrl), DownloadSource::BmclApi).toString();
        auto request = sample.request();
        auto options = request.downloadOptions;
        options.retryDelayMs = 0;
        options.sourceSwitchDelayMs = 0;
        request.downloadOptions = options;
        const auto result = run(request);
        QVERIFY(!result.ok);
        const auto recovery = result.recoveryActions.join(QStringLiteral("\n"));
        QVERIFY(recovery.contains(QStringLiteral("重试安装")));
        QVERIFY(recovery.contains(QStringLiteral("原有游戏实例与存档没有改动")));
        // 实例记录、实例目录与存档都保持原样。
        InstanceStore reloaded(sample.temp.filePath("instances.json"));
        QCOMPARE(reloaded.instances().size(), 1);
        QCOMPARE(reloaded.instances().first().id, instance.id);
        QCOMPARE(readFile(savePath), QByteArrayLiteral("old save content"));
        QVERIFY(QFileInfo(instance.directory).isDir());
        // 旧版本仍然可启动：检查通过。
        const auto readiness =
            checkLocalGame(oldRoot + QStringLiteral("/versions/1.20.1"), javaExecutable).result();
        QVERIFY2(readiness.ready(), qPrintable(readiness.issues.join('\n')));
    }
    // 锁定官方源时缺一个依赖库：该项暂停并给出恢复选择，独立文件照常安装，
    // 不向未授权的 BMCLAPI 发出请求。
    void lockedSourcePausesMissingFileWhileIndependentDownloadsContinue()
    {
        Sample sample;
        const auto libraryUrl = QStringLiteral(
            "https://libraries.minecraft.net/com/example/example/1.0/example-1.0.jar");
        const auto mirrorLibrary = sourceUrl(QUrl(libraryUrl), DownloadSource::BmclApi).toString();
        sample.mirrorAllBodies();
        sample.network.bodies.remove(libraryUrl);
        auto request = sample.request();
        request.source = DownloadSourcePolicy::locked(DownloadSource::Official);
        request.downloadOptions.retries = 0;
        request.downloadOptions.retryDelayMs = 0;
        request.downloadOptions.sourceSwitchDelayMs = 0;
        const auto result = run(request);
        QVERIFY(!result.ok);
        QCOMPARE(result.sourceModeKey, QStringLiteral("official-only"));
        QCOMPARE(result.sourceModeName, QStringLiteral("仅官方源"));
        QCOMPARE(result.paused, 1);
        QCOMPARE(result.pausedFiles.size(), 1);
        QVERIFY(result.pausedFiles.first().contains(QStringLiteral("com.example:example:1.0")));
        QVERIFY(!sample.network.downloadUrls.contains(mirrorLibrary));
        // 独立文件继续完成，失败项只影响它自己。
        QVERIFY(QFileInfo::exists(managedFile(sample, "versions/1.20.1/1.20.1.jar")));
        QVERIFY(QFileInfo::exists(managedFile(sample, "libraries/com/example/example/1.0/"
                                                       "example-1.0-natives-"
                                                       + mcmeta::platformName() + ".jar")));
        QVERIFY(!QFileInfo::exists(
            managedFile(sample, "libraries/com/example/example/1.0/example-1.0.jar")));
        const auto outcome = std::find_if(result.fileOutcomes.begin(), result.fileOutcomes.end(),
                                          [](const DownloadFileOutcome &file) {
                                              return file.relativePath.contains(
                                                  QStringLiteral("example-1.0.jar"));
                                          });
        QVERIFY(outcome != result.fileOutcomes.end());
        QVERIFY(outcome->paused);
        QVERIFY(outcome->failure.contains(QStringLiteral("锁定")));
        QVERIFY(outcome->failure.contains(QStringLiteral("官方源")));
        QVERIFY(outcome->recoveryOptions.contains(DownloadRecovery::Retry));
        QVERIFY(outcome->recoveryOptions.contains(DownloadRecovery::LocalFile));
        QVERIFY(outcome->recoveryOptions.contains(DownloadRecovery::OtherSource));
        QVERIFY(result.error.contains(QStringLiteral("暂停")));
        QVERIFY(result.error.contains(QStringLiteral("本地补件")));
        QVERIFY(result.error.contains(QStringLiteral("仍遵守仅官方源锁定")));
    }

    // 锁定 BMCLAPI 时，BMCLAPI 未镜像的日志配置不向任何来源发请求：
    // 该项暂停说明类别缺项，其他镜像文件继续完成安装。
    void lockedMirrorPausesLoggingConfigAndContinuesIndependentFiles()
    {
        Sample sample;
        sample.mirrorAllBodies();
        const auto loggingUrl = QStringLiteral(
            "https://piston-data.mojang.com/v1/objects/dddd/client-1.12.xml");
        auto request = sample.request();
        request.source = DownloadSourcePolicy::locked(DownloadSource::BmclApi);
        request.downloadOptions.retries = 0;
        request.downloadOptions.retryDelayMs = 0;
        request.downloadOptions.sourceSwitchDelayMs = 0;
        const auto result = run(request);
        QVERIFY(!result.ok);
        QCOMPARE(result.sourceModeKey, QStringLiteral("bmclapi-only"));
        QCOMPARE(result.paused, 1);
        QCOMPARE(result.pausedFiles.size(), 1);
        QVERIFY(result.pausedFiles.first().contains(QStringLiteral("client-1.12.xml")));
        // 日志配置从未向官方源或镜像发出请求：锁定的来源不提供它。
        QVERIFY(!sample.network.downloadUrls.contains(loggingUrl));
        for (const auto &url : sample.network.downloadUrls)
            QVERIFY2(!url.contains(QStringLiteral("mojang.com")), qPrintable(url));
        QVERIFY(QFileInfo::exists(managedFile(sample, "versions/1.20.1/1.20.1.jar")));
        QVERIFY(!QFileInfo::exists(managedFile(sample, "assets/log_configs/client-1.12.xml")));
        QVERIFY(result.plan.notes.join('\n').contains(QStringLiteral("日志配置未由 BMCLAPI 镜像")));
        QVERIFY(result.plan.notes.join('\n').contains(QStringLiteral("锁定来源")));
        const auto outcome = std::find_if(result.fileOutcomes.begin(), result.fileOutcomes.end(),
                                          [](const DownloadFileOutcome &file) {
                                              return file.relativePath.contains(
                                                  QStringLiteral("log_configs"));
                                          });
        QVERIFY(outcome != result.fileOutcomes.end());
        QVERIFY(outcome->paused);
        QVERIFY(outcome->failure.contains(QStringLiteral("BMCLAPI")));
        QVERIFY(outcome->failure.contains(QStringLiteral("日志配置")));
        QVERIFY(outcome->recoveryHint.contains(QStringLiteral("官方源")));
    }

    // 锁定来源缺少版本描述时安装进入可解释的暂停：不猜测文件清单、不请求其他来源，
    // 玩家显式授权「仅为元数据换源」后才继续，文件下载仍遵守锁定。
    void lockedMetadataGateIsAuthenticAndActionable()
    {
        Sample sample;
        sample.mirrorAllBodies();
        const auto versionUrl = QStringLiteral(
            "https://piston-meta.mojang.com/v1/packages/aaaa/1.20.1.json");
        const auto mirrorVersion = sourceUrl(QUrl(versionUrl), DownloadSource::BmclApi).toString();
        sample.network.bodies.remove(versionUrl);
        auto request = sample.request();
        request.source = DownloadSourcePolicy::locked(DownloadSource::Official);

        const auto gated = run(request);
        QVERIFY(!gated.ok);
        QVERIFY(gated.gated);
        QVERIFY(gated.gate.active);
        QCOMPARE(gated.gate.category, QStringLiteral("版本描述"));
        QCOMPARE(gated.gate.locked, DownloadSource::Official);
        QVERIFY(gated.error.contains(QStringLiteral("锁定")));
        QVERIFY(gated.error.contains(QStringLiteral("官方源")));
        QVERIFY(gated.error.contains(QStringLiteral("重试")));
        QVERIFY(gated.error.contains(QStringLiteral("临时改用")));
        QVERIFY(gated.error.contains(QStringLiteral("暂停")));
        // 未授权时只请求锁定来源，BMCLAPI 地址一次也没有请求。
        QVERIFY(sample.network.jsonUrls.contains(versionUrl));
        QVERIFY(!sample.network.jsonUrls.contains(mirrorVersion));
        QCOMPARE(sample.network.downloadRequests, 0);
        QVERIFY(QFileInfo::exists(sample.installRoot) == false
                || !QFileInfo::exists(managedFile(sample, "versions/1.20.1/1.20.1.json")));

        // 玩家授权仅为元数据临时换源：版本描述改从 BMCLAPI 取得一次，
        // 文件仍全部来自锁定的官方源。
        request.allowMetadataSourceSwitch = true;
        const auto installed = run(request);
        QVERIFY2(installed.ok, qPrintable(installed.error + '\n' + installed.failures.join('\n')));
        QVERIFY(installed.notes.join('\n').contains(QStringLiteral("版本描述由BMCLAPI取得")));
        QVERIFY(installed.notes.join('\n').contains(QStringLiteral("仍遵守官方源锁定")));
        QCOMPARE(std::count(sample.network.jsonUrls.begin(), sample.network.jsonUrls.end(),
                            mirrorVersion),
                 1);
        for (const auto &url : sample.network.downloadUrls)
            QVERIFY2(!url.contains(QStringLiteral("bmclapi")), qPrintable(url));
        QVERIFY(QFileInfo::exists(managedFile(sample, "versions/1.20.1/1.20.1.jar")));
    }

    // Java 运行时清单同样遵守锁定：缺清单时安装暂停且不请求另一来源，
    // 授权后只让元数据改用其他来源，Java 文件仍从锁定来源取得。
    void lockedJavaManifestGatePausesWithoutOtherSourceRequest()
    {
        Sample sample;
        sample.mirrorAllBodies();
        const auto allUrl = javaRuntimesUrl();
        const auto mirrorAll = sourceUrl(QUrl(allUrl), DownloadSource::BmclApi).toString();
        sample.network.bodies.remove(allUrl);
        auto request = sample.request(true);
        request.source = DownloadSourcePolicy::locked(DownloadSource::Official);

        const auto gated = run(request);
        QVERIFY(!gated.ok);
        QVERIFY(gated.gated);
        QCOMPARE(gated.gate.category, QStringLiteral("Java 运行时清单"));
        QVERIFY(gated.error.contains(QStringLiteral("锁定")));
        QVERIFY(gated.error.contains(QStringLiteral("官方源")));
        QVERIFY(gated.error.contains(QStringLiteral("暂停")));
        QVERIFY(!sample.network.jsonUrls.contains(mirrorAll));
        for (const auto &url : sample.network.downloadUrls)
            QVERIFY2(!url.contains(QStringLiteral("bmclapi")), qPrintable(url));
        // 游戏文件已安装并保留，Java 未就绪。
        QVERIFY(QFileInfo::exists(managedFile(sample, "versions/1.20.1/1.20.1.jar")));
        QVERIFY(!gated.java.isValid());

        request.allowMetadataSourceSwitch = true;
        const auto installed = run(request);
        QVERIFY2(installed.ok, qPrintable(installed.error + '\n' + installed.failures.join('\n')));
        QVERIFY(installed.java.isValid());
        QVERIFY(installed.notes.join('\n').contains(QStringLiteral("Java 运行时清单由BMCLAPI取得")));
        QVERIFY(installed.notes.join('\n').contains(QStringLiteral("仍遵守官方源锁定")));
        for (const auto &url : sample.network.downloadUrls)
            QVERIFY2(!url.contains(QStringLiteral("bmclapi")), qPrintable(url));
    }

    // 仅为暂停文件临时换源后能走到就绪实例，并核对逐文件实际来源；
    // 之后的新安装仍遵守原锁定，不继承这次授权。
    void temporaryFileSwitchCompletesReadyInstanceAndKeepsLock()
    {
        Sample sample;
        sample.dropLegacyLibrary();
        sample.mirrorAllBodies();
        const auto libraryUrl = QStringLiteral(
            "https://libraries.minecraft.net/com/example/example/1.0/example-1.0.jar");
        const auto mirrorLibrary = sourceUrl(QUrl(libraryUrl), DownloadSource::BmclApi).toString();
        sample.network.bodies.remove(libraryUrl);
        sample.makeSystemJava(QStringLiteral("17.0.2"));
        auto request = sample.request();
        request.source = DownloadSourcePolicy::locked(DownloadSource::Official);
        request.systemJava = sample.temp.filePath("system-jdk");
        request.downloadOptions.retries = 0;
        request.downloadOptions.retryDelayMs = 0;
        request.downloadOptions.sourceSwitchDelayMs = 0;
        const auto paused = run(request);
        QVERIFY(!paused.ok);
        QCOMPARE(paused.paused, 1);
        QVERIFY(!sample.network.downloadUrls.contains(mirrorLibrary));

        // 玩家仅为该依赖库授权临时换源：只有它从 BMCLAPI 取得，其他文件仍是官方源。
        request.downloadOptions.recoveries[QStringLiteral(
            "libraries/com/example/example/1.0/example-1.0.jar")]
            .allowOtherSource = true;
        const auto recovered = run(request);
        QVERIFY2(recovered.ok, qPrintable(recovered.error));
        QCOMPARE(recovered.paused, 0);
        QCOMPARE(recovered.switched, 1);
        QVERIFY2(recovered.sourceSummary.contains(QStringLiteral("BMCLAPI 1 个")),
                 qPrintable(recovered.sourceSummary));
        QVERIFY2(recovered.sourceSummary.contains(QStringLiteral("1 个文件已换源")),
                 qPrintable(recovered.sourceSummary));
        QCOMPARE(sample.network.downloadAttempts.value(mirrorLibrary), 1);
        const auto switched = std::find_if(
            recovered.fileOutcomes.begin(), recovered.fileOutcomes.end(),
            [](const DownloadFileOutcome &file) { return file.label.contains(QStringLiteral("example:1.0"))
                                                     && !file.label.contains(QStringLiteral("natives")); });
        QVERIFY(switched != recovered.fileOutcomes.end());
        QCOMPARE(switched->source, DownloadSource::BmclApi);
        QVERIFY(switched->switched);
        QCOMPARE(switched->resolvedUrl, mirrorLibrary);
        for (const auto &url : sample.network.downloadUrls) {
            if (url == mirrorLibrary) continue;
            QVERIFY2(!url.contains(QStringLiteral("bmclapi")), qPrintable(url));
        }
        const auto readiness =
            checkLocalGame(recovered.versionDirectory, sample.temp.filePath("system-jdk"))
                .result();
        QVERIFY2(readiness.ready(), qPrintable(readiness.issues.join('\n')));

        // 新任务没有这次授权：另一个缺项再次暂停，不继续使用 BMCLAPI。
        const auto clientUrl = QStringLiteral(
            "https://piston-data.mojang.com/v1/objects/cccc/client.jar");
        const auto mirrorClient = sourceUrl(QUrl(clientUrl), DownloadSource::BmclApi).toString();
        sample.network.bodies.remove(clientUrl);
        QFile::remove(sample.installRoot + "/versions/1.20.1/1.20.1.jar");
        auto later = sample.request();
        later.source = DownloadSourcePolicy::locked(DownloadSource::Official);
        later.systemJava = sample.temp.filePath("system-jdk");
        later.downloadOptions.retries = 0;
        later.downloadOptions.retryDelayMs = 0;
        later.downloadOptions.sourceSwitchDelayMs = 0;
        const auto laterPaused = run(later);
        QVERIFY(!laterPaused.ok);
        QVERIFY(laterPaused.paused >= 1);
        QVERIFY(!sample.network.downloadUrls.contains(mirrorClient));
    }

    // 本地补件通过 SHA1/大小校验后补齐目标并走到就绪实例；
    // 校验不符的本地文件不会写入目标，也不会触发任何来源请求。
    void verifiedLocalFileCompletesReadyInstance()
    {
        Sample sample;
        sample.dropLegacyLibrary();
        sample.makeSystemJava(QStringLiteral("17.0.2"));
        const auto libraryUrl = QStringLiteral(
            "https://libraries.minecraft.net/com/example/example/1.0/example-1.0.jar");
        const auto mirrorLibrary = sourceUrl(QUrl(libraryUrl), DownloadSource::BmclApi).toString();
        sample.network.bodies.remove(libraryUrl);
        sample.mirrorAllBodies();
        const auto relative = QStringLiteral("libraries/com/example/example/1.0/example-1.0.jar");
        const auto wrongPath = sample.temp.filePath("wrong.jar");
        writeFile(wrongPath, QByteArray(sample.library.size(), 'w'));
        const auto goodPath = sample.temp.filePath("good.jar");
        writeFile(goodPath, sample.library);
        auto request = sample.request();
        request.source = DownloadSourcePolicy::locked(DownloadSource::Official);
        request.systemJava = sample.temp.filePath("system-jdk");
        request.downloadOptions.retries = 0;
        request.downloadOptions.retryDelayMs = 0;
        request.downloadOptions.sourceSwitchDelayMs = 0;
        request.downloadOptions.recoveries[relative].localFile = wrongPath;
        const auto rejected = run(request);
        QVERIFY(!rejected.ok);
        QCOMPARE(rejected.paused, 1);
        QVERIFY(!QFileInfo::exists(sample.installRoot + "/" + relative));
        QVERIFY(!sample.network.downloadUrls.contains(mirrorLibrary));

        request.downloadOptions.recoveries[relative].localFile = goodPath;
        const auto supplied = run(request);
        QVERIFY2(supplied.ok, qPrintable(supplied.error));
        QCOMPARE(supplied.local, 1);
        QCOMPARE(supplied.paused, 0);
        QVERIFY2(supplied.sourceSummary.contains(QStringLiteral("本地补件 1 个")),
                 qPrintable(supplied.sourceSummary));
        QVERIFY2(supplied.notes.join(QStringLiteral("\n"))
                     .contains(QStringLiteral("实际来源：") + supplied.sourceSummary),
                 qPrintable(supplied.sourceSummary));
        QCOMPARE(readFile(sample.installRoot + "/" + relative), sample.library);
        QVERIFY(!sample.network.downloadUrls.contains(mirrorLibrary));
        const auto readiness =
            checkLocalGame(supplied.versionDirectory, sample.temp.filePath("system-jdk"))
                .result();
        QVERIFY2(readiness.ready(), qPrintable(readiness.issues.join('\n')));
    }

    // 工单 02：版本描述（缓存缺失）与 Java 运行时清单无依赖，真实安装路径用同一批次并行取回。
    void metadataPrefetchRunsVersionAndJavaManifestConcurrently()
    {
        Sample sample;
        sample.network.jsonDelayMs = 60;
        const auto result = run(sample.request(true));
        QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
        QVERIFY2(sample.network.jsonUrls.contains(sample.version.url.toString()),
                 qPrintable(sample.network.jsonUrls.join('\n')));
        QVERIFY2(sample.network.jsonUrls.contains(javaRuntimesUrl()),
                 qPrintable(sample.network.jsonUrls.join('\n')));
        QVERIFY2(sample.network.jsonMaxInFlight >= 2,
                 qPrintable(QString("jsonMaxInFlight=%1").arg(sample.network.jsonMaxInFlight)));
    }

    // 工单 02：Java 运行时下载与游戏文件下载在安装阶段重叠执行，不再严格串行。
    void javaRuntimeDownloadOverlapsWithGameFiles()
    {
        Sample sample;
        // 每个请求延迟 120 ms：游戏文件与 Java 下载都有足够长的窗口重叠。
        sample.network.downloadDelayMs = 120;
        const auto result = run(sample.request(true));
        QVERIFY2(result.ok, qPrintable(result.error + '\n' + result.failures.join('\n')));
        QVERIFY(result.javaDownloaded);
        QVERIFY2(sample.network.maxOverlappedGameAndJava >= 1,
                 qPrintable(QString("maxOverlappedGameAndJava=%1")
                                .arg(sample.network.maxOverlappedGameAndJava)));
        QCOMPARE(sample.network.downloadInFlight, 0);
        QVERIFY(sample.network.downloadMaxInFlight <= 32);
    }

    // 工单 02：下载中取消 → 尽快返回 cancelled=true、不视为失败、无残余在途请求，
    // 已完成文件保留，再次安装（新令牌）可续传完成。
    void cancellationDuringDownloadReturnsCancelledAndKeepsResumableState()
    {
        Sample sample;
        sample.network.downloadDelayMs = 30;
        InstallRequest request = sample.request(true);
        DownloadCancelPtr token = std::make_shared<DownloadCancel>();
        request.cancel = token;
        QElapsedTimer timer;
        timer.start();
        QFuture<InstallResult> future = installVersion(request);
        for (int i = 0; i < 400 && sample.network.downloadRequests == 0; ++i) QThread::msleep(5);
        QVERIFY2(sample.network.downloadRequests > 0, "安装应已进入下载阶段");
        token->cancel();
        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 5000);
        const auto cancelled = future.result();
        QVERIFY2(cancelled.cancelled, qPrintable(cancelled.error));
        QVERIFY(!cancelled.ok);
        QCOMPARE(cancelled.error, QString("已取消"));
        QVERIFY(cancelled.failures.isEmpty());
        QVERIFY(cancelled.recoveryActions.isEmpty());
        QVERIFY2(timer.elapsed() < 4000, qPrintable(QString("cancel took %1 ms").arg(timer.elapsed())));
        // 取消返回时后台 Java 线程与在途下载都已收尾；未完成的客户端没有被当成已安装。
        QCOMPARE(sample.network.downloadInFlight, 0);
        QVERIFY(!QFileInfo::exists(managedFile(sample, "versions/1.20.1/1.20.1.jar")));

        // 再次安装：新令牌不取消，已完成的幂等写入与下载可继续完成。
        const auto second = run(sample.request(true));
        QVERIFY2(second.ok, qPrintable(second.error + '\n' + second.failures.join('\n')));
        QVERIFY(!second.cancelled);
        QVERIFY(QFileInfo::exists(managedFile(sample, "versions/1.20.1/1.20.1.jar")));
        QCOMPARE(sample.network.downloadInFlight, 0);
    }

    // 工单 02：元数据阶段取消 → 立即中止在途取数并返回已取消，不误报缺项/锁定 gating。
    void cancellationDuringMetadataReturnsCancelledWithoutGating()
    {
        Sample sample;
        sample.network.jsonDelayMs = 200;
        InstallRequest request = sample.request(true);
        DownloadCancelPtr token = std::make_shared<DownloadCancel>();
        request.cancel = token;
        QElapsedTimer timer;
        timer.start();
        QFuture<InstallResult> future = installVersion(request);
        QThread::msleep(40);
        token->cancel();
        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 4000);
        const auto result = future.result();
        QVERIFY2(timer.elapsed() < 2000, qPrintable(QString("cancel took %1 ms").arg(timer.elapsed())));
        QVERIFY(result.cancelled);
        QVERIFY(!result.ok);
        QVERIFY(!result.gated);
        QCOMPARE(result.error, QString("已取消"));
        QCOMPARE(result.downloaded, 0);
        QCOMPARE(sample.network.downloadRequests, 0);
        QVERIFY(!QFileInfo::exists(managedFile(sample, "versions/1.20.1/1.20.1.json")));
    }
};

QTEST_MAIN(TestInstall)
#include "tst_install.moc"
