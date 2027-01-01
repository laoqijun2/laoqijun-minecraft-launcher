#include "java.h"

#include "download.h"
#include "i18n.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <algorithm>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSharedPointer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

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

QString runtimeUrl(const QString &name)
{
    return QStringLiteral("https://piston-data.mojang.com/v1/objects/") + name;
}

// 与本机不同的架构，用于制造架构不符。
QString oppositeArchitecture()
{
    return mcmeta::nativeArchitecture() == QStringLiteral("arm64") ? QStringLiteral("amd64")
                                                                    : QStringLiteral("aarch64");
}

// 在临时目录里造一个可识别的 Java 运行时：bin/java 与 release 文件。
QString writeRuntime(const QTemporaryDir &temp, const QString &relative, const QString &version,
                     const QString &architecture)
{
    const auto directory = temp.filePath(relative);
    const auto executable = directory + "/bin/java";
    writeFile(executable, "#!/bin/sh\nexit 0\n");
    QFile::setPermissions(executable, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                          | QFileDevice::ExeOwner);
    writeFile(directory + "/release",
              QStringLiteral("JAVA_VERSION=\"%1\"\nOS_ARCH=\"%2\"\n")
                  .arg(version, architecture)
                  .toUtf8());
    return executable;
}

// 造一个版本目录：versions/<id>/<id>.json。
QString writeVersion(const QTemporaryDir &temp, const QString &id, const QByteArray &description)
{
    const auto directory = temp.filePath("game/versions/" + id);
    writeFile(directory + '/' + id + ".json", description);
    return directory;
}

void writeLe16(QByteArray &bytes, int offset, quint16 value)
{
    bytes[offset] = static_cast<char>(value & 0xff);
    bytes[offset + 1] = static_cast<char>((value >> 8) & 0xff);
}

void writeLe32(QByteArray &bytes, int offset, quint32 value)
{
    bytes[offset] = static_cast<char>(value & 0xff);
    bytes[offset + 1] = static_cast<char>((value >> 8) & 0xff);
    bytes[offset + 2] = static_cast<char>((value >> 16) & 0xff);
    bytes[offset + 3] = static_cast<char>((value >> 24) & 0xff);
}

void writeBe32(QByteArray &bytes, int offset, quint32 value)
{
    bytes[offset] = static_cast<char>((value >> 24) & 0xff);
    bytes[offset + 1] = static_cast<char>((value >> 16) & 0xff);
    bytes[offset + 2] = static_cast<char>((value >> 8) & 0xff);
    bytes[offset + 3] = static_cast<char>(value & 0xff);
}

// 只写文件头的可执行文件夹具：足以让平台元数据识别工作，不会被执行。
QByteArray elfHeader(quint16 machine, bool bigEndian = false)
{
    QByteArray bytes(64, '\0');
    bytes[0] = static_cast<char>(0x7f);
    bytes[1] = 'E';
    bytes[2] = 'L';
    bytes[3] = 'F';
    bytes[4] = 2;  // 64 位
    bytes[5] = bigEndian ? 2 : 1;
    if (bigEndian) {
        bytes[18] = static_cast<char>((machine >> 8) & 0xff);
        bytes[19] = static_cast<char>(machine & 0xff);
    } else {
        writeLe16(bytes, 18, machine);
    }
    return bytes;
}

QByteArray peHeader(quint16 machine)
{
    QByteArray bytes(256, '\0');
    bytes[0] = 'M';
    bytes[1] = 'Z';
    constexpr int peOffset = 0x40;
    writeLe32(bytes, 0x3c, peOffset);
    bytes[peOffset] = 'P';
    bytes[peOffset + 1] = 'E';
    bytes[peOffset + 2] = '\0';
    bytes[peOffset + 3] = '\0';
    writeLe16(bytes, peOffset + 4, machine);
    return bytes;
}

QByteArray machoHeader(quint32 cpuType)
{
    QByteArray bytes(32, '\0');
    writeLe32(bytes, 0, 0xfeedfacf);  // 64 位小端
    writeLe32(bytes, 4, cpuType);
    return bytes;
}

QByteArray fatMachoHeader(const QVector<quint32> &cpuTypes)
{
    QByteArray bytes(8 + cpuTypes.size() * 20 + 8, '\0');
    writeBe32(bytes, 0, 0xcafebabe);
    writeBe32(bytes, 4, static_cast<quint32>(cpuTypes.size()));
    for (int index = 0; index < cpuTypes.size(); ++index)
        writeBe32(bytes, 8 + index * 20, cpuTypes.at(index));
    return bytes;
}

quint16 elfMachineForArchitecture(const QString &architecture)
{
    return architecture == QStringLiteral("arm64") ? 0xb7 : 0x3e;
}

class FakeNetwork {
public:
    QHash<QString, QByteArray> bodies;  // url 字符串 -> 内容
    QStringList urls;
    int requests = 0;

    DownloadFetch fetch()
    {
        return [this](const QUrl &url, const DownloadResume &resume, DownloadResponse *response,
                      QString *error) {
            QMutexLocker lock(mutex.data());
            ++requests;
            urls << url.toString();
            if (!bodies.contains(url.toString())) {
                *error = QStringLiteral("HTTP 404：%1").arg(url.toString());
                return false;
            }
            const auto content = bodies.value(url.toString());
            const auto offset = resume.offset;
            if (offset > 0) {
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
            response->totalSize = content.size();
            return true;
        };
    }

    int count() const { return requests; }

private:
    QSharedPointer<QMutex> mutex = QSharedPointer<QMutex>::create();
};

struct Sample {
    QTemporaryDir temp;
    QByteArray manifest;
    QJsonObject all;
    QString javaRoot = temp.filePath("java");
    QString javaVersion = QStringLiteral("17.0.21.1");
    QByteArray release;

    Sample()
    {
        release = QStringLiteral("JAVA_VERSION=\"%1\"\nOS_ARCH=\"amd64\"\n")
                      .arg(javaVersion)
                      .toUtf8();
        const QByteArray javaBytes = "#!/bin/sh\necho fake java\n";
        const QByteArray modules = "jimage modules";
        const QByteArray license = "license text";

        QJsonObject files;
        files.insert(QStringLiteral("bin"), QJsonObject{{"type", "directory"}});
        files.insert(QStringLiteral("legal"), QJsonObject{{"type", "directory"}});
        files.insert(QStringLiteral("legal/java.base"), QJsonObject{{"type", "directory"}});
        files.insert(QStringLiteral("legal/java.base/LICENSE"),
                     QJsonObject{{"type", "file"},
                                 {"downloads", QJsonObject{{"raw", QJsonObject{
                                     {"url", runtimeUrl(QStringLiteral("license"))},
                                     {"sha1", QString::fromLatin1(digest(license))},
                                     {"size", license.size()}}}}}});
        files.insert(QStringLiteral("legal/java.compiler"),
                     QJsonObject{{"type", "directory"}});
        files.insert(QStringLiteral("legal/java.compiler/COPY"),
                     QJsonObject{{"type", "link"}, {"target", "../java.base/LICENSE"}});
        files.insert(QStringLiteral("lib"), QJsonObject{{"type", "directory"}});
        files.insert(QStringLiteral("lib/modules"),
                     QJsonObject{{"type", "file"},
                                 {"downloads", QJsonObject{{"raw", QJsonObject{
                                     {"url", runtimeUrl(QStringLiteral("modules"))},
                                     {"sha1", QString::fromLatin1(digest(modules))},
                                     {"size", modules.size()}}}}}});
        files.insert(QStringLiteral("bin/java"),
                     QJsonObject{{"type", "file"}, {"executable", true},
                                 {"downloads", QJsonObject{{"raw", QJsonObject{
                                     {"url", runtimeUrl(QStringLiteral("java"))},
                                     {"sha1", QString::fromLatin1(digest(javaBytes))},
                                     {"size", javaBytes.size()}}}}}});
        files.insert(QStringLiteral("release"),
                     QJsonObject{{"type", "file"},
                                 {"downloads", QJsonObject{{"raw", QJsonObject{
                                     {"url", runtimeUrl(QStringLiteral("release"))},
                                     {"sha1", QString::fromLatin1(digest(release))},
                                     {"size", release.size()}}}}}});
        manifest = QJsonDocument(QJsonObject{{"files", files}}).toJson();

        all = QJsonObject{
            {"linux",
             QJsonObject{
                 {"java-runtime-gamma",
                  QJsonArray{QJsonObject{
                      {"version", QJsonObject{{"name", "17.0.21.1-1"}}},
                      {"manifest", QJsonObject{{"url", QStringLiteral("https://piston-meta.mojang.com/v1/packages/abc/manifest.json")},
                                               {"sha1", QString::fromLatin1(digest(manifest))},
                                               {"size", manifest.size()}}},
                      {"availability", QJsonObject{{"progress", 100}}}}}},
                 {"java-runtime-delta",
                  QJsonArray{QJsonObject{
                      {"version", QJsonObject{{"name", "21.0.13.1-1"}}},
                      {"manifest", QJsonObject{{"url", QStringLiteral("https://piston-meta.mojang.com/v1/packages/delta/manifest.json")},
                                               {"sha1", QString::fromLatin1(digest(manifest))},
                                               {"size", manifest.size()}}}}}},
                 {"jre-legacy",
                  QJsonArray{QJsonObject{
                      {"version", QJsonObject{{"name", "8u202"}}},
                      {"manifest", QJsonObject{{"url", QStringLiteral("https://piston-meta.mojang.com/v1/packages/legacy/manifest.json")},
                                               {"sha1", QString::fromLatin1(digest(manifest))},
                                               {"size", manifest.size()}}}}}},
                 {"java-runtime-beta",
                  QJsonArray{QJsonObject{
                      {"version", QJsonObject{{"name", "16.0.1.9.1"}}},
                      {"manifest", QJsonObject{{"url", QStringLiteral("https://piston-meta.mojang.com/v1/packages/beta/manifest.json")},
                                               {"sha1", QString::fromLatin1(digest(manifest))},
                                               {"size", manifest.size()}}}}}},
                 {"java-runtime-epsilon",
                  QJsonArray{QJsonObject{
                      {"version", QJsonObject{{"name", "25.0.5.1-1"}}},
                      {"manifest", QJsonObject{{"url", QStringLiteral("https://piston-meta.mojang.com/v1/packages/epsilon/manifest.json")},
                                               {"sha1", QString::fromLatin1(digest(manifest))},
                                               {"size", manifest.size()}}}}}}}},
            {"mac-os-arm64",
             QJsonObject{
                 {"java-runtime-gamma",
                  QJsonArray{QJsonObject{
                      {"version", QJsonObject{{"name", "17.0.21.1-1"}}},
                      {"manifest", QJsonObject{{"url", QStringLiteral("https://piston-meta.mojang.com/v1/packages/mac/manifest.json")},
                                               {"sha1", QString::fromLatin1(digest(manifest))},
                                               {"size", manifest.size()}}}}}}}}};

        Q_UNUSED(modules);
        Q_UNUSED(javaBytes);
    }

    FakeNetwork network() const
    {
        FakeNetwork fake;
        fake.bodies.insert(QStringLiteral("https://piston-meta.mojang.com/v1/packages/abc/manifest.json"),
                           manifest);
        fake.bodies.insert(QStringLiteral("https://piston-meta.mojang.com/v1/packages/delta/manifest.json"),
                           manifest);
        fake.bodies.insert(QStringLiteral("https://piston-meta.mojang.com/v1/packages/legacy/manifest.json"),
                           manifest);
        fake.bodies.insert(QStringLiteral("https://piston-meta.mojang.com/v1/packages/beta/manifest.json"),
                           manifest);
        fake.bodies.insert(QStringLiteral("https://piston-meta.mojang.com/v1/packages/epsilon/manifest.json"),
                           manifest);
        fake.bodies.insert(runtimeUrl(QStringLiteral("java")), "#!/bin/sh\necho fake java\n");
        fake.bodies.insert(runtimeUrl(QStringLiteral("modules")), "jimage modules");
        fake.bodies.insert(runtimeUrl(QStringLiteral("license")), "license text");
        fake.bodies.insert(runtimeUrl(QStringLiteral("release")), release);
        return fake;
    }
};

} // namespace

class TestJava : public QObject {
    Q_OBJECT

private slots:
    void mapsPlatformsToRuntimeKeys()
    {
        QString error;
        QCOMPARE(javaPlatformKey(QStringLiteral("linux"), QStringLiteral("x86_64")),
                 QStringLiteral("linux"));
        QCOMPARE(javaPlatformKey(QStringLiteral("linux"), QStringLiteral("x86")),
                 QStringLiteral("linux-i386"));
        QCOMPARE(javaPlatformKey(QStringLiteral("osx"), QStringLiteral("arm64")),
                 QStringLiteral("mac-os-arm64"));
        QCOMPARE(javaPlatformKey(QStringLiteral("windows"), QStringLiteral("amd64")),
                 QStringLiteral("windows-x64"));
        QCOMPARE(javaPlatformKey(QStringLiteral("windows"), QStringLiteral("arm64")),
                 QStringLiteral("windows-arm64"));
        QCOMPARE(javaPlatformKey(QStringLiteral("linux"), QStringLiteral("arm64"), &error),
                 QString());
        QVERIFY(error.contains(QStringLiteral("官方未提供")));
    }

    void parsesMajorFromVersionNames()
    {
        QCOMPARE(javaMajorFromVersion(QStringLiteral("17.0.21.1-1")), 17);
        QCOMPARE(javaMajorFromVersion(QStringLiteral("1.8.0_202")), 8);
        QCOMPARE(javaMajorFromVersion(QStringLiteral("8u202")), 8);
        QCOMPARE(javaMajorFromVersion(QStringLiteral("25.0.5.1-1")), 25);
        QCOMPARE(javaMajorFromVersion(QStringLiteral("16.0.1.9.1")), 16);
        QCOMPARE(javaMajorFromVersion(QStringLiteral("unknown")), 0);
    }

    void parsesRuntimesForPlatform()
    {
        Sample sample;
        const auto body = QJsonDocument(sample.all).toJson();
        QString error;
        const auto entries = parseJavaRuntimes(body, QStringLiteral("linux"), &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(entries.size(), 5);
        QCOMPARE(entries.at(0).platformKey, QStringLiteral("linux"));

        QVERIFY(parseJavaRuntimes(body, QStringLiteral("linux-arm64"), &error).isEmpty());
        QVERIFY(error.contains(QStringLiteral("linux-arm64")));
    }

    void choosesDeclaredComponentThenMajor()
    {
        Sample sample;
        const auto entries =
            parseJavaRuntimes(QJsonDocument(sample.all).toJson(), QStringLiteral("linux"));
        JavaRuntimeEntry chosen;
        QString error;
        QVERIFY(chooseJavaRuntime(entries, QStringLiteral("java-runtime-gamma"), 17, &chosen,
                                  &error));
        QCOMPARE(chosen.component, QStringLiteral("java-runtime-gamma"));
        // 声明的组件与主版本不符时回落到按主版本选择。
        QVERIFY(chooseJavaRuntime(entries, QStringLiteral("java-runtime-gamma"), 8, &chosen, &error));
        QCOMPARE(chosen.component, QStringLiteral("jre-legacy"));
        QVERIFY(chooseJavaRuntime(entries, QStringLiteral("java-runtime-delta"), 21, &chosen,
                                  &error));
        QCOMPARE(chosen.major, 21);
        // Java 16 与 25 的代表性声明也能按主版本选中。
        QVERIFY(chooseJavaRuntime(entries, QStringLiteral("java-runtime-beta"), 16, &chosen,
                                  &error));
        QCOMPARE(chosen.major, 16);
        QVERIFY(chooseJavaRuntime(entries, QStringLiteral("java-runtime-epsilon"), 25, &chosen,
                                  &error));
        QCOMPARE(chosen.major, 25);
        QVERIFY(chooseJavaRuntime(entries, QString(), 8, &chosen, &error));
        QCOMPARE(chosen.component, QStringLiteral("jre-legacy"));
        QVERIFY(!chooseJavaRuntime(entries, QStringLiteral("java-runtime-gamma"), 30, &chosen,
                                   &error));
        QVERIFY(error.contains(QStringLiteral("30")));
    }

    void installsRuntimeFilesLinksAndExecutableBit()
    {
        Sample sample;
        const auto entries =
            parseJavaRuntimes(QJsonDocument(sample.all).toJson(), QStringLiteral("linux"));
        JavaRuntimeEntry chosen;
        QVERIFY(chooseJavaRuntime(entries, QStringLiteral("java-runtime-gamma"), 17, &chosen));

        FakeNetwork fake = sample.network();
        JavaInstallRequest request;
        request.runtime = chosen;
        request.javaRoot = sample.javaRoot;
        request.fetch = fake.fetch();
        auto result = installJavaRuntime(request);
        result.waitForFinished();
        const auto installed = result.result();
        QVERIFY2(installed.ok(), qPrintable(installed.error));
        QCOMPARE(installed.reused, false);
        QCOMPARE(installed.files, 4);
        QCOMPARE(installed.runtime.major, 17);
        QCOMPARE(installed.runtime.component, QStringLiteral("java-runtime-gamma"));
        QCOMPARE(installed.runtime.source, QStringLiteral("managed"));
        const QFileInfo java(installed.runtime.executable);
        QVERIFY(java.isFile());
        QVERIFY(java.isExecutable());
        QCOMPARE(java.fileName(), QStringLiteral("java"));
        QCOMPARE(QFileInfo(java.absolutePath() + "/../lib/modules").size(), 14);
        const QFileInfo copy(installed.runtime.directory + "/legal/java.compiler/COPY");
        QVERIFY(copy.isSymLink());
        QCOMPARE(readFile(copy.absoluteFilePath()), QByteArray("license text"));
        QCOMPARE(javaMajorFromVersion(installed.runtime.version), 17);
        QVERIFY(QFileInfo::exists(installed.runtime.directory
                                  + "/.launcher-runtime.json"));
    }

    void reusesInstalledRuntimeWithoutNetwork()
    {
        Sample sample;
        const auto entries =
            parseJavaRuntimes(QJsonDocument(sample.all).toJson(), QStringLiteral("linux"));
        JavaRuntimeEntry chosen;
        QVERIFY(chooseJavaRuntime(entries, QStringLiteral("java-runtime-gamma"), 17, &chosen));
        FakeNetwork fake = sample.network();
        JavaInstallRequest request;
        request.runtime = chosen;
        request.javaRoot = sample.javaRoot;
        request.fetch = fake.fetch();
        auto first = installJavaRuntime(request);
        first.waitForFinished();
        QVERIFY(first.result().ok());
        const int before = fake.count();

        auto second = installJavaRuntime(request);
        second.waitForFinished();
        const auto reused = second.result();
        QVERIFY2(reused.ok(), qPrintable(reused.error));
        QVERIFY(reused.reused);
        QCOMPARE(reused.runtime.executable, first.result().runtime.executable);
        QCOMPARE(fake.count(), before);
    }

    void rejectsManifestWithWrongHash()
    {
        Sample sample;
        const auto entries =
            parseJavaRuntimes(QJsonDocument(sample.all).toJson(), QStringLiteral("linux"));
        JavaRuntimeEntry chosen;
        QVERIFY(chooseJavaRuntime(entries, QStringLiteral("java-runtime-gamma"), 17, &chosen));
        chosen.manifestSha1 = QStringLiteral("0000000000000000000000000000000000000000");
        FakeNetwork fake = sample.network();
        JavaInstallRequest request;
        request.runtime = chosen;
        request.javaRoot = sample.javaRoot;
        request.fetch = fake.fetch();
        auto result = installJavaRuntime(request);
        result.waitForFinished();
        QVERIFY(!result.result().ok());
        QVERIFY(result.result().error.contains(QStringLiteral("SHA1")));
        QVERIFY(!QFileInfo::exists(sample.javaRoot + "/java-runtime-gamma-linux/bin/java"));
    }

    void recoversAfterManifestFailure()
    {
        Sample sample;
        const auto entries =
            parseJavaRuntimes(QJsonDocument(sample.all).toJson(), QStringLiteral("linux"));
        JavaRuntimeEntry chosen;
        QVERIFY(chooseJavaRuntime(entries, QStringLiteral("java-runtime-gamma"), 17, &chosen));
        FakeNetwork fake = sample.network();
        JavaInstallRequest request;
        request.runtime = chosen;
        request.javaRoot = sample.javaRoot;
        request.fetch = fake.fetch();
        request.runtime.manifestSha1 =
            QStringLiteral("0000000000000000000000000000000000000000");
        auto failed = installJavaRuntime(request);
        failed.waitForFinished();
        QVERIFY(!failed.result().ok());
        // 修正声明后重试：同一目录继续完成安装并可被识别。
        request.runtime.manifestSha1 = chosen.manifestSha1;
        auto retried = installJavaRuntime(request);
        retried.waitForFinished();
        QVERIFY2(retried.result().ok(), qPrintable(retried.result().error));
        QVERIFY(QFileInfo(retried.result().runtime.executable).isExecutable());
        QVERIFY(findManagedJava(sample.javaRoot, QStringLiteral("java-runtime-gamma"), 17)
                    .isValid());
    }

    void inspectsSystemJavaAndChecksRequirements()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto executable = temp.filePath("jdk/bin/java");
        writeFile(executable, "#!/bin/sh\n");
        QFile::setPermissions(executable, QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        writeFile(temp.filePath("jdk/release"),
                  "JAVA_VERSION=\"27.0.1\"\nOS_ARCH=\"amd64\"\n");
        QString error;
        const auto runtime = inspectJava(temp.filePath("jdk"), &error);
        QVERIFY2(runtime.isValid(), qPrintable(error));
        QCOMPARE(runtime.major, 27);
        QVERIFY(javaSatisfies(runtime, 17));
        QVERIFY(!javaSatisfies(runtime, 8));
        QCOMPARE(runtime.source, QStringLiteral("system"));
    }

    void inspectsJavaThroughSymlink()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto executable = temp.filePath("jdk/bin/java");
        writeFile(executable, "#!/bin/sh\n");
        QFile::setPermissions(executable, QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        writeFile(temp.filePath("jdk/release"),
                  "JAVA_VERSION=\"17.0.21.1\"\nOS_ARCH=\"amd64\"\n");
        const auto link = temp.filePath("bin/java");
        QDir().mkpath(temp.filePath("bin"));
        QVERIFY(QFile::link(executable, link));
        const auto runtime = inspectJava(link);
        QVERIFY(runtime.isValid());
        QCOMPARE(runtime.major, 17);
        QCOMPARE(runtime.directory, QDir::cleanPath(temp.filePath("jdk")));
    }

    void readsJavaRequirementFromVersionDescription()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QString error;
        const auto modern = writeVersion(
            temp, QStringLiteral("1.20.1"),
            QJsonDocument(QJsonObject{
                {"id", "1.20.1"},
                {"javaVersion", QJsonObject{{"majorVersion", 17},
                                            {"component", "java-runtime-gamma"}}}}).toJson());
        JavaRequirement requirement;
        QVERIFY2(readJavaRequirement(modern, &requirement, &error), qPrintable(error));
        QCOMPARE(requirement.major, 17);
        QCOMPARE(requirement.component, QStringLiteral("java-runtime-gamma"));
        QCOMPARE(requirement.architecture, mcmeta::nativeArchitecture());
        QVERIFY(requirement.declared);
        QCOMPARE(requirement.basis, QStringLiteral("版本描述 javaVersion"));

        // 没有 javaVersion 声明的旧版本不猜测要求：明确说明无法确定，而不是默认放行。
        const auto legacy = writeVersion(
            temp, QStringLiteral("1.12.2"),
            QJsonDocument(QJsonObject{{"id", "1.12.2"}}).toJson());
        JavaRequirement unknown;
        QVERIFY(!readJavaRequirement(legacy, &unknown, &error));
        QVERIFY(error.contains(QStringLiteral("Java")));
        // 未声明时明确标记需要旧版兜底依据（工单 14），而不是默认当成已声明。
        QVERIFY(!unknown.declared);

        // 2013 年的旧格式版本（有 minecraftArguments、无 javaVersion）使用工单 14
        // 记录的 Java 8 兜底；declared=false 让界面继续提示这是兜底依据。
        const auto old = writeVersion(
            temp, QStringLiteral("1.6.4"),
            QJsonDocument(QJsonObject{
                {"id", "1.6.4"},
                {"minecraftArguments", "--username ${auth_player_name}"}}).toJson());
        JavaRequirement fallback;
        QVERIFY2(readJavaRequirement(old, &fallback, &error), qPrintable(error));
        QCOMPARE(fallback.major, 8);
        QCOMPARE(fallback.component, QStringLiteral("jre-legacy"));
        QCOMPARE(fallback.architecture, mcmeta::nativeArchitecture());
        QVERIFY(!fallback.declared);
        QVERIFY(!fallback.basis.isEmpty());

        // 版本描述不存在时同样说明原因。
        QVERIFY(!readJavaRequirement(temp.filePath("game/versions/不存在"), &unknown, &error));
        QVERIFY(!error.isEmpty());
    }

    void verifiesRuntimeVersionAndArchitecture()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        JavaRequirement requirement{17, QString(), mcmeta::nativeArchitecture()};

        // 满足要求：返回实际版本与架构，界面据此展示生效的运行时。
        const auto good = writeRuntime(temp, "jdk17", "17.0.21.1", mcmeta::nativeArchitecture());
        const auto verified = verifyJavaRuntime(good, requirement);
        QVERIFY2(verified.ok, qPrintable(verified.message));
        QCOMPARE(verified.problem, JavaProblem::None);
        QCOMPARE(verified.runtime.major, 17);
        QCOMPARE(verified.runtime.architecture, mcmeta::nativeArchitecture());
        QVERIFY(describeJavaRuntime(verified.runtime).contains(QStringLiteral("17.0.21.1")));
        QVERIFY(describeJavaRuntime(verified.runtime).contains(mcmeta::nativeArchitecture()));

        // Java 16 及以上的游戏接受更新的运行时。
        QVERIFY(verifyJavaRuntime(writeRuntime(temp, "jdk21", "21.0.13.1",
                                               mcmeta::nativeArchitecture()),
                                  requirement).ok);

        // 版本不符：说明游戏要求与实际版本，并保留实际版本供界面展示。
        const auto old = verifyJavaRuntime(writeRuntime(temp, "jdk8", "1.8.0_202",
                                                        mcmeta::nativeArchitecture()),
                                           requirement);
        QVERIFY(!old.ok);
        QCOMPARE(old.problem, JavaProblem::VersionMismatch);
        QVERIFY(old.message.contains(QStringLiteral("17")));
        QVERIFY(old.message.contains(QStringLiteral("8")));
        QCOMPARE(old.runtime.major, 8);

        // Java 8 游戏要求 Java 8 本身。
        JavaRequirement legacy{8, QString(), mcmeta::nativeArchitecture()};
        QVERIFY(verifyJavaRuntime(writeRuntime(temp, "jdk8-legacy", "1.8.0_202",
                                               mcmeta::nativeArchitecture()),
                                  legacy).ok);
        QVERIFY(!verifyJavaRuntime(good, legacy).ok);

        // 架构不符：指出运行时架构与本机架构。
        const auto foreign = verifyJavaRuntime(writeRuntime(temp, "jdk17-foreign", "17.0.21.1",
                                                            oppositeArchitecture()),
                                               requirement);
        QVERIFY(!foreign.ok);
        QCOMPARE(foreign.problem, JavaProblem::ArchitectureMismatch);
        QVERIFY(foreign.message.contains(QStringLiteral("架构")));
        QVERIFY(foreign.message.contains(mcmeta::nativeArchitecture()));

        // 缺失：指定的运行时文件已不存在。
        const auto missingPath = writeRuntime(temp, "jdk-missing", "17.0.21.1",
                                              mcmeta::nativeArchitecture());
        QVERIFY(QFile::remove(missingPath));
        const auto missing = verifyJavaRuntime(missingPath, requirement);
        QVERIFY(!missing.ok);
        QCOMPARE(missing.problem, JavaProblem::Missing);
        // 生产路径按稳定键输出；期望用同一稳定键渲染，不锁定某一版译文措辞。
        QCOMPARE(missing.message,
                 i18n::text("runtime.java.error.designated_runtime_missing").arg(missingPath));

        // 同一缺失在英文界面语言下按同一稳定键渲染；只在隔离的临时 AppData 中切换并恢复固定简中。
        {
            struct TempAppData {
                QTemporaryDir dir;
                QByteArray oldXdg;
                bool hadXdg = qEnvironmentVariableIsSet("XDG_DATA_HOME");
                TempAppData()
                {
                    oldXdg = qgetenv("XDG_DATA_HOME");
                    qputenv("XDG_DATA_HOME", (dir.path() + QStringLiteral("/share")).toUtf8());
                }
                ~TempAppData()
                {
                    if (hadXdg) qputenv("XDG_DATA_HOME", oldXdg);
                    else qunsetenv("XDG_DATA_HOME");
                }
            } appData;
            const QString appDataPath =
                QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
            QVERIFY2(!appDataPath.isEmpty() && appDataPath.startsWith(appData.dir.path()),
                     qPrintable(QStringLiteral("AppDataLocation 未隔离到临时目录：%1").arg(appDataPath)));
            struct RestoreChineseLanguage {
                ~RestoreChineseLanguage()
                {
                    QString ignored;
                    i18n::selectLanguage(QStringLiteral("zh_CN"), &ignored);
                }
            } restoreLanguage;
            QString languageError;
            QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &languageError),
                     qPrintable(languageError));
            QCOMPARE(i18n::language(), QStringLiteral("en_US"));
            const auto missingEnglish = verifyJavaRuntime(missingPath, requirement);
            QVERIFY(!missingEnglish.ok);
            QCOMPARE(missingEnglish.problem, JavaProblem::Missing);
            QCOMPARE(missingEnglish.message,
                     i18n::text("runtime.java.error.designated_runtime_missing").arg(missingPath));
            QVERIFY(missingEnglish.message != missing.message);
        }
        QCOMPARE(i18n::language(), QStringLiteral("zh_CN"));
    }

    void listsOnlyCompatibleRuntimes()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        JavaRequirement requirement{17, QString(), mcmeta::nativeArchitecture()};
        const auto javaRoot = temp.filePath("java");
        const auto managed17 = writeRuntime(temp, "java/gamma-linux", "17.0.21.1",
                                            mcmeta::nativeArchitecture());
        writeRuntime(temp, "java/delta-linux", "21.0.13.1", mcmeta::nativeArchitecture());
        const auto managedOld = writeRuntime(temp, "java/legacy-linux", "1.8.0_202",
                                             mcmeta::nativeArchitecture());
        const auto managedForeign = writeRuntime(temp, "java/foreign-linux", "17.0.21.1",
                                                  oppositeArchitecture());
        const auto checked = writeRuntime(temp, "checked-jdk", "17.0.9",
                                          mcmeta::nativeArchitecture());
        const auto tooOld = writeRuntime(temp, "old-jdk", "1.8.0_202",
                                         mcmeta::nativeArchitecture());

        const auto choices = compatibleJavaRuntimes(
            javaRoot, {checked, tooOld, temp.filePath("missing-jdk")}, requirement);
        QStringList executables;
        for (const auto &choice : choices) executables << QFileInfo(choice.executable).canonicalFilePath();
        // 兼容的候选（本轮检查的 Java）与管理目录中的 17/21 都在选择里。
        QVERIFY(executables.contains(QFileInfo(checked).canonicalFilePath()));
        QVERIFY(executables.contains(QFileInfo(managed17).canonicalFilePath()));
        QCOMPARE(choices.size(), 3);
        // 版本不符、架构不符与不存在的候选不会出现在选择里。
        QVERIFY(!executables.contains(QFileInfo(tooOld).canonicalFilePath()));
        QVERIFY(!executables.contains(QFileInfo(managedOld).canonicalFilePath()));
        QVERIFY(!executables.contains(QFileInfo(managedForeign).canonicalFilePath()));
        // 同一运行时既是候选又位于管理目录时只出现一次。
        const auto deduped = compatibleJavaRuntimes(
            javaRoot, {temp.filePath("java/gamma-linux/bin/java")}, requirement);
        QCOMPARE(deduped.size(), 2);
    }

    void readsArchitectureFromExecutableMetadata()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto write = [&temp](const QString &name, const QByteArray &bytes) {
            const auto path = temp.filePath(name);
            writeFile(path, bytes);
            return path;
        };
        // 三类平台元数据都能识别架构（release 缺少 OS_ARCH 时使用）。
        QCOMPARE(executableArchitecture(write(QStringLiteral("elf-x64"), elfHeader(0x3e))),
                 QStringLiteral("x86_64"));
        QCOMPARE(executableArchitecture(write(QStringLiteral("elf-arm"), elfHeader(0xb7))),
                 QStringLiteral("arm64"));
        QCOMPARE(executableArchitecture(write(QStringLiteral("elf-be-arm"),
                                              elfHeader(0xb7, true))),
                 QStringLiteral("arm64"));
        QCOMPARE(executableArchitecture(write(QStringLiteral("pe-x64"), peHeader(0x8664))),
                 QStringLiteral("x86_64"));
        QCOMPARE(executableArchitecture(write(QStringLiteral("pe-arm"), peHeader(0xaa64))),
                 QStringLiteral("arm64"));
        QCOMPARE(executableArchitecture(write(QStringLiteral("macho-x64"),
                                              machoHeader(0x01000007))),
                 QStringLiteral("x86_64"));
        QCOMPARE(executableArchitecture(write(QStringLiteral("macho-arm"),
                                              machoHeader(0x0100000c))),
                 QStringLiteral("arm64"));
        // 通用（fat）二进制优先返回本机架构的切片。
        QCOMPARE(executableArchitecture(write(
                     QStringLiteral("fat"), fatMachoHeader({0x01000007, 0x0100000c}))),
                 mcmeta::nativeArchitecture());
        // 脚本等没有平台元数据的可执行文件无法识别架构。
        QVERIFY(executableArchitecture(write(QStringLiteral("script"), "#!/bin/sh\n")).isEmpty());
        QVERIFY(executableArchitecture(temp.filePath(QStringLiteral("不存在"))).isEmpty());
    }

    void officialRuntimeWithoutOsArchIsIdentifiedFromExecutable()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        // 记录中的 Mojang 官方 Java 17 Linux 运行时：release 只有 JAVA_VERSION。
        const auto directory = temp.filePath(QStringLiteral("java-runtime-gamma-linux"));
        const auto executable = directory + "/bin/java";
        writeFile(executable, elfHeader(elfMachineForArchitecture(mcmeta::nativeArchitecture())));
        QFile::setPermissions(executable, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                              | QFileDevice::ExeOwner);
        writeFile(directory + "/release", "JAVA_VERSION=\"17.0.21.1\"\n");

        const auto runtime = inspectJava(directory);
        QVERIFY2(runtime.isValid(), "应能识别缺少 OS_ARCH 的官方运行时");
        QCOMPARE(runtime.major, 17);
        QCOMPARE(runtime.architecture, mcmeta::nativeArchitecture());
        QCOMPARE(runtime.architectureSource, QStringLiteral("executable"));

        const JavaRequirement requirement{17, QString(), mcmeta::nativeArchitecture()};
        const auto verified = verifyJavaRuntime(executable, requirement);
        QVERIFY2(verified.ok, qPrintable(verified.message));
        QVERIFY(verified.architectureVerified);

        // 同一个运行时在其他游戏运行架构下是明确的架构不符。
        const auto foreign = mcmeta::nativeArchitecture() == QStringLiteral("arm64")
            ? QStringLiteral("x86_64") : QStringLiteral("arm64");
        const auto mismatch = verifyJavaRuntime(executable, JavaRequirement{17, QString(), foreign});
        QVERIFY(!mismatch.ok);
        QCOMPARE(mismatch.problem, JavaProblem::ArchitectureMismatch);
    }

    void unknownArchitectureIsNotReportedAsVerified()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        // release 没有 OS_ARCH，可执行文件也没有平台元数据：架构无法核验。
        const auto executable = temp.filePath(QStringLiteral("script-jdk/bin/java"));
        writeFile(executable, "#!/bin/sh\nexit 0\n");
        writeFile(temp.filePath(QStringLiteral("script-jdk/release")),
                  "JAVA_VERSION=\"17.0.9\"\n");
        const auto runtime = inspectJava(executable);
        QVERIFY(runtime.isValid());
        QVERIFY(runtime.architecture.isEmpty());
        QVERIFY(runtime.architectureSource.isEmpty());

        const auto verified = verifyJavaRuntime(
            executable, JavaRequirement{17, QString(), mcmeta::nativeArchitecture()});
        QVERIFY2(verified.ok, qPrintable(verified.message));
        // 主版本符合，但架构不能当成已核验。
        QVERIFY(!verified.architectureVerified);
        QVERIFY(describeJavaRuntime(verified.runtime).contains(QStringLiteral("架构未核验")));
        QVERIFY(!describeJavaRuntime(verified.runtime).contains(
            mcmeta::nativeArchitecture()));

        // 未识别架构的运行时仍保留为候选，由调用方标明未核验。
        const auto choices = compatibleJavaRuntimes(
            {}, {executable}, JavaRequirement{17, QString(), mcmeta::nativeArchitecture()});
        QCOMPARE(choices.size(), 1);
        QVERIFY(choices.first().architecture.isEmpty());
    }

    void readsRequirementForExplicitGameArchitecture()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QString error;
        const auto version = writeVersion(
            temp, QStringLiteral("1.20.1"),
            QJsonDocument(QJsonObject{
                {"id", "1.20.1"},
                {"javaVersion", QJsonObject{{"majorVersion", 17}}}}).toJson());
        JavaRequirement requirement;
        QVERIFY2(readJavaRequirement(version, &requirement, &error), qPrintable(error));
        QCOMPARE(requirement.major, 17);
        QCOMPARE(requirement.architecture, mcmeta::nativeArchitecture());

        // ARM64 整套转译启动时，上层显式给出游戏运行架构（与工单 19 对齐）。
        QVERIFY2(readJavaRequirement(version, QStringLiteral("x86_64"), &requirement, &error),
                 qPrintable(error));
        QCOMPARE(requirement.architecture, QStringLiteral("x86_64"));
        QCOMPARE(requirement.major, 17);

        // 无法确定游戏运行架构时只核对主版本，架构按未核验处理。
        QVERIFY(readJavaRequirement(version, QString(), &requirement, &error));
        QVERIFY(requirement.architecture.isEmpty());
    }

    void findsManagedRuntimeByComponent()
    {
        Sample sample;
        const auto entries =
            parseJavaRuntimes(QJsonDocument(sample.all).toJson(), QStringLiteral("linux"));
        JavaRuntimeEntry chosen;
        QVERIFY(chooseJavaRuntime(entries, QStringLiteral("java-runtime-gamma"), 17, &chosen));
        FakeNetwork fake = sample.network();
        JavaInstallRequest request;
        request.runtime = chosen;
        request.javaRoot = sample.javaRoot;
        request.fetch = fake.fetch();
        auto result = installJavaRuntime(request);
        result.waitForFinished();
        QVERIFY(result.result().ok());

        const auto found = findManagedJava(sample.javaRoot, QStringLiteral("java-runtime-gamma"), 17);
        QVERIFY(found.isValid());
        QCOMPARE(found.executable, result.result().runtime.executable);
        QVERIFY(!findManagedJava(sample.javaRoot, QStringLiteral("java-runtime-delta"), 21).isValid());
    }

    // 锁定来源缺少 Java 运行时清单时暂停并说明恢复动作，不向未授权来源发请求；
    // 玩家授权后只为该元数据临时换源，运行时文件仍来自锁定来源。
    void lockedManifestIsGatedUntilAuthorized()
    {
        Sample sample;
        const auto entries =
            parseJavaRuntimes(QJsonDocument(sample.all).toJson(), QStringLiteral("linux"));
        JavaRuntimeEntry chosen;
        QVERIFY(chooseJavaRuntime(entries, QStringLiteral("java-runtime-gamma"), 17, &chosen));
        FakeNetwork fake = sample.network();
        fake.bodies.remove(chosen.manifestUrl.toString());
        fake.bodies.insert(sourceUrl(chosen.manifestUrl, DownloadSource::BmclApi).toString(),
                           sample.manifest);
        JavaInstallRequest request;
        request.runtime = chosen;
        request.javaRoot = sample.javaRoot;
        request.source = DownloadSourcePolicy::locked(DownloadSource::Official);
        request.fetch = fake.fetch();
        auto gated = installJavaRuntime(request);
        gated.waitForFinished();
        const auto blocked = gated.result();
        QVERIFY(!blocked.ok());
        QVERIFY(blocked.gated);
        QCOMPARE(blocked.gateCategory, QStringLiteral("Java 运行时清单"));
        QVERIFY(blocked.error.contains(QStringLiteral("官方源")));
        QVERIFY(blocked.error.contains(QStringLiteral("重试")));
        QVERIFY(blocked.error.contains(QStringLiteral("临时改用")));
        QVERIFY(!fake.urls.contains(
            sourceUrl(chosen.manifestUrl, DownloadSource::BmclApi).toString()));

        request.allowMetadataSourceSwitch = true;
        auto authorized = installJavaRuntime(request);
        authorized.waitForFinished();
        const auto installed = authorized.result();
        QVERIFY2(installed.ok(), qPrintable(installed.error));
        QVERIFY(installed.notes.join('\n').contains(QStringLiteral("仅为该元数据临时换源")));
        QCOMPARE(std::count(fake.urls.begin(), fake.urls.end(),
                            sourceUrl(chosen.manifestUrl, DownloadSource::BmclApi).toString()),
                 1);
        for (const auto &url : fake.urls)
            QVERIFY2(!url.startsWith(QStringLiteral("https://bmclapi2.bangbang93.com/v1/objects")),
                     qPrintable(url));
    }

    // 锁定来源缺少一个运行时文件：该项暂停，其余文件继续，已通过校验的文件保留，
    // 不向另一来源请求该文件。
    void lockedRuntimeFilePausesWithoutOtherSourceRequest()
    {
        Sample sample;
        const auto entries =
            parseJavaRuntimes(QJsonDocument(sample.all).toJson(), QStringLiteral("linux"));
        JavaRuntimeEntry chosen;
        QVERIFY(chooseJavaRuntime(entries, QStringLiteral("java-runtime-gamma"), 17, &chosen));
        FakeNetwork fake = sample.network();
        const auto modulesUrl = runtimeUrl(QStringLiteral("modules"));
        fake.bodies.remove(modulesUrl);
        fake.bodies.insert(sourceUrl(QUrl(modulesUrl), DownloadSource::BmclApi).toString(),
                           "jimage modules");
        JavaInstallRequest request;
        request.runtime = chosen;
        request.javaRoot = sample.javaRoot;
        request.source = DownloadSourcePolicy::locked(DownloadSource::Official);
        request.fetch = fake.fetch();
        auto future = installJavaRuntime(request);
        future.waitForFinished();
        const auto result = future.result();
        QVERIFY(!result.ok());
        QCOMPARE(result.paused, 1);
        QVERIFY(result.error.contains(QStringLiteral("暂停")));
        QVERIFY(!fake.urls.contains(
            sourceUrl(QUrl(modulesUrl), DownloadSource::BmclApi).toString()));
        // 其他通过校验的文件保留，未就绪的运行时不会被报告为可用。
        QVERIFY(QFileInfo::exists(sample.javaRoot + "/java-runtime-gamma-linux/bin/java"));
        QVERIFY(!result.runtime.isValid());
        QVERIFY(result.fileOutcomes.size() == 4);
        const auto paused = std::find_if(result.fileOutcomes.begin(), result.fileOutcomes.end(),
                                         [](const DownloadFileOutcome &file) {
                                             return file.paused;
                                         });
        QVERIFY(paused != result.fileOutcomes.end());
        QCOMPARE(paused->relativePath, QStringLiteral("lib/modules"));
    }
};

QTEST_MAIN(TestJava)
#include "tst_java.moc"
