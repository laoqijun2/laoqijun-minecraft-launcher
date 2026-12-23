#include "compat.h"

#include "java.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

namespace {

// ------------------------------ 通用小工具 ------------------------------

QString sha1Hex(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

QByteArray jsonBytes(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QByteArray readAll(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

void putFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("测试文件写入失败：%s", qPrintable(path));
}

QMap<QString, QString> snapshotTree(const QString &root)
{
    QMap<QString, QString> snapshot;
    QDirIterator iterator(root, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (iterator.hasNext()) {
        const auto path = iterator.next();
        snapshot.insert(QDir(root).relativeFilePath(path), sha1Hex(readAll(path)));
    }
    return snapshot;
}

QJsonObject recordFor(const QJsonObject &report, const QString &version, const QString &target)
{
    const auto records = report.value(QStringLiteral("records")).toArray();
    for (const auto &value : records) {
        const auto object = value.toObject();
        if (object.value(QStringLiteral("version")).toString() == version
            && object.value(QStringLiteral("target")).toString() == target)
            return object;
    }
    return {};
}

bool hasCode(const QJsonArray &array, const QString &code)
{
    for (const auto &value : array) {
        if (value.toObject().value(QStringLiteral("code")).toString() == code) return true;
    }
    return false;
}

QStringList codesOf(const QJsonArray &array)
{
    QStringList codes;
    for (const auto &value : array)
        codes << value.toObject().value(QStringLiteral("code")).toString();
    return codes;
}

QJsonObject findComponent(const QJsonObject &report, const QString &family,
                          const QString &componentVersion, const QString &target)
{
    for (const auto &value : report.value(QStringLiteral("components")).toArray()) {
        const auto record = value.toObject();
        const auto component = record.value(QStringLiteral("component")).toObject();
        if (component.value(QStringLiteral("family")).toString() == family
            && component.value(QStringLiteral("version")).toString() == componentVersion
            && record.value(QStringLiteral("target")).toString() == target)
            return record;
    }
    return {};
}

QJsonObject findExternal(const QJsonObject &report, const QString &version, const QString &target)
{
    for (const auto &value : report.value(QStringLiteral("catalogExternal")).toArray()) {
        const auto record = value.toObject();
        if (record.value(QStringLiteral("version")).toString() == version
            && record.value(QStringLiteral("target")).toString() == target)
            return record;
    }
    return {};
}

QJsonObject findSample(const QJsonObject &report, const QString &version)
{
    for (const auto &value : report.value(QStringLiteral("samples")).toArray()) {
        const auto sample = value.toObject();
        if (sample.value(QStringLiteral("id")).toString() == version) return sample;
    }
    return {};
}

QJsonArray allowOs(const QString &name)
{
    QJsonObject os;
    os.insert(QStringLiteral("name"), name);
    QJsonObject rule;
    rule.insert(QStringLiteral("action"), QStringLiteral("allow"));
    rule.insert(QStringLiteral("os"), os);
    QJsonArray rules;
    rules.append(rule);
    return rules;
}

QJsonArray featureRules(const QString &feature)
{
    QJsonObject features;
    features.insert(feature, true);
    QJsonObject rule;
    rule.insert(QStringLiteral("action"), QStringLiteral("allow"));
    rule.insert(QStringLiteral("features"), features);
    QJsonArray rules;
    rules.append(rule);
    return rules;
}

QJsonObject clientDownload()
{
    QJsonObject client;
    client.insert(QStringLiteral("sha1"),
                  QStringLiteral("0c3ec587af28e5a785c0b4a7b8a30f9a8f78f838"));
    client.insert(QStringLiteral("size"), 23028853);
    client.insert(QStringLiteral("url"),
                  QStringLiteral("https://piston-data.mojang.com/v1/objects/"
                                 "0c3ec587af28e5a785c0b4a7b8a30f9a8f78f838/client.jar"));
    return client;
}

QJsonObject artifact(const QString &path)
{
    QJsonObject object;
    object.insert(QStringLiteral("path"), path);
    object.insert(QStringLiteral("sha1"), sha1Hex(path.toUtf8()));
    object.insert(QStringLiteral("size"), 1);
    object.insert(QStringLiteral("url"), QStringLiteral("https://libraries.minecraft.net/") + path);
    return object;
}

QJsonObject libraryEntry(const QString &name, const QString &path,
                         const QJsonArray &rules = QJsonArray())
{
    QJsonObject library;
    library.insert(QStringLiteral("name"), name);
    QJsonObject downloads;
    downloads.insert(QStringLiteral("artifact"), artifact(path));
    library.insert(QStringLiteral("downloads"), downloads);
    if (!rules.isEmpty()) library.insert(QStringLiteral("rules"), rules);
    return library;
}

QString mavenPath(const QString &group, const QString &artifactName, const QString &version,
                  const QString &suffix = {})
{
    QString directory = group;
    directory.replace(QLatin1Char('.'), QLatin1Char('/'));
    QString filename = artifactName + '-' + version;
    if (!suffix.isEmpty()) filename += '-' + suffix;
    return directory + '/' + artifactName + '/' + version + '/' + filename + ".jar";
}

QStringList lwjglArtifactNames()
{
    return {QStringLiteral("lwjgl"), QStringLiteral("lwjgl-glfw"),
            QStringLiteral("lwjgl-jemalloc"), QStringLiteral("lwjgl-openal"),
            QStringLiteral("lwjgl-opengl"), QStringLiteral("lwjgl-stb"),
            QStringLiteral("lwjgl-tinyfd")};
}

// 现代版本依赖库：7 个 LWJGL 3.3.1 族（工单 19 的已核实兼容库表正好覆盖这 7 族）。
// arm64Natives=false 时只声明 x86_64 原生库，用于验证 ARM64 的转译/缺口分类。
QJsonArray modernLibraries(bool arm64Natives, const QString &version = QStringLiteral("3.3.1"),
                           const QString &extra = {})
{
    QJsonArray libraries;
    for (const auto &artifactName : lwjglArtifactNames()) {
        const auto family = QStringLiteral("org.lwjgl:%1:%2").arg(artifactName, version);
        libraries.append(libraryEntry(family, mavenPath(QStringLiteral("org.lwjgl"),
                                                        artifactName, version)));
        struct NativeSpec {
            QString classifier;
            QString os;
        };
        QVector<NativeSpec> specs{{QStringLiteral("natives-linux"), QStringLiteral("linux")},
                                  {QStringLiteral("natives-windows"), QStringLiteral("windows")},
                                  {QStringLiteral("natives-macos"), QStringLiteral("osx")}};
        if (arm64Natives) {
            specs << NativeSpec{QStringLiteral("natives-windows-arm64"), QStringLiteral("windows")}
                  << NativeSpec{QStringLiteral("natives-macos-arm64"), QStringLiteral("osx")};
        }
        for (const auto &spec : specs) {
            libraries.append(libraryEntry(family + ':' + spec.classifier,
                                          mavenPath(QStringLiteral("org.lwjgl"), artifactName,
                                                    version, spec.classifier),
                                          allowOs(spec.os)));
        }
    }
    if (extra == QStringLiteral("vulkan")) {
        // 只给 macOS 声明 natives 的库族（对应 26.x 元数据里的 lwjgl-vulkan）。
        const auto family = QStringLiteral("org.lwjgl:lwjgl-vulkan:3.4.3-mojang");
        libraries.append(libraryEntry(family, mavenPath(QStringLiteral("org.lwjgl"),
                                                        QStringLiteral("lwjgl-vulkan"),
                                                        QStringLiteral("3.4.3-mojang"))));
        libraries.append(libraryEntry(
            family + QStringLiteral(":natives-macos"),
            mavenPath(QStringLiteral("org.lwjgl"), QStringLiteral("lwjgl-vulkan"),
                      QStringLiteral("3.4.3-mojang"), QStringLiteral("natives-macos")),
            allowOs(QStringLiteral("osx"))));
        libraries.append(libraryEntry(
            family + QStringLiteral(":natives-macos-arm64"),
            mavenPath(QStringLiteral("org.lwjgl"), QStringLiteral("lwjgl-vulkan"),
                      QStringLiteral("3.4.3-mojang"), QStringLiteral("natives-macos-arm64")),
            allowOs(QStringLiteral("osx"))));
    } else if (extra == QStringLiteral("freetype")) {
        // 对应 1.20.5–26.1 快照的 lwjgl-freetype 3.3.3：macOS x64 只有 natives-macos-patch。
        const auto family = QStringLiteral("org.lwjgl:lwjgl-freetype:3.3.3");
        libraries.append(libraryEntry(family, mavenPath(QStringLiteral("org.lwjgl"),
                                                        QStringLiteral("lwjgl-freetype"),
                                                        QStringLiteral("3.3.3"))));
        const QVector<QPair<QString, QString>> natives{
            {QStringLiteral("natives-linux"), QStringLiteral("linux")},
            {QStringLiteral("natives-macos-arm64"), QStringLiteral("osx")},
            {QStringLiteral("natives-macos-patch"), QStringLiteral("osx")},
            {QStringLiteral("natives-windows"), QStringLiteral("windows")},
            {QStringLiteral("natives-windows-arm64"), QStringLiteral("windows")},
            {QStringLiteral("natives-windows-x86"), QStringLiteral("windows")}};
        for (const auto &native : natives) {
            libraries.append(libraryEntry(
                family + ':' + native.first,
                mavenPath(QStringLiteral("org.lwjgl"), QStringLiteral("lwjgl-freetype"),
                          QStringLiteral("3.3.3"), native.first),
                allowOs(native.second)));
        }
    }
    return libraries;
}

// 旧格式（1.13 前）依赖库：natives 映射 + downloads.classifiers，没有独立 artifact。
QJsonArray legacyLibraries()
{
    QJsonArray libraries;
    libraries.append(libraryEntry(QStringLiteral("com.example:lwjgl:2.9.4"),
                                  QStringLiteral("com/example/lwjgl/2.9.4/lwjgl-2.9.4.jar")));
    libraries.append(libraryEntry(QStringLiteral("net.java.jinput:jinput:2.0.5"),
                                  QStringLiteral("net/java/jinput/jinput/2.0.5/jinput-2.0.5.jar")));
    QJsonObject natives;
    natives.insert(QStringLiteral("linux"), QStringLiteral("natives-linux"));
    natives.insert(QStringLiteral("windows"), QStringLiteral("natives-windows"));
    natives.insert(QStringLiteral("osx"), QStringLiteral("natives-osx"));
    QJsonObject classifiers;
    for (const auto &classifier : {QStringLiteral("natives-linux"),
                                   QStringLiteral("natives-windows"),
                                   QStringLiteral("natives-osx")}) {
        classifiers.insert(classifier,
                           artifact(QStringLiteral("com/example/lwjgl-platform/2.9.4/"
                                                   "lwjgl-platform-2.9.4-")
                                    + classifier + QStringLiteral(".jar")));
    }
    QJsonObject downloads;
    downloads.insert(QStringLiteral("classifiers"), classifiers);
    QJsonObject platformLibrary;
    platformLibrary.insert(QStringLiteral("name"),
                           QStringLiteral("com.example:lwjgl-platform:2.9.4"));
    platformLibrary.insert(QStringLiteral("natives"), natives);
    platformLibrary.insert(QStringLiteral("downloads"), downloads);
    libraries.append(platformLibrary);
    return libraries;
}

QJsonArray modernArgumentsGame()
{
    QJsonArray array;
    for (const auto &value : {QStringLiteral("--username"), QStringLiteral("${auth_player_name}"),
                              QStringLiteral("--version"), QStringLiteral("${version_name}"),
                              QStringLiteral("--gameDir"), QStringLiteral("${game_directory}")})
        array.append(value);
    QJsonObject feature;
    feature.insert(QStringLiteral("rules"), featureRules(QStringLiteral("has_custom_resolution")));
    feature.insert(QStringLiteral("value"), QJsonArray{QStringLiteral("--demo")});
    array.append(feature);
    return array;
}

QJsonArray modernArgumentsJvm()
{
    QJsonArray array;
    array.append(QStringLiteral("-cp"));
    array.append(QStringLiteral("${classpath}"));
    QJsonObject macOnly;
    macOnly.insert(QStringLiteral("rules"), allowOs(QStringLiteral("osx")));
    macOnly.insert(QStringLiteral("value"), QJsonArray{QStringLiteral("-XstartOnFirstThread")});
    array.append(macOnly);
    QJsonObject osArchRule;
    osArchRule.insert(QStringLiteral("action"), QStringLiteral("allow"));
    QJsonObject os;
    os.insert(QStringLiteral("name"), QStringLiteral("osx"));
    os.insert(QStringLiteral("arch"), QStringLiteral("x86_64"));
    osArchRule.insert(QStringLiteral("os"), os);
    QJsonObject macX64;
    macX64.insert(QStringLiteral("rules"), QJsonArray{osArchRule});
    macX64.insert(QStringLiteral("value"), QJsonArray{QStringLiteral("-Xss1M")});
    array.append(macX64);
    QJsonObject feature;
    feature.insert(QStringLiteral("rules"), featureRules(QStringLiteral("has_quick_plays_support")));
    feature.insert(QStringLiteral("value"), QJsonArray{QStringLiteral("-DquickPlay=true")});
    array.append(feature);
    return array;
}

QJsonObject modernMetadata(const QString &id, const QString &type, int javaMajor,
                           const QString &javaComponent, const QJsonArray &libraries,
                           bool declareJava = true)
{
    QJsonObject metadata;
    metadata.insert(QStringLiteral("id"), id);
    metadata.insert(QStringLiteral("type"), type);
    metadata.insert(QStringLiteral("mainClass"), QStringLiteral("net.minecraft.client.main.Main"));
    QJsonObject downloads;
    downloads.insert(QStringLiteral("client"), clientDownload());
    metadata.insert(QStringLiteral("downloads"), downloads);
    metadata.insert(QStringLiteral("libraries"), libraries);
    QJsonObject arguments;
    arguments.insert(QStringLiteral("game"), modernArgumentsGame());
    arguments.insert(QStringLiteral("jvm"), modernArgumentsJvm());
    metadata.insert(QStringLiteral("arguments"), arguments);
    if (declareJava) {
        QJsonObject java;
        java.insert(QStringLiteral("component"), javaComponent);
        java.insert(QStringLiteral("majorVersion"), javaMajor);
        metadata.insert(QStringLiteral("javaVersion"), java);
    }
    return metadata;
}

QJsonObject legacyMetadata(const QString &id, const QString &type, int javaMajor,
                           const QString &javaComponent, bool declareJava,
                           const QJsonArray &libraries)
{
    QJsonObject metadata;
    metadata.insert(QStringLiteral("id"), id);
    metadata.insert(QStringLiteral("type"), type);
    metadata.insert(QStringLiteral("mainClass"), QStringLiteral("net.minecraft.client.main.Main"));
    QJsonObject downloads;
    downloads.insert(QStringLiteral("client"), clientDownload());
    metadata.insert(QStringLiteral("downloads"), downloads);
    metadata.insert(QStringLiteral("libraries"), libraries);
    metadata.insert(QStringLiteral("minecraftArguments"),
                    QStringLiteral("--username ${auth_player_name} --version ${version_name} "
                                   "--gameDir ${game_directory} --assetsDir ${assets_root} "
                                   "--assetIndex ${assets_index_name}"));
    if (declareJava) {
        QJsonObject java;
        java.insert(QStringLiteral("component"), javaComponent);
        java.insert(QStringLiteral("majorVersion"), javaMajor);
        metadata.insert(QStringLiteral("javaVersion"), java);
    }
    return metadata;
}

QJsonObject simpleIndex(bool virtualLayout, bool mappedLayout, int objects = 2,
                        const QString &tag = QStringLiteral("x"))
{
    QJsonObject objectMap;
    for (int index = 0; index < objects; ++index) {
        const auto key = QStringLiteral("assets/%1/obj%2").arg(tag).arg(index);
        QJsonObject object;
        object.insert(QStringLiteral("hash"), sha1Hex(key.toUtf8()));
        object.insert(QStringLiteral("size"), 10 + index);
        objectMap.insert(key, object);
    }
    QJsonObject index;
    index.insert(QStringLiteral("objects"), objectMap);
    if (virtualLayout) index.insert(QStringLiteral("virtual"), true);
    if (mappedLayout) index.insert(QStringLiteral("map_to_resources"), true);
    return index;
}

QJsonObject javaRuntimeEntry(const QString &version)
{
    const auto sha1 = sha1Hex(version.toUtf8());
    QJsonObject manifest;
    manifest.insert(QStringLiteral("url"),
                    QStringLiteral("https://piston-meta.mojang.com/v1/packages/") + sha1
                        + QStringLiteral("/manifest.json"));
    manifest.insert(QStringLiteral("sha1"), sha1);
    manifest.insert(QStringLiteral("size"), 100);
    QJsonObject availability;
    availability.insert(QStringLiteral("progress"), 100);
    QJsonObject versionObject;
    versionObject.insert(QStringLiteral("name"), version);
    QJsonObject entry;
    entry.insert(QStringLiteral("version"), versionObject);
    entry.insert(QStringLiteral("manifest"), manifest);
    entry.insert(QStringLiteral("availability"), availability);
    return entry;
}

QJsonObject defaultJavaCatalog()
{
    QJsonObject root;
    auto addPlatform = [&root](const QString &key, bool arm64) {
        QJsonObject platform;
        platform.insert(QStringLiteral("jre-legacy"),
                        arm64 ? QJsonArray{} : QJsonArray{javaRuntimeEntry(QStringLiteral("1.8.0_202"))});
        platform.insert(QStringLiteral("java-runtime-alpha"),
                        arm64 ? QJsonArray{} : QJsonArray{javaRuntimeEntry(QStringLiteral("16.0.1"))});
        platform.insert(QStringLiteral("java-runtime-beta"),
                        arm64 ? QJsonArray{} : QJsonArray{javaRuntimeEntry(QStringLiteral("17.0.9"))});
        platform.insert(QStringLiteral("java-runtime-gamma"),
                        QJsonArray{javaRuntimeEntry(QStringLiteral("17.0.21.1-1"))});
        platform.insert(QStringLiteral("java-runtime-gamma-snapshot"),
                        arm64 ? QJsonArray{} : QJsonArray{javaRuntimeEntry(QStringLiteral("17.0.1"))});
        platform.insert(QStringLiteral("java-runtime-delta"),
                        QJsonArray{javaRuntimeEntry(QStringLiteral("21.0.1"))});
        platform.insert(QStringLiteral("java-runtime-epsilon"),
                        QJsonArray{javaRuntimeEntry(QStringLiteral("25.0.1"))});
        root.insert(key, platform);
    };
    addPlatform(QStringLiteral("windows-x64"), false);
    addPlatform(QStringLiteral("linux"), false);
    addPlatform(QStringLiteral("mac-os"), false);
    addPlatform(QStringLiteral("windows-arm64"), true);
    addPlatform(QStringLiteral("mac-os-arm64"), true);
    return root;
}

// ------------------------------ 输入批次 ------------------------------

class TestBatch {
public:
    QTemporaryDir temp;
    QString root;
    QString catalogDirectory;
    QString cacheDirectory;
    QString auxDirectory;
    QString evidencePath;
    QJsonArray manifestEntries;
    QJsonObject urlMap;
    QHash<QString, QJsonObject> indexMapByVersion;
    QHash<QString, QString> metadataPaths;

    TestBatch()
    {
        root = temp.path();
        catalogDirectory = root + QStringLiteral("/catalog");
        cacheDirectory = catalogDirectory + QStringLiteral("/cache");
        auxDirectory = root + QStringLiteral("/aux");
        evidencePath = root + QStringLiteral("/evidence.json");
        QDir().mkpath(cacheDirectory + QStringLiteral("/versions"));
        QDir().mkpath(auxDirectory + QStringLiteral("/asset-indexes"));
        QDir().mkpath(auxDirectory + QStringLiteral("/java"));
    }

    QString absolute(const QString &relative) const { return root + '/' + relative; }

    QJsonObject registerIndex(const QString &indexId, const QByteArray &bytes,
                              qint64 totalOverride = -1, bool mapByUrl = true,
                              bool writeFile = true)
    {
        const auto sha1 = sha1Hex(bytes);
        const auto relative = QStringLiteral("aux/asset-indexes/") + sha1 + QStringLiteral(".json");
        if (writeFile) putFile(absolute(relative), bytes);
        const auto url = QStringLiteral("https://piston-meta.mojang.com/v1/packages/%1/%2.json")
                             .arg(sha1, indexId);
        if (mapByUrl) urlMap.insert(url, relative);
        qint64 total = totalOverride;
        if (total < 0) {
            total = 0;
            const auto document = QJsonDocument::fromJson(bytes);
            if (document.isObject()) {
                const auto objects = document.object().value(QStringLiteral("objects")).toObject();
                for (auto it = objects.constBegin(); it != objects.constEnd(); ++it)
                    total += it.value().toObject().value(QStringLiteral("size")).toInteger(0);
            }
        }
        QJsonObject declaration;
        declaration.insert(QStringLiteral("id"), indexId);
        declaration.insert(QStringLiteral("sha1"), sha1);
        declaration.insert(QStringLiteral("size"), bytes.size());
        declaration.insert(QStringLiteral("totalSize"), total);
        declaration.insert(QStringLiteral("url"), url);
        return declaration;
    }

    QJsonObject registerIndex(const QString &indexId, const QJsonObject &index,
                              qint64 totalOverride = -1, bool mapByUrl = true,
                              bool writeFile = true)
    {
        return registerIndex(indexId, jsonBytes(index), totalOverride, mapByUrl, writeFile);
    }

    QString addVersion(const QString &id, const QString &type, QJsonObject metadata,
                       const QJsonObject &indexDeclaration = QJsonObject())
    {
        if (!indexDeclaration.isEmpty()) {
            metadata.insert(QStringLiteral("assetIndex"), indexDeclaration);
            if (!metadata.contains(QStringLiteral("assets")))
                metadata.insert(QStringLiteral("assets"), indexDeclaration.value(QStringLiteral("id")));
        }
        const auto bytes = jsonBytes(metadata);
        const auto sha1 = sha1Hex(bytes);
        putFile(cacheDirectory + QStringLiteral("/versions/") + sha1 + QStringLiteral(".json"),
                bytes);
        QJsonObject entry;
        entry.insert(QStringLiteral("id"), id);
        entry.insert(QStringLiteral("type"), type);
        entry.insert(QStringLiteral("url"),
                     QStringLiteral("https://piston-meta.mojang.com/v1/packages/") + sha1 + '/'
                         + id + QStringLiteral(".json"));
        entry.insert(QStringLiteral("time"), QStringLiteral("2026-12-22T00:00:00+00:00"));
        entry.insert(QStringLiteral("releaseTime"), QStringLiteral("2026-12-22T00:00:00+00:00"));
        entry.insert(QStringLiteral("sha1"), sha1);
        entry.insert(QStringLiteral("complianceLevel"), 1);
        manifestEntries.append(entry);
        metadataPaths.insert(id,
                             cacheDirectory + QStringLiteral("/versions/") + sha1
                                 + QStringLiteral(".json"));
        if (!indexDeclaration.isEmpty()) {
            QJsonObject mapEntry;
            mapEntry.insert(QStringLiteral("assetIndexId"),
                            indexDeclaration.value(QStringLiteral("id")));
            mapEntry.insert(QStringLiteral("assetIndexSha1"),
                            indexDeclaration.value(QStringLiteral("sha1")));
            mapEntry.insert(QStringLiteral("url"),
                            indexDeclaration.value(QStringLiteral("url")));
            mapEntry.insert(QStringLiteral("local_path"),
                            QStringLiteral("aux/asset-indexes/")
                                + indexDeclaration.value(QStringLiteral("sha1")).toString()
                                + QStringLiteral(".json"));
            mapEntry.insert(QStringLiteral("declared_size"),
                            indexDeclaration.value(QStringLiteral("size")));
            indexMapByVersion.insert(id, mapEntry);
        }
        return sha1;
    }

    // 写入任意元数据字节，清单声明的 SHA1 与文件内容一致；writeBody=false 时只建清单条目。
    QString addRawVersion(const QString &id, const QString &type, const QByteArray &body,
                          bool writeBody = true)
    {
        const auto sha1 = sha1Hex(body);
        const auto path = cacheDirectory + QStringLiteral("/versions/") + sha1 + QStringLiteral(".json");
        if (writeBody) putFile(path, body);
        QJsonObject entry;
        entry.insert(QStringLiteral("id"), id);
        entry.insert(QStringLiteral("type"), type);
        entry.insert(QStringLiteral("url"),
                     QStringLiteral("https://piston-meta.mojang.com/v1/packages/") + sha1 + '/'
                         + id + QStringLiteral(".json"));
        entry.insert(QStringLiteral("time"), QStringLiteral("2026-12-22T00:00:00+00:00"));
        entry.insert(QStringLiteral("releaseTime"), QStringLiteral("2026-12-22T00:00:00+00:00"));
        entry.insert(QStringLiteral("sha1"), sha1);
        entry.insert(QStringLiteral("complianceLevel"), 1);
        manifestEntries.append(entry);
        metadataPaths.insert(id, path);
        return sha1;
    }

    void writeMappings(bool withUrlMap = true, bool withIndexMap = false)
    {
        if (withUrlMap) {
            QJsonObject rootObject;
            rootObject.insert(QStringLiteral("url_to_local"), urlMap);
            putFile(auxDirectory + QStringLiteral("/url-to-local.json"), jsonBytes(rootObject));
        }
        if (withIndexMap) {
            QJsonObject byVersion;
            for (auto it = indexMapByVersion.constBegin(); it != indexMapByVersion.constEnd(); ++it)
                byVersion.insert(it.key(), it.value());
            QJsonObject rootObject;
            rootObject.insert(QStringLiteral("by_version"), byVersion);
            putFile(auxDirectory + QStringLiteral("/asset-index-map.json"), jsonBytes(rootObject));
        }
    }

    void writeJavaCatalog(const QJsonObject &catalog, bool mapByUrl = true)
    {
        putFile(auxDirectory + QStringLiteral("/java/all.json"), jsonBytes(catalog));
        if (mapByUrl) urlMap.insert(javaRuntimesUrl(), QStringLiteral("aux/java/all.json"));
    }

    void writeManifest(const QString &generatedAt = QStringLiteral("2026-12-22T05:13:54Z"),
                       bool withIndex = true, bool withSnapshot = true)
    {
        QJsonObject latest;
        latest.insert(QStringLiteral("release"), QStringLiteral("26.4.1"));
        latest.insert(QStringLiteral("snapshot"), QStringLiteral("26.4.1"));
        QJsonObject manifest;
        manifest.insert(QStringLiteral("latest"), latest);
        manifest.insert(QStringLiteral("versions"), manifestEntries);
        const auto bytes = QJsonDocument(manifest).toJson(QJsonDocument::Indented);
        putFile(cacheDirectory + QStringLiteral("/version_manifest_v2.json"), bytes);
        const auto sha1 = sha1Hex(bytes);
        const auto sha256 = QString::fromLatin1(
            QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
        QJsonObject frozen;
        frozen.insert(QStringLiteral("path"), QStringLiteral("tests/fixtures/catalog/version_manifest_v2.json"));
        frozen.insert(QStringLiteral("sha1"), sha1);
        frozen.insert(QStringLiteral("sha256"), sha256);
        frozen.insert(QStringLiteral("bytes"), bytes.size());
        frozen.insert(QStringLiteral("version_count"), manifestEntries.size());
        if (withIndex) {
            QJsonObject index;
            index.insert(QStringLiteral("generated_at"), generatedAt);
            index.insert(QStringLiteral("frozen_manifest"), frozen);
            index.insert(QStringLiteral("entries"), QJsonArray{});
            putFile(catalogDirectory + QStringLiteral("/catalog-index.json"),
                    QJsonDocument(index).toJson(QJsonDocument::Indented));
        }
        if (withSnapshot) {
            QJsonObject snapshot;
            snapshot.insert(QStringLiteral("generated_at"), generatedAt);
            snapshot.insert(QStringLiteral("completed_at"), generatedAt);
            snapshot.insert(QStringLiteral("frozen_manifest"), frozen);
            QJsonObject live;
            live.insert(QStringLiteral("checked_at"), generatedAt);
            snapshot.insert(QStringLiteral("live_manifest_check"), live);
            putFile(catalogDirectory + QStringLiteral("/catalog-snapshot.json"),
                    QJsonDocument(snapshot).toJson(QJsonDocument::Indented));
        }
    }

    CompatCheckOptions options(const QString &evidence = QString()) const
    {
        CompatCheckOptions options;
        options.catalogCacheDirectory = cacheDirectory;
        options.auxDirectory = auxDirectory;
        options.workspaceRoot = root;
        options.evidencePath = evidence;
        options.now = QStringLiteral("2026-12-22T06:00:00Z");
        return options;
    }
};

QJsonObject verifiedRecord(const QString &kind, const QString &version, const QString &target,
                           const QString &platform, const QString &architecture,
                           const QString &gameArchitecture, const QString &runtimeMode,
                           int javaMajor, const QString &javaComponent,
                           const QJsonObject &component = QJsonObject())
{
    QJsonObject record;
    record.insert(QStringLiteral("kind"), kind);
    record.insert(QStringLiteral("version"), version);
    if (!component.isEmpty()) record.insert(QStringLiteral("component"), component);
    record.insert(QStringLiteral("target"), target);
    record.insert(QStringLiteral("platform"), platform);
    record.insert(QStringLiteral("architecture"), architecture);
    record.insert(QStringLiteral("gameArchitecture"), gameArchitecture);
    record.insert(QStringLiteral("runtimeMode"), runtimeMode);
    QJsonObject java;
    java.insert(QStringLiteral("major"), javaMajor);
    java.insert(QStringLiteral("component"), javaComponent);
    record.insert(QStringLiteral("java"), java);
    record.insert(QStringLiteral("status"), QStringLiteral("verified"));
    record.insert(QStringLiteral("updatedAt"), QStringLiteral("2026-12-22"));
    QJsonObject evidence;
    evidence.insert(QStringLiteral("sourceMode"), QStringLiteral("official"));
    evidence.insert(QStringLiteral("javaVersion"),
                    javaMajor == 8 ? QStringLiteral("1.8.0_202") : QStringLiteral("17.0.21.1"));
    evidence.insert(QStringLiteral("javaComponent"), javaComponent);
    evidence.insert(QStringLiteral("build"), QStringLiteral("测试夹具 ") + version);
    evidence.insert(QStringLiteral("date"), QStringLiteral("2026-12-22"));
    evidence.insert(QStringLiteral("report"), QStringLiteral("工单 31 自动化夹具"));
    evidence.insert(QStringLiteral("artifacts"), QStringLiteral("build/compat-test/evidence.png"));
    evidence.insert(QStringLiteral("observation"), QStringLiteral("夹具：进入可交互主菜单并核实组件"));
    evidence.insert(QStringLiteral("interactive"), true);
    evidence.insert(QStringLiteral("limitation"), QString());
    evidence.insert(QStringLiteral("alternative"), QString());
    record.insert(QStringLiteral("evidence"), evidence);
    return record;
}

void writeLedger(const QString &path, const QJsonArray &records)
{
    QJsonObject root;
    root.insert(QStringLiteral("schema"), QStringLiteral("qt-minecraft-launcher/compat-evidence/1"));
    root.insert(QStringLiteral("note"), QStringLiteral("测试证据台账"));
    root.insert(QStringLiteral("records"), records);
    putFile(path, QJsonDocument(root).toJson(QJsonDocument::Indented));
}

QJsonArray ledgerRecords(const QString &path)
{
    return QJsonDocument::fromJson(readAll(path)).object().value(QStringLiteral("records")).toArray();
}

// 全部 13 个代表版本 + 证据台账引用的基础版本，供证据附着与样例测试使用。
void makeFullBaseline(TestBatch &batch)
{
    const auto modern5 = batch.registerIndex(QStringLiteral("5"), simpleIndex(false, false, 2, QStringLiteral("modern")));
    const auto legacy = batch.registerIndex(QStringLiteral("legacy"), simpleIndex(true, false, 2, QStringLiteral("virtual")));
    const auto pre16 = batch.registerIndex(QStringLiteral("pre-1.6"), simpleIndex(false, true, 2, QStringLiteral("pre16")));
    const auto idx112 = batch.registerIndex(QStringLiteral("1.12"), simpleIndex(false, false, 2, QStringLiteral("112")));
    const auto idx110 = batch.registerIndex(QStringLiteral("1.10"), simpleIndex(false, false, 2, QStringLiteral("110")));
    const auto idx117 = batch.registerIndex(QStringLiteral("1.17"), simpleIndex(false, false, 2, QStringLiteral("117")));
    const auto idx121 = batch.registerIndex(QStringLiteral("19"), simpleIndex(false, false, 2, QStringLiteral("121")));
    const auto idx26 = batch.registerIndex(QStringLiteral("36"), simpleIndex(false, false, 2, QStringLiteral("26")));
    const auto idx24 = batch.registerIndex(QStringLiteral("15"), simpleIndex(false, false, 2, QStringLiteral("24")));
    const auto idx3d = batch.registerIndex(QStringLiteral("1.14-af"), simpleIndex(false, false, 2, QStringLiteral("3d")));
    const auto idx14 = batch.registerIndex(QStringLiteral("1.14"), simpleIndex(false, false, 2, QStringLiteral("14")));

    batch.addVersion(QStringLiteral("1.20.1"), QStringLiteral("release"),
                     modernMetadata(QStringLiteral("1.20.1"), QStringLiteral("release"), 17,
                                    QStringLiteral("java-runtime-gamma"),
                                    modernLibraries(true)),
                     modern5);
    batch.addVersion(QStringLiteral("1.12.2"), QStringLiteral("release"),
                     legacyMetadata(QStringLiteral("1.12.2"), QStringLiteral("release"), 8,
                                    QStringLiteral("jre-legacy"), true, legacyLibraries()),
                     idx112);
    batch.addVersion(QStringLiteral("1.6.4"), QStringLiteral("release"),
                     legacyMetadata(QStringLiteral("1.6.4"), QStringLiteral("release"), 0,
                                    QString(), false, legacyLibraries()),
                     legacy);
    batch.addVersion(QStringLiteral("13w41a"), QStringLiteral("snapshot"),
                     legacyMetadata(QStringLiteral("13w41a"), QStringLiteral("snapshot"), 8,
                                    QStringLiteral("jre-legacy"), true, legacyLibraries()),
                     legacy);
    batch.addVersion(QStringLiteral("a1.2.6"), QStringLiteral("old_alpha"),
                     legacyMetadata(QStringLiteral("a1.2.6"), QStringLiteral("old_alpha"), 8,
                                    QStringLiteral("jre-legacy"), true, legacyLibraries()),
                     pre16);
    batch.addVersion(QStringLiteral("b1.7.3"), QStringLiteral("old_beta"),
                     legacyMetadata(QStringLiteral("b1.7.3"), QStringLiteral("old_beta"), 8,
                                    QStringLiteral("jre-legacy"), true, legacyLibraries()),
                     pre16);
    batch.addVersion(QStringLiteral("1.10.2"), QStringLiteral("release"),
                     legacyMetadata(QStringLiteral("1.10.2"), QStringLiteral("release"), 8,
                                    QStringLiteral("jre-legacy"), true, legacyLibraries()),
                     idx110);
    batch.addVersion(QStringLiteral("1.17.1"), QStringLiteral("release"),
                     modernMetadata(QStringLiteral("1.17.1"), QStringLiteral("release"), 16,
                                    QStringLiteral("java-runtime-alpha"),
                                    modernLibraries(false, QStringLiteral("3.2.2"))),
                     idx117);
    batch.addVersion(QStringLiteral("1.21.11"), QStringLiteral("release"),
                     modernMetadata(QStringLiteral("1.21.11"), QStringLiteral("release"), 21,
                                    QStringLiteral("java-runtime-delta"),
                                    modernLibraries(true)),
                     idx121);
    batch.addVersion(QStringLiteral("26.4.1"), QStringLiteral("release"),
                     modernMetadata(QStringLiteral("26.4.1"), QStringLiteral("release"), 25,
                                    QStringLiteral("java-runtime-epsilon"),
                                    modernLibraries(true)),
                     idx26);
    batch.addVersion(QStringLiteral("24w14potato"), QStringLiteral("snapshot"),
                     modernMetadata(QStringLiteral("24w14potato"), QStringLiteral("snapshot"), 17,
                                    QStringLiteral("java-runtime-gamma"),
                                    modernLibraries(true)),
                     idx24);
    batch.addVersion(QStringLiteral("3D Shareware v1.34"), QStringLiteral("snapshot"),
                     modernMetadata(QStringLiteral("3D Shareware v1.34"), QStringLiteral("snapshot"), 8,
                                    QStringLiteral("jre-legacy"), modernLibraries(true)),
                     idx3d);
    batch.addVersion(QStringLiteral("1.14 Pre-Release 1"), QStringLiteral("snapshot"),
                     modernMetadata(QStringLiteral("1.14 Pre-Release 1"), QStringLiteral("snapshot"), 8,
                                    QStringLiteral("jre-legacy"), modernLibraries(true)),
                     idx14);

    batch.writeJavaCatalog(defaultJavaCatalog());
    batch.writeMappings();
    batch.writeManifest();
}

// 分类规则测试批次：正常现代、旧格式、未声明 Java、ARM64 转译缺口、模糊覆盖、
// 无法识别分类器后缀各至少一个。
void makeBasicBatch(TestBatch &batch)
{
    const auto idxM = batch.registerIndex(QStringLiteral("5"), simpleIndex(false, false, 2, QStringLiteral("m")));
    const auto idxL = batch.registerIndex(QStringLiteral("1.12"), simpleIndex(false, false, 2, QStringLiteral("l")));
    const auto idxV = batch.registerIndex(QStringLiteral("legacy"), simpleIndex(true, false, 2, QStringLiteral("v")));
    const auto idxP = batch.registerIndex(QStringLiteral("pre-1.6"), simpleIndex(false, true, 2, QStringLiteral("p")));
    const auto idx17 = batch.registerIndex(QStringLiteral("1.17"), simpleIndex(false, false, 2, QStringLiteral("17")));
    const auto idxA = batch.registerIndex(QStringLiteral("26"), simpleIndex(false, false, 2, QStringLiteral("a")));

    batch.addVersion(QStringLiteral("1.20.1"), QStringLiteral("release"),
                     modernMetadata(QStringLiteral("1.20.1"), QStringLiteral("release"), 17,
                                    QStringLiteral("java-runtime-gamma"),
                                    modernLibraries(true)),
                     idxM);
    batch.addVersion(QStringLiteral("1.12.2"), QStringLiteral("release"),
                     legacyMetadata(QStringLiteral("1.12.2"), QStringLiteral("release"), 8,
                                    QStringLiteral("jre-legacy"), true, legacyLibraries()),
                     idxL);
    batch.addVersion(QStringLiteral("1.6.4"), QStringLiteral("release"),
                     legacyMetadata(QStringLiteral("1.6.4"), QStringLiteral("release"), 0,
                                    QString(),
                                    false, legacyLibraries()),
                     idxV);
    batch.addVersion(QStringLiteral("a1.2.6"), QStringLiteral("old_alpha"),
                     legacyMetadata(QStringLiteral("a1.2.6"), QStringLiteral("old_alpha"), 8,
                                    QStringLiteral("jre-legacy"), true, legacyLibraries()),
                     idxP);
    batch.addVersion(QStringLiteral("1.17"), QStringLiteral("release"),
                     modernMetadata(QStringLiteral("1.17"), QStringLiteral("release"), 16,
                                    QStringLiteral("java-runtime-alpha"),
                                    modernLibraries(false, QStringLiteral("3.2.2"))),
                     idx17);
    batch.addVersion(QStringLiteral("26.9-ambiguous"), QStringLiteral("snapshot"),
                     modernMetadata(QStringLiteral("26.9-ambiguous"), QStringLiteral("snapshot"), 17,
                                    QStringLiteral("java-runtime-gamma"),
                                    modernLibraries(true, QStringLiteral("3.3.1"), QStringLiteral("vulkan"))),
                     idxA);
    batch.addVersion(QStringLiteral("1.21.99-patch"), QStringLiteral("snapshot"),
                     modernMetadata(QStringLiteral("1.21.99-patch"), QStringLiteral("snapshot"), 17,
                                    QStringLiteral("java-runtime-gamma"),
                                    modernLibraries(true, QStringLiteral("3.3.1"), QStringLiteral("freetype"))),
                     batch.registerIndex(QStringLiteral("1.21.99"), simpleIndex(false, false, 2, QStringLiteral("patch"))));

    batch.writeJavaCatalog(defaultJavaCatalog());
    batch.writeMappings();
    batch.writeManifest();
}

} // namespace

class CompatTests : public QObject {
    Q_OBJECT

private slots:
    void targetsAndEvidenceKeysAreExact();
    void sixTargetPlansDeriveFromMetadataRules();
    void ambiguousNativeCoverageStaysPending();
    void evidenceAttachesOnlyExactCombination();
    void missingAndCorruptInputsAreRecordedAndChecksContinue();
    void missingJavaCatalogIsInputGapForLookupTargets();
    void ledgerRecordRejectsInvalidAndProtectsOtherCombinations();
    void officialEvidenceLedgerAttachesAndSamplesCoverRequirements();
    void manifestAndLedgerIntegrityFailuresRejectWholeBatch();
    void checkIsReadOnlyAndDeterministic();
    void officialCacheSweepWhenAvailable();
};

void CompatTests::targetsAndEvidenceKeysAreExact()
{
    const auto targets = compatTargets();
    QCOMPARE(targets.size(), 6);
    QStringList ids;
    for (const auto &target : targets) ids << target.id;
    QCOMPARE(ids, QStringList({QStringLiteral("windows-amd64"), QStringLiteral("windows-arm64"),
                               QStringLiteral("linux-amd64"), QStringLiteral("linux-arm64"),
                               QStringLiteral("macos-amd64"), QStringLiteral("macos-arm64")}));
    QCOMPARE(compatTargetId(QStringLiteral("linux"), QStringLiteral("amd64")),
             QStringLiteral("linux-amd64"));
    QCOMPARE(compatTargetId(QStringLiteral("macos"), QStringLiteral("arm64")),
             QStringLiteral("macos-arm64"));
    QCOMPARE(compatTargetId(QStringLiteral("osx"), QStringLiteral("x86_64")),
             QStringLiteral("macos-amd64"));
    QVERIFY(compatTargetId(QStringLiteral("linux"), QStringLiteral("x86")).isEmpty());
    QCOMPARE(compatTargetId(QStringLiteral("windows"), QStringLiteral("arm64")),
             QStringLiteral("windows-arm64"));

    CompatEvidenceRecord linuxEvidence;
    linuxEvidence.kind = QStringLiteral("vanilla");
    linuxEvidence.version = QStringLiteral("1.20.1");
    linuxEvidence.target = QStringLiteral("linux-amd64");
    linuxEvidence.platform = QStringLiteral("linux");
    linuxEvidence.architecture = QStringLiteral("amd64");
    linuxEvidence.gameArchitecture = QStringLiteral("x86_64");
    linuxEvidence.runtimeMode = QStringLiteral("native");
    linuxEvidence.javaMajor = 17;
    linuxEvidence.javaComponent = QStringLiteral("java-runtime-gamma");
    const auto linuxKey = linuxEvidence.key();
    QCOMPARE(linuxKey, QStringLiteral("vanilla:1.20.1|linux-amd64|x86_64|native|java:17:java-runtime-gamma"));

    auto differentTarget = linuxEvidence;
    differentTarget.target = QStringLiteral("windows-amd64");
    differentTarget.platform = QStringLiteral("windows");
    QVERIFY(differentTarget.key() != linuxKey);

    auto differentJava = linuxEvidence;
    differentJava.javaMajor = 21;
    differentJava.javaComponent = QStringLiteral("java-runtime-delta");
    QVERIFY(differentJava.key() != linuxKey);

    auto differentRuntime = linuxEvidence;
    differentRuntime.runtimeMode = QStringLiteral("compatible-native");
    QVERIFY(differentRuntime.key() != linuxKey);

    auto component = linuxEvidence;
    component.kind = QStringLiteral("component");
    component.componentFamily = QStringLiteral("fabric-loader");
    component.componentName = QStringLiteral("Fabric Loader");
    component.componentVersion = QStringLiteral("0.20.1");
    QCOMPARE(component.key(),
             QStringLiteral("component:fabric-loader:0.20.1|1.20.1|linux-amd64|x86_64|native|java:17:java-runtime-gamma"));

    auto external = linuxEvidence;
    external.kind = QStringLiteral("catalog-external");
    external.version = QStringLiteral("1.19_deep_dark_experimental_snapshot-1");
    QCOMPARE(external.key(),
             QStringLiteral("catalog-external:1.19_deep_dark_experimental_snapshot-1|linux-amd64|x86_64|native|java:17:java-runtime-gamma"));

    QVERIFY(compatComponentFamilies().contains(QStringLiteral("fabric-loader")));
    QVERIFY(compatComponentFamilies().contains(QStringLiteral("optifine")));
}

void CompatTests::sixTargetPlansDeriveFromMetadataRules()
{
    TestBatch batch;
    makeBasicBatch(batch);
    const auto result = runCompatCheck(batch.options());
    QVERIFY2(result.ok, qPrintable(result.error));
    const auto &report = result.report;
    QCOMPARE(report.value(QStringLiteral("completeness")).toObject()
                 .value(QStringLiteral("complete")).toBool(), true);
    QCOMPARE(report.value(QStringLiteral("records")).toArray().size(), 42);
    QCOMPARE(report.value(QStringLiteral("totals")).toObject()
                 .value(QStringLiteral("verifiedMatrix")).toArray().size(), 0);

    // 1.20.1 Linux AMD64：现代条件参数按目标平台求值；官方 Java 17 + 原生库齐备。
    {
        const auto record = recordFor(report, QStringLiteral("1.20.1"), QStringLiteral("linux-amd64"));
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(record.value(QStringLiteral("runtimeMode")).toString(), QStringLiteral("native"));
        QCOMPARE(record.value(QStringLiteral("gameArchitecture")).toString(), QStringLiteral("x86_64"));
        QCOMPARE(record.value(QStringLiteral("planAvailable")).toBool(), true);
        QCOMPARE(record.value(QStringLiteral("requiresUserJava")).toBool(), false);
        QCOMPARE(record.value(QStringLiteral("officialRuntimeAvailable")).toBool(), true);
        const auto java = record.value(QStringLiteral("java")).toObject();
        QCOMPARE(java.value(QStringLiteral("requirement")).toObject()
                     .value(QStringLiteral("major")).toInt(), 17);
        QCOMPARE(java.value(QStringLiteral("requirement")).toObject()
                     .value(QStringLiteral("declared")).toBool(), true);
        QCOMPARE(java.value(QStringLiteral("officialRuntime")).toObject()
                     .value(QStringLiteral("component")).toString(),
                 QStringLiteral("java-runtime-gamma"));
        QCOMPARE(java.value(QStringLiteral("officialRuntime")).toObject()
                     .value(QStringLiteral("version")).toString(),
                 QStringLiteral("17.0.21.1-1"));
        const auto arguments = record.value(QStringLiteral("arguments")).toObject();
        QCOMPARE(arguments.value(QStringLiteral("style")).toString(), QStringLiteral("arguments"));
        QCOMPARE(arguments.value(QStringLiteral("gameArgumentsForTarget")).toInt(), 6);
        QCOMPARE(arguments.value(QStringLiteral("jvmArgumentsForTarget")).toInt(), 2);
        QCOMPARE(arguments.value(QStringLiteral("featureRules")).toInt(), 2);
        QCOMPARE(arguments.value(QStringLiteral("pre16Assets")).toBool(), false);
        QCOMPARE(arguments.value(QStringLiteral("unknownPlaceholders")).toArray().size(), 0);
        const auto downloadItems = record.value(QStringLiteral("downloadItems")).toObject();
        QCOMPARE(downloadItems.value(QStringLiteral("checked")).toBool(), true);
        QVERIFY(downloadItems.value(QStringLiteral("libraryFiles")).toInt() > 0);
        QVERIFY(downloadItems.value(QStringLiteral("problems")).toArray().isEmpty());
        const auto libraries = record.value(QStringLiteral("libraries")).toObject();
        QCOMPARE(libraries.value(QStringLiteral("missingFamilies")).toArray().size(), 0);
        QCOMPARE(libraries.value(QStringLiteral("nativeSelected")).toInt(), 7);
        QCOMPARE(libraries.value(QStringLiteral("runtimeChoice")).toString(), QStringLiteral("原生"));
        const auto index = record.value(QStringLiteral("assetIndex")).toObject();
        QCOMPARE(index.value(QStringLiteral("checked")).toBool(), true);
        QCOMPARE(index.value(QStringLiteral("verified")).toBool(), true);
        QCOMPARE(index.value(QStringLiteral("layout")).toString(), QStringLiteral("modern"));
        QCOMPARE(index.value(QStringLiteral("objects")).toInt(), 2);
        QVERIFY(record.value(QStringLiteral("inputGaps")).toArray().isEmpty());
        QVERIFY(record.value(QStringLiteral("evidence")).isNull());
    }
    // 1.20.1 Windows AMD64：jvm 规则不加入 macOS 专用参数。
    {
        const auto record = recordFor(report, QStringLiteral("1.20.1"), QStringLiteral("windows-amd64"));
        QCOMPARE(record.value(QStringLiteral("arguments")).toObject()
                     .value(QStringLiteral("jvmArgumentsForTarget")).toInt(), 2);
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
    }
    // 1.20.1 macOS AMD64：osx 与 osx/x86_64 规则都命中；ARM64 只命中 osx（不带 -Xss1M）。
    {
        const auto amd = recordFor(report, QStringLiteral("1.20.1"), QStringLiteral("macos-amd64"));
        QCOMPARE(amd.value(QStringLiteral("arguments")).toObject()
                     .value(QStringLiteral("jvmArgumentsForTarget")).toInt(), 4);
        const auto arm = recordFor(report, QStringLiteral("1.20.1"), QStringLiteral("macos-arm64"));
        QCOMPARE(arm.value(QStringLiteral("arguments")).toObject()
                     .value(QStringLiteral("jvmArgumentsForTarget")).toInt(), 3);
        QCOMPARE(arm.value(QStringLiteral("runtimeMode")).toString(), QStringLiteral("native"));
        QCOMPARE(arm.value(QStringLiteral("planAvailable")).toBool(), true);
        QCOMPARE(arm.value(QStringLiteral("officialRuntimeAvailable")).toBool(), true);
    }
    // 1.20.1 Linux ARM64：已验证的 LWJGL 3.3.1 原生兼容库补齐；官方无 Java 平台键，
    // 方案可用但需要本机 ARM64 Java，状态待验证（不是已知物理不兼容）。
    {
        const auto record = recordFor(report, QStringLiteral("1.20.1"), QStringLiteral("linux-arm64"));
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(record.value(QStringLiteral("runtimeMode")).toString(), QStringLiteral("compatible-native"));
        QCOMPARE(record.value(QStringLiteral("gameArchitecture")).toString(), QStringLiteral("arm64"));
        QCOMPARE(record.value(QStringLiteral("planAvailable")).toBool(), true);
        QCOMPARE(record.value(QStringLiteral("requiresUserJava")).toBool(), true);
        QCOMPARE(record.value(QStringLiteral("officialRuntimeAvailable")).toBool(), false);
        const auto libraries = record.value(QStringLiteral("libraries")).toObject();
        QCOMPARE(libraries.value(QStringLiteral("missingFamilies")).toArray().size(), 0);
        QCOMPARE(libraries.value(QStringLiteral("compatibleNative")).toArray().size(), 7);
        QStringList compatibleFamilies;
        for (const auto &value : libraries.value(QStringLiteral("compatibleNative")).toArray())
            compatibleFamilies << value.toString();
        QCOMPARE(compatibleFamilies, QStringList({
            QStringLiteral("org.lwjgl:lwjgl-glfw:3.3.1"),
            QStringLiteral("org.lwjgl:lwjgl-jemalloc:3.3.1"),
            QStringLiteral("org.lwjgl:lwjgl-openal:3.3.1"),
            QStringLiteral("org.lwjgl:lwjgl-opengl:3.3.1"),
            QStringLiteral("org.lwjgl:lwjgl-stb:3.3.1"),
            QStringLiteral("org.lwjgl:lwjgl-tinyfd:3.3.1"),
            QStringLiteral("org.lwjgl:lwjgl:3.3.1")}));
        QString notesJoined;
        for (const auto &value : record.value(QStringLiteral("notes")).toArray())
            notesJoined += value.toString() + QLatin1Char('\n');
        QVERIFY(notesJoined.contains(QStringLiteral(
            "org.lwjgl:lwjgl-glfw:3.3.1、org.lwjgl:lwjgl-jemalloc:3.3.1")));
        QCOMPARE(libraries.value(QStringLiteral("runtimeChoice")).toString(), QStringLiteral("兼容库"));
        QVERIFY(hasCode(record.value(QStringLiteral("limitations")).toArray(),
                        QStringLiteral("official-runtime-missing")));
        QVERIFY(!hasCode(record.value(QStringLiteral("limitations")).toArray(),
                         QStringLiteral("native-libraries-missing")));
        const auto java = record.value(QStringLiteral("java")).toObject();
        QCOMPARE(java.value(QStringLiteral("source")).toString(), QStringLiteral("user-provided"));
        QCOMPARE(java.value(QStringLiteral("requirement")).toObject()
                     .value(QStringLiteral("architecture")).toString(), QStringLiteral("arm64"));
        QVERIFY(java.value(QStringLiteral("officialRuntime")).toObject()
                    .value(QStringLiteral("detail")).toString().contains(QStringLiteral("linux")));
    }
    // 1.20.1 Windows ARM64：官方 Java 17 与 arm64 原生库都齐备，原生方案待验证。
    {
        const auto record = recordFor(report, QStringLiteral("1.20.1"), QStringLiteral("windows-arm64"));
        QCOMPARE(record.value(QStringLiteral("runtimeMode")).toString(), QStringLiteral("native"));
        QCOMPARE(record.value(QStringLiteral("planAvailable")).toBool(), true);
        QCOMPARE(record.value(QStringLiteral("requiresUserJava")).toBool(), false);
        QCOMPARE(record.value(QStringLiteral("officialRuntimeAvailable")).toBool(), true);
    }
    // 1.12.2：旧 minecraftArguments 拆分、classifier 原生库与声明 Java 8。
    {
        const auto record = recordFor(report, QStringLiteral("1.12.2"), QStringLiteral("linux-amd64"));
        QCOMPARE(record.value(QStringLiteral("arguments")).toObject()
                     .value(QStringLiteral("style")).toString(),
                 QStringLiteral("minecraftArguments"));
        QCOMPARE(record.value(QStringLiteral("arguments")).toObject()
                     .value(QStringLiteral("gameArgumentsForTarget")).toInt(), 10);
        QCOMPARE(record.value(QStringLiteral("arguments")).toObject()
                     .value(QStringLiteral("pre16Assets")).toBool(), false);
        QCOMPARE(record.value(QStringLiteral("java")).toObject()
                     .value(QStringLiteral("requirement")).toObject()
                     .value(QStringLiteral("declared")).toBool(), true);
        QCOMPARE(record.value(QStringLiteral("java")).toObject()
                     .value(QStringLiteral("requirement")).toObject()
                     .value(QStringLiteral("basis")).toString(),
                 QStringLiteral("version-declaration"));
        QVERIFY(record.value(QStringLiteral("libraries")).toObject()
                    .value(QStringLiteral("nativeSelected")).toInt() >= 1);
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(record.value(QStringLiteral("planAvailable")).toBool(), true);
        QVERIFY(!record.value(QStringLiteral("assetIndex")).toObject()
                     .value(QStringLiteral("virtual")).toBool());
    }
    // 1.6.4：未声明 javaVersion → 工单 14/15 兜底 Java 8；virtual 旧资源布局。
    {
        const auto record = recordFor(report, QStringLiteral("1.6.4"), QStringLiteral("linux-amd64"));
        const auto java = record.value(QStringLiteral("java")).toObject();
        QCOMPARE(java.value(QStringLiteral("requirement")).toObject()
                     .value(QStringLiteral("declared")).toBool(), false);
        QCOMPARE(java.value(QStringLiteral("requirement")).toObject()
                     .value(QStringLiteral("basis")).toString(),
                 QStringLiteral("legacy-java-fallback"));
        QCOMPARE(java.value(QStringLiteral("requirement")).toObject()
                     .value(QStringLiteral("major")).toInt(), 8);
        QVERIFY(java.value(QStringLiteral("requirement")).toObject()
                    .value(QStringLiteral("fallbackBasis")).toString().contains(QStringLiteral("兜底")));
        QCOMPARE(java.value(QStringLiteral("source")).toString(), QStringLiteral("official"));
        const auto index = record.value(QStringLiteral("assetIndex")).toObject();
        QCOMPARE(index.value(QStringLiteral("layout")).toString(), QStringLiteral("virtual"));
        QCOMPARE(index.value(QStringLiteral("virtual")).toBool(), true);
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(record.value(QStringLiteral("planAvailable")).toBool(), true);
    }
    // a1.2.6：pre-1.6 资源映射与隔离旧版 home 标记。
    {
        const auto record = recordFor(report, QStringLiteral("a1.2.6"), QStringLiteral("linux-amd64"));
        QCOMPARE(record.value(QStringLiteral("arguments")).toObject()
                     .value(QStringLiteral("pre16Assets")).toBool(), true);
        const auto index = record.value(QStringLiteral("assetIndex")).toObject();
        QCOMPARE(index.value(QStringLiteral("layout")).toString(), QStringLiteral("map_to_resources"));
        QCOMPARE(index.value(QStringLiteral("mapToResources")).toBool(), true);
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(record.value(QStringLiteral("planAvailable")).toBool(), true);
    }
    // 1.17：Java 16 且只有 x86_64 原生库。Windows/macOS ARM64 需要目标设备确认转译；
    // Linux ARM64 无系统级转译，属已知限制；同时单独记录官方无 ARM64 Java 16。
    {
        const auto win = recordFor(report, QStringLiteral("1.17"), QStringLiteral("windows-arm64"));
        QCOMPARE(win.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(win.value(QStringLiteral("planAvailable")).toBool(), false);
        QCOMPARE(win.value(QStringLiteral("runtimeMode")).toString(), QStringLiteral("unavailable"));
        QVERIFY(hasCode(win.value(QStringLiteral("pendingReasons")).toArray(),
                        QStringLiteral("translation-unconfirmed")));
        QVERIFY(hasCode(win.value(QStringLiteral("limitations")).toArray(),
                        QStringLiteral("official-runtime-missing")));
        QVERIFY(!hasCode(win.value(QStringLiteral("limitations")).toArray(),
                         QStringLiteral("native-libraries-missing")));
        QVERIFY(win.value(QStringLiteral("libraries")).toObject()
                    .value(QStringLiteral("missingClassification")).toObject()
                    .value(QStringLiteral("concreteArchMismatch")).toArray().size() > 0);
        QCOMPARE(win.value(QStringLiteral("java")).toObject()
                     .value(QStringLiteral("officialRuntime")).toObject()
                     .value(QStringLiteral("available")).toBool(), false);

        const auto lin = recordFor(report, QStringLiteral("1.17"), QStringLiteral("linux-arm64"));
        QCOMPARE(lin.value(QStringLiteral("status")).toString(), QStringLiteral("known-limitation"));
        QCOMPARE(lin.value(QStringLiteral("planAvailable")).toBool(), false);
        QVERIFY(hasCode(lin.value(QStringLiteral("limitations")).toArray(),
                        QStringLiteral("native-libraries-missing")));
        QVERIFY(hasCode(lin.value(QStringLiteral("limitations")).toArray(),
                        QStringLiteral("translation-unsupported")));
        QVERIFY(hasCode(lin.value(QStringLiteral("limitations")).toArray(),
                        QStringLiteral("official-runtime-missing")));
        const auto alternative = lin.value(QStringLiteral("limitations")).toArray().at(0).toObject()
                                     .value(QStringLiteral("alternative")).toString();
        QVERIFY(!alternative.isEmpty());

        const auto amd = recordFor(report, QStringLiteral("1.17"), QStringLiteral("linux-amd64"));
        QCOMPARE(amd.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(amd.value(QStringLiteral("planAvailable")).toBool(), true);
    }
    // 1.12.2 只有 x86 原生库：ARM64 同样按转译/无转译区分。
    {
        const auto win = recordFor(report, QStringLiteral("1.12.2"), QStringLiteral("windows-arm64"));
        QVERIFY(hasCode(win.value(QStringLiteral("pendingReasons")).toArray(),
                        QStringLiteral("translation-unconfirmed")));
        QCOMPARE(win.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        const auto lin = recordFor(report, QStringLiteral("1.12.2"), QStringLiteral("linux-arm64"));
        QCOMPARE(lin.value(QStringLiteral("status")).toString(), QStringLiteral("known-limitation"));
    }
    // 测试批次里没有证据：即使方案可用，也只能是待验证。
    for (const auto &value : report.value(QStringLiteral("records")).toArray()) {
        const auto record = value.toObject();
        QVERIFY(record.value(QStringLiteral("status")).toString()
                != QStringLiteral("verified"));
        QVERIFY(record.value(QStringLiteral("evidence")).isNull());
    }
}

void CompatTests::ambiguousNativeCoverageStaysPending()
{
    TestBatch batch;
    makeBasicBatch(batch);
    const auto result = runCompatCheck(batch.options());
    QVERIFY2(result.ok, qPrintable(result.error));
    const auto &report = result.report;

    // lwjgl-vulkan：元数据只在 macOS 声明 natives。工单 33 的跨平台原生库族修复后，
    // macOS-only 的库族不再算作 Linux/Windows 的缺项：方案可用、原生运行，只因无实机
    // 证据而保持待验证（不是已实测，也不是已知不兼容，也不再有模糊覆盖缺项）。
    {
        const auto linuxRec = recordFor(report, QStringLiteral("26.9-ambiguous"), QStringLiteral("linux-amd64"));
        QCOMPARE(linuxRec.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(linuxRec.value(QStringLiteral("runtimeMode")).toString(), QStringLiteral("native"));
        QCOMPARE(linuxRec.value(QStringLiteral("planAvailable")).toBool(), true);
        QVERIFY(!hasCode(linuxRec.value(QStringLiteral("pendingReasons")).toArray(),
                         QStringLiteral("native-coverage-ambiguous")));
        QVERIFY(linuxRec.value(QStringLiteral("limitations")).toArray().isEmpty());
        const auto classification = linuxRec.value(QStringLiteral("libraries")).toObject()
                                        .value(QStringLiteral("missingClassification")).toObject();
        QVERIFY(classification.value(QStringLiteral("undeclaredForPlatform")).toArray().isEmpty());
        QVERIFY(classification.value(QStringLiteral("concreteArchMismatch")).toArray().isEmpty());
        QCOMPARE(linuxRec.value(QStringLiteral("libraries")).toObject()
                     .value(QStringLiteral("coverageAmbiguous")).toBool(), false);
        QVERIFY(linuxRec.value(QStringLiteral("libraries")).toObject()
                    .value(QStringLiteral("missingFamilies")).toArray().isEmpty());

        const auto win = recordFor(report, QStringLiteral("26.9-ambiguous"), QStringLiteral("windows-amd64"));
        QCOMPARE(win.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(win.value(QStringLiteral("runtimeMode")).toString(), QStringLiteral("native"));
        QCOMPARE(win.value(QStringLiteral("planAvailable")).toBool(), true);
        QVERIFY(!hasCode(win.value(QStringLiteral("pendingReasons")).toArray(),
                         QStringLiteral("native-coverage-ambiguous")));

        const auto winArm = recordFor(report, QStringLiteral("26.9-ambiguous"), QStringLiteral("windows-arm64"));
        QCOMPARE(winArm.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(winArm.value(QStringLiteral("runtimeMode")).toString(), QStringLiteral("native"));
        QCOMPARE(winArm.value(QStringLiteral("planAvailable")).toBool(), true);
        QVERIFY(!hasCode(winArm.value(QStringLiteral("pendingReasons")).toArray(),
                         QStringLiteral("native-coverage-ambiguous")));
        QVERIFY(!hasCode(winArm.value(QStringLiteral("pendingReasons")).toArray(),
                         QStringLiteral("translation-unconfirmed")));

        // macOS 自己声明了 natives-macos / natives-macos-arm64，方案可用（待验证）。
        const auto mac = recordFor(report, QStringLiteral("26.9-ambiguous"), QStringLiteral("macos-amd64"));
        QCOMPARE(mac.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(mac.value(QStringLiteral("runtimeMode")).toString(), QStringLiteral("native"));
        QCOMPARE(mac.value(QStringLiteral("planAvailable")).toBool(), true);
        const auto macArm = recordFor(report, QStringLiteral("26.9-ambiguous"), QStringLiteral("macos-arm64"));
        QCOMPARE(macArm.value(QStringLiteral("planAvailable")).toBool(), true);
    }
    // natives-macos-patch：macOS AMD64 只有无法识别架构后缀的 patch 分类器时保持待验证。
    {
        const auto mac = recordFor(report, QStringLiteral("1.21.99-patch"), QStringLiteral("macos-amd64"));
        QCOMPARE(mac.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(mac.value(QStringLiteral("planAvailable")).toBool(), false);
        QVERIFY(hasCode(mac.value(QStringLiteral("pendingReasons")).toArray(),
                        QStringLiteral("native-coverage-ambiguous")));
        const auto classification = mac.value(QStringLiteral("libraries")).toObject()
                                        .value(QStringLiteral("missingClassification")).toObject();
        QVERIFY(classification.value(QStringLiteral("unknownArchClassifier")).toArray().at(0)
                    .toString().contains(QStringLiteral("lwjgl-freetype")));

        // 其它 x64/ARM64 目标有明确匹配的原生库，不产生缺项。
        const auto linuxRec = recordFor(report, QStringLiteral("1.21.99-patch"), QStringLiteral("linux-amd64"));
        QCOMPARE(linuxRec.value(QStringLiteral("planAvailable")).toBool(), true);
        QVERIFY(linuxRec.value(QStringLiteral("libraries")).toObject()
                    .value(QStringLiteral("missingFamilies")).toArray().isEmpty());
        const auto winArm = recordFor(report, QStringLiteral("1.21.99-patch"), QStringLiteral("windows-arm64"));
        QCOMPARE(winArm.value(QStringLiteral("planAvailable")).toBool(), true);
        const auto macArm = recordFor(report, QStringLiteral("1.21.99-patch"), QStringLiteral("macos-arm64"));
        QCOMPARE(macArm.value(QStringLiteral("planAvailable")).toBool(), true);

        // Linux ARM64：freetype 只声明了 x86_64 的 natives-linux → 明确缺项 + 无系统转译。
        const auto linuxArm = recordFor(report, QStringLiteral("1.21.99-patch"), QStringLiteral("linux-arm64"));
        QCOMPARE(linuxArm.value(QStringLiteral("status")).toString(), QStringLiteral("known-limitation"));
        QVERIFY(hasCode(linuxArm.value(QStringLiteral("limitations")).toArray(),
                        QStringLiteral("native-libraries-missing")));
        QVERIFY(hasCode(linuxArm.value(QStringLiteral("limitations")).toArray(),
                        QStringLiteral("translation-unsupported")));
        QVERIFY(!hasCode(linuxArm.value(QStringLiteral("pendingReasons")).toArray(),
                         QStringLiteral("native-coverage-ambiguous")));
    }
    // 混合情况：Linux ARM64 的 26.x 有明确缺项（7 个 LWJGL 族缺 linux-arm64 原生库）
    // 与仅 macOS 声明的 vulkan 族。工单 33 修复后 macOS-only 库族不再算作 Linux 缺项，
    // 因此归为已知限制（native-libraries-missing）且不再带 native-coverage-ambiguous。
    {
        TestBatch mixed;
        const auto index = mixed.registerIndex(QStringLiteral("36"), simpleIndex(false, false, 2, QStringLiteral("mx")));
        mixed.addVersion(QStringLiteral("26.4.1"), QStringLiteral("release"),
                         modernMetadata(QStringLiteral("26.4.1"), QStringLiteral("release"), 25,
                                        QStringLiteral("java-runtime-epsilon"),
                                        modernLibraries(true, QStringLiteral("3.3.3"),
                                                        QStringLiteral("vulkan"))),
                         index);
        mixed.writeJavaCatalog(defaultJavaCatalog());
        mixed.writeMappings();
        mixed.writeManifest();
        const auto mixedResult = runCompatCheck(mixed.options());
        QVERIFY2(mixedResult.ok, qPrintable(mixedResult.error));
        const auto linuxArm = recordFor(mixedResult.report, QStringLiteral("26.4.1"), QStringLiteral("linux-arm64"));
        QCOMPARE(linuxArm.value(QStringLiteral("status")).toString(), QStringLiteral("known-limitation"));
        QVERIFY(hasCode(linuxArm.value(QStringLiteral("limitations")).toArray(),
                        QStringLiteral("native-libraries-missing")));
        QVERIFY(!hasCode(linuxArm.value(QStringLiteral("pendingReasons")).toArray(),
                         QStringLiteral("native-coverage-ambiguous")));
        bool missingVulkan = false;
        for (const auto &value : linuxArm.value(QStringLiteral("libraries")).toObject()
                                    .value(QStringLiteral("missingFamilies")).toArray()) {
            if (value.toString().contains(QStringLiteral("lwjgl-vulkan"))) missingVulkan = true;
        }
        QVERIFY(!missingVulkan);
    }
}

void CompatTests::evidenceAttachesOnlyExactCombination()
{
    TestBatch batch;
    const auto modern = batch.registerIndex(QStringLiteral("5"), simpleIndex(false, false, 2, QStringLiteral("m")));
    const auto legacy = batch.registerIndex(QStringLiteral("1.12"), simpleIndex(false, false, 2, QStringLiteral("l")));
    batch.addVersion(QStringLiteral("1.20.1"), QStringLiteral("release"),
                     modernMetadata(QStringLiteral("1.20.1"), QStringLiteral("release"), 17,
                                    QStringLiteral("java-runtime-gamma"),
                                    modernLibraries(true)),
                     modern);
    batch.addVersion(QStringLiteral("1.12.2"), QStringLiteral("release"),
                     legacyMetadata(QStringLiteral("1.12.2"), QStringLiteral("release"), 8,
                                    QStringLiteral("jre-legacy"), true, legacyLibraries()),
                     legacy);
    batch.writeJavaCatalog(defaultJavaCatalog());
    batch.writeMappings();
    batch.writeManifest();

    QJsonArray records;
    // 精确匹配 1：1.20.1 + linux-amd64 + Java 17/gamma + 原生。
    records.append(verifiedRecord(QStringLiteral("vanilla"), QStringLiteral("1.20.1"),
                                  QStringLiteral("linux-amd64"), QStringLiteral("linux"),
                                  QStringLiteral("amd64"), QStringLiteral("x86_64"),
                                  QStringLiteral("native"), 17,
                                  QStringLiteral("java-runtime-gamma")));
    // 精确匹配 2：换 Windows AMD64 分别保存。
    records.append(verifiedRecord(QStringLiteral("vanilla"), QStringLiteral("1.20.1"),
                                  QStringLiteral("windows-amd64"), QStringLiteral("windows"),
                                  QStringLiteral("amd64"), QStringLiteral("x86_64"),
                                  QStringLiteral("native"), 17,
                                  QStringLiteral("java-runtime-gamma")));
    // 不匹配 1：同一版本/目标，但 Java 21/delta 与当前方案 17/gamma 不一致。
    records.append(verifiedRecord(QStringLiteral("vanilla"), QStringLiteral("1.20.1"),
                                  QStringLiteral("linux-amd64"), QStringLiteral("linux"),
                                  QStringLiteral("amd64"), QStringLiteral("x86_64"),
                                  QStringLiteral("native"), 21,
                                  QStringLiteral("java-runtime-delta")));
    // 不匹配 2：同一版本/目标/Java，但运行方式 compatible-native 与方案 native 不一致。
    records.append(verifiedRecord(QStringLiteral("vanilla"), QStringLiteral("1.20.1"),
                                  QStringLiteral("linux-amd64"), QStringLiteral("linux"),
                                  QStringLiteral("amd64"), QStringLiteral("x86_64"),
                                  QStringLiteral("compatible-native"), 17,
                                  QStringLiteral("java-runtime-gamma")));
    // 已知限制：1.12.2 linux-amd64，带限制与替代说明。
    {
        auto record = verifiedRecord(QStringLiteral("vanilla"), QStringLiteral("1.12.2"),
                                     QStringLiteral("linux-amd64"), QStringLiteral("linux"),
                                     QStringLiteral("amd64"), QStringLiteral("x86_64"),
                                     QStringLiteral("native"), 8,
                                     QStringLiteral("jre-legacy"));
        record.insert(QStringLiteral("status"), QStringLiteral("known-limitation"));
        auto evidence = record.value(QStringLiteral("evidence")).toObject();
        evidence.insert(QStringLiteral("interactive"), false);
        evidence.insert(QStringLiteral("observation"), QString());
        evidence.insert(QStringLiteral("limitation"), QStringLiteral("夹具：历史来源不可用"));
        evidence.insert(QStringLiteral("alternative"), QStringLiteral("夹具：改用可核验来源或其它版本"));
        record.insert(QStringLiteral("evidence"), evidence);
        records.append(record);
    }
    writeLedger(batch.evidencePath, records);

    const auto result = runCompatCheck(batch.options(batch.evidencePath));
    QVERIFY2(result.ok, qPrintable(result.error));
    const auto &report = result.report;
    const auto linuxRec = recordFor(report, QStringLiteral("1.20.1"), QStringLiteral("linux-amd64"));
    QCOMPARE(linuxRec.value(QStringLiteral("status")).toString(), QStringLiteral("verified"));
    QVERIFY(linuxRec.value(QStringLiteral("evidence")).isObject());
    QCOMPARE(linuxRec.value(QStringLiteral("evidence")).toObject()
                 .value(QStringLiteral("interactive")).toBool(), true);
    const auto windows = recordFor(report, QStringLiteral("1.20.1"), QStringLiteral("windows-amd64"));
    QCOMPARE(windows.value(QStringLiteral("status")).toString(), QStringLiteral("verified"));
    // 同版本其他目标不受影响。
    for (const auto &target : {QStringLiteral("windows-arm64"), QStringLiteral("linux-arm64"),
                               QStringLiteral("macos-amd64"), QStringLiteral("macos-arm64")}) {
        const auto record = recordFor(report, QStringLiteral("1.20.1"), target);
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QVERIFY(record.value(QStringLiteral("evidence")).isNull());
    }
    // 已知限制证据附着后状态与说明来自台账。
    const auto legacyRecord = recordFor(report, QStringLiteral("1.12.2"), QStringLiteral("linux-amd64"));
    QCOMPARE(legacyRecord.value(QStringLiteral("status")).toString(), QStringLiteral("known-limitation"));
    QVERIFY(hasCode(legacyRecord.value(QStringLiteral("limitations")).toArray(),
                    QStringLiteral("recorded-limitation")));
    // 两条不精确证据不附着，进入警告并可定位原因。
    const auto warnings = report.value(QStringLiteral("evidenceWarnings")).toArray();
    QCOMPARE(warnings.size(), 2);
    QStringList warningCodes;
    for (const auto &value : warnings)
        warningCodes << value.toObject().value(QStringLiteral("reason")).toString();
    warningCodes.sort();
    QCOMPARE(warningCodes, QStringList({QStringLiteral("architecture-or-runtime-mismatch"),
                                        QStringLiteral("java-mismatch")}));
    const auto evidenceTotals = report.value(QStringLiteral("totals")).toObject()
                                    .value(QStringLiteral("evidence")).toObject();
    QCOMPARE(evidenceTotals.value(QStringLiteral("records")).toInt(), 5);
    QCOMPARE(evidenceTotals.value(QStringLiteral("attached")).toInt(), 3);
    QCOMPARE(evidenceTotals.value(QStringLiteral("unmatched")).toInt(), 2);
    QVERIFY(result.summary.contains(QStringLiteral("精确匹配 3 条")));
    QVERIFY(result.summary.contains(QStringLiteral("未匹配 2 条")));
}

void CompatTests::missingAndCorruptInputsAreRecordedAndChecksContinue()
{
    TestBatch batch;
    const auto goodIndex = batch.registerIndex(QStringLiteral("5"), simpleIndex(false, false, 2, QStringLiteral("good")));
    batch.addVersion(QStringLiteral("1.20.1"), QStringLiteral("release"),
                     modernMetadata(QStringLiteral("1.20.1"), QStringLiteral("release"), 17,
                                    QStringLiteral("java-runtime-gamma"),
                                    modernLibraries(true)),
                     goodIndex);

    // 缺版本描述文件：清单有 SHA1，但缓存文件不存在。
    batch.addRawVersion(QStringLiteral("missing-meta"), QStringLiteral("release"),
                        jsonBytes(modernMetadata(QStringLiteral("missing-meta"), QStringLiteral("release"), 17,
                                                 QStringLiteral("java-runtime-gamma"),
                                                 modernLibraries(true))),
                        false);
    // 元数据不是 JSON 对象：SHA1 与文件一致，因此能定位到 JSON 非法。
    batch.addRawVersion(QStringLiteral("corrupt-json"), QStringLiteral("release"),
                        QByteArray("{not-json"));
    // SHA1 不匹配：文件被替换成其它内容。
    {
        const auto body = jsonBytes(modernMetadata(QStringLiteral("sha-mismatch"), QStringLiteral("release"), 17,
                                                   QStringLiteral("java-runtime-gamma"),
                                                   modernLibraries(true)));
        batch.addRawVersion(QStringLiteral("sha-mismatch"), QStringLiteral("release"), body, true);
        // 追加空白字符使文件内容 SHA1 与清单声明不一致（JSON 本身仍是对象）。
        putFile(batch.metadataPaths.value(QStringLiteral("sha-mismatch")), body + QByteArray(" "));
    }
    // 标识不符：文件内容有效且 SHA1 匹配，但描述里的 id 与清单不同。
    {
        auto metadata = modernMetadata(QStringLiteral("wrong-id"), QStringLiteral("release"), 17,
                                       QStringLiteral("java-runtime-gamma"), modernLibraries(true));
        metadata.insert(QStringLiteral("id"), QStringLiteral("wrong-id-in-file"));
        batch.addRawVersion(QStringLiteral("id-mismatch"), QStringLiteral("release"), jsonBytes(metadata));
    }
    // 资源索引缺失：映射与声明都在，但缓存文件被删。
    {
        const auto index = batch.registerIndex(QStringLiteral("6"), simpleIndex(false, false, 2, QStringLiteral("missing-index")));
        batch.addVersion(QStringLiteral("index-missing"), QStringLiteral("release"),
                         modernMetadata(QStringLiteral("index-missing"), QStringLiteral("release"), 17,
                                        QStringLiteral("java-runtime-gamma"), modernLibraries(true)),
                         index);
        QFile::remove(batch.absolute(QStringLiteral("aux/asset-indexes/")
                                     + index.value(QStringLiteral("sha1")).toString()
                                     + QStringLiteral(".json")));
    }
    // 资源索引内容被替换：SHA1 不符。
    {
        const auto index = batch.registerIndex(QStringLiteral("7"), simpleIndex(false, false, 2, QStringLiteral("corrupt-index")));
        batch.addVersion(QStringLiteral("index-corrupt"), QStringLiteral("release"),
                         modernMetadata(QStringLiteral("index-corrupt"), QStringLiteral("release"), 17,
                                        QStringLiteral("java-runtime-gamma"), modernLibraries(true)),
                         index);
        putFile(batch.absolute(QStringLiteral("aux/asset-indexes/")
                               + index.value(QStringLiteral("sha1")).toString()
                               + QStringLiteral(".json")),
                jsonBytes(simpleIndex(false, false, 2, QStringLiteral("evil"))));
    }
    // 资源索引不是合法 JSON：SHA1 与大小均匹配。
    {
        const auto index = batch.registerIndex(QStringLiteral("8"), QByteArray("{bad-index"), 0);
        batch.addVersion(QStringLiteral("index-bad-json"), QStringLiteral("release"),
                         modernMetadata(QStringLiteral("index-bad-json"), QStringLiteral("release"), 17,
                                        QStringLiteral("java-runtime-gamma"), modernLibraries(true)),
                         index);
    }
    // 资源索引对象表非法。
    {
        QJsonObject objects;
        QJsonObject bad;
        bad.insert(QStringLiteral("hash"), QStringLiteral("not-a-hash"));
        bad.insert(QStringLiteral("size"), -1);
        objects.insert(QStringLiteral("assets/x/bad"), bad);
        QJsonObject index;
        index.insert(QStringLiteral("objects"), objects);
        const auto registered = batch.registerIndex(QStringLiteral("9"), index, 0);
        batch.addVersion(QStringLiteral("index-bad-objects"), QStringLiteral("release"),
                         modernMetadata(QStringLiteral("index-bad-objects"), QStringLiteral("release"), 17,
                                        QStringLiteral("java-runtime-gamma"), modernLibraries(true)),
                         registered);
    }
    // 对象大小合计与声明 totalSize 不符。
    {
        const auto index = batch.registerIndex(QStringLiteral("10"), simpleIndex(false, false, 1, QStringLiteral("total")), 999);
        batch.addVersion(QStringLiteral("index-total-mismatch"), QStringLiteral("release"),
                         modernMetadata(QStringLiteral("index-total-mismatch"), QStringLiteral("release"), 17,
                                        QStringLiteral("java-runtime-gamma"), modernLibraries(true)),
                         index);
    }
    // 旧布局标记冲突。
    {
        QJsonObject index = simpleIndex(true, true, 1, QStringLiteral("conflict"));
        const auto registered = batch.registerIndex(QStringLiteral("11"), index);
        batch.addVersion(QStringLiteral("index-layout-conflict"), QStringLiteral("release"),
                         modernMetadata(QStringLiteral("index-layout-conflict"), QStringLiteral("release"), 17,
                                        QStringLiteral("java-runtime-gamma"), modernLibraries(true)),
                         registered);
    }
    // 下载项声明损坏：依赖库 artifact 缺少有效 SHA1；元数据本身与资源索引有效。
    {
        auto libraries = modernLibraries(true);
        auto first = libraries.at(0).toObject();
        auto downloads = first.value(QStringLiteral("downloads")).toObject();
        auto artifact = downloads.value(QStringLiteral("artifact")).toObject();
        artifact.insert(QStringLiteral("sha1"), QStringLiteral("not-a-sha1"));
        artifact.insert(QStringLiteral("size"), -1);
        downloads.insert(QStringLiteral("artifact"), artifact);
        first.insert(QStringLiteral("downloads"), downloads);
        libraries.replace(0, first);
        batch.addVersion(QStringLiteral("bad-download"), QStringLiteral("release"),
                         modernMetadata(QStringLiteral("bad-download"), QStringLiteral("release"), 17,
                                        QStringLiteral("java-runtime-gamma"), libraries),
                         batch.registerIndex(QStringLiteral("12"), simpleIndex(false, false, 1, QStringLiteral("dl"))));
    }
    // 未声明 assetIndex。
    {
        batch.addVersion(QStringLiteral("no-index-decl"), QStringLiteral("release"),
                         modernMetadata(QStringLiteral("no-index-decl"), QStringLiteral("release"), 17,
                                        QStringLiteral("java-runtime-gamma"), modernLibraries(true)),
                         QJsonObject());
    }

    batch.writeJavaCatalog(defaultJavaCatalog());
    batch.writeMappings();
    batch.writeManifest();
    const auto result = runCompatCheck(batch.options());
    QVERIFY2(result.ok, qPrintable(result.error));
    const auto &report = result.report;
    const int versions = 13;
    QCOMPARE(report.value(QStringLiteral("records")).toArray().size(), versions * 6);
    QCOMPARE(report.value(QStringLiteral("completeness")).toObject()
                 .value(QStringLiteral("complete")).toBool(), true);
    QCOMPARE(report.value(QStringLiteral("totals")).toObject()
                 .value(QStringLiteral("byStatus")).toObject()
                 .value(QStringLiteral("input-missing")).toInt(), (versions - 1) * 6);

    // 正常组合不受任何坏输入影响，仍待验证且无输入缺失。
    for (const auto &target : compatTargets()) {
        const auto record = recordFor(report, QStringLiteral("1.20.1"), target.id);
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QVERIFY(record.value(QStringLiteral("inputGaps")).toArray().isEmpty());
    }

    auto expectGap = [&report](const QString &version, const QString &code) {
        for (const auto &target : compatTargets()) {
            const auto record = recordFor(report, version, target.id);
            QVERIFY2(record.value(QStringLiteral("status")).toString()
                         == QStringLiteral("input-missing"),
                     qPrintable(version + QLatin1Char('@') + target.id));
            QVERIFY2(hasCode(record.value(QStringLiteral("inputGaps")).toArray(), code),
                     qPrintable(version + QLatin1Char('@') + target.id + QStringLiteral(" 缺 ")
                                + code + QStringLiteral("，实际：")
                                + codesOf(record.value(QStringLiteral("inputGaps")).toArray())
                                      .join(QLatin1Char(','))));
            QCOMPARE(record.value(QStringLiteral("planAvailable")).toBool(), false);
        }
    };
    expectGap(QStringLiteral("missing-meta"), QStringLiteral("metadata-missing"));
    expectGap(QStringLiteral("corrupt-json"), QStringLiteral("metadata-invalid-json"));
    expectGap(QStringLiteral("sha-mismatch"), QStringLiteral("metadata-sha1-mismatch"));
    expectGap(QStringLiteral("id-mismatch"), QStringLiteral("metadata-id-mismatch"));
    expectGap(QStringLiteral("index-missing"), QStringLiteral("asset-index-missing"));
    expectGap(QStringLiteral("index-corrupt"), QStringLiteral("asset-index-sha1-mismatch"));
    expectGap(QStringLiteral("index-bad-json"), QStringLiteral("asset-index-invalid-json"));
    expectGap(QStringLiteral("index-bad-objects"), QStringLiteral("asset-index-objects-invalid"));
    expectGap(QStringLiteral("index-total-mismatch"), QStringLiteral("asset-index-total-mismatch"));
    expectGap(QStringLiteral("index-layout-conflict"), QStringLiteral("asset-index-layout-conflict"));
    expectGap(QStringLiteral("bad-download"), QStringLiteral("download-item-invalid"));
    expectGap(QStringLiteral("no-index-decl"), QStringLiteral("asset-index-missing"));

    // 元数据不可信时无法继续核对其它维度，但仍给出上下文并保留该版本全部组合。
    {
        const auto record = recordFor(report, QStringLiteral("missing-meta"), QStringLiteral("linux-amd64"));
        QCOMPARE(record.value(QStringLiteral("libraries")).toObject()
                     .value(QStringLiteral("checked")).toBool(), false);
        QCOMPARE(record.value(QStringLiteral("arguments")).toObject()
                     .value(QStringLiteral("checked")).toBool(), false);
        QVERIFY(record.value(QStringLiteral("assetIndex")).toObject()
                    .value(QStringLiteral("checked")).toBool() == false);
        const auto detail = record.value(QStringLiteral("inputGaps")).toArray().at(0).toObject()
                                .value(QStringLiteral("detail")).toString();
        QVERIFY(detail.contains(QStringLiteral("missing-meta")));
        QVERIFY(detail.contains(QStringLiteral("versions/")));
    }
    // 元数据可信但资源索引缺失时，依赖库/参数/Java 维度仍被逐项核对，单项失败不中断。
    {
        const auto record = recordFor(report, QStringLiteral("index-missing"), QStringLiteral("linux-amd64"));
        QCOMPARE(record.value(QStringLiteral("libraries")).toObject()
                     .value(QStringLiteral("checked")).toBool(), true);
        QVERIFY(record.value(QStringLiteral("libraries")).toObject()
                    .value(QStringLiteral("selected")).toInt() > 0);
        QCOMPARE(record.value(QStringLiteral("arguments")).toObject()
                     .value(QStringLiteral("gameArgumentsForTarget")).toInt(), 6);
        QCOMPARE(record.value(QStringLiteral("java")).toObject()
                     .value(QStringLiteral("requirement")).toObject()
                     .value(QStringLiteral("major")).toInt(), 17);
        QCOMPARE(record.value(QStringLiteral("java")).toObject()
                     .value(QStringLiteral("officialRuntime")).toObject()
                     .value(QStringLiteral("available")).toBool(), true);
        const auto index = record.value(QStringLiteral("assetIndex")).toObject();
        QCOMPARE(index.value(QStringLiteral("checked")).toBool(), true);
        QCOMPARE(index.value(QStringLiteral("verified")).toBool(), false);
        const auto detail = record.value(QStringLiteral("inputGaps")).toArray().at(0).toObject()
                                .value(QStringLiteral("detail")).toString();
        QVERIFY(detail.contains(QStringLiteral("index-missing")));
        QVERIFY(detail.contains(QStringLiteral("https://")));
    }
    // 标识不符时仍能核对其它维度，但状态是输入缺失并保留具体上下文。
    {
        const auto record = recordFor(report, QStringLiteral("id-mismatch"), QStringLiteral("linux-amd64"));
        QCOMPARE(record.value(QStringLiteral("libraries")).toObject()
                     .value(QStringLiteral("checked")).toBool(), true);
        QVERIFY(record.value(QStringLiteral("inputGaps")).toArray().at(0).toObject()
                    .value(QStringLiteral("detail")).toString()
                    .contains(QStringLiteral("wrong-id-in-file")));
    }
    // 下载项声明损坏：依赖库/参数/资源索引仍被逐项核对，并给出具体问题。
    {
        const auto record = recordFor(report, QStringLiteral("bad-download"), QStringLiteral("linux-amd64"));
        QCOMPARE(record.value(QStringLiteral("libraries")).toObject()
                     .value(QStringLiteral("checked")).toBool(), true);
        QCOMPARE(record.value(QStringLiteral("assetIndex")).toObject()
                     .value(QStringLiteral("verified")).toBool(), true);
        const auto downloadItems = record.value(QStringLiteral("downloadItems")).toObject();
        QCOMPARE(downloadItems.value(QStringLiteral("checked")).toBool(), true);
        QVERIFY(downloadItems.value(QStringLiteral("problems")).toArray().size() >= 1);
        QVERIFY(record.value(QStringLiteral("inputGaps")).toArray().at(0).toObject()
                    .value(QStringLiteral("detail")).toString().contains(QStringLiteral("not-a-sha1")));
    }
    // 对象表非法时仍记录对象总数与坏项数。
    {
        const auto record = recordFor(report, QStringLiteral("index-bad-objects"), QStringLiteral("linux-amd64"));
        const auto index = record.value(QStringLiteral("assetIndex")).toObject();
        QCOMPARE(index.value(QStringLiteral("objects")).toInt(), 1);
        QCOMPARE(index.value(QStringLiteral("badObjects")).toInt(), 1);
        QCOMPARE(index.value(QStringLiteral("verified")).toBool(), false);
    }
}

void CompatTests::missingJavaCatalogIsInputGapForLookupTargets()
{
    TestBatch batch;
    const auto index = batch.registerIndex(QStringLiteral("5"), simpleIndex(false, false, 2, QStringLiteral("j")));
    batch.addVersion(QStringLiteral("1.20.1"), QStringLiteral("release"),
                     modernMetadata(QStringLiteral("1.20.1"), QStringLiteral("release"), 17,
                                    QStringLiteral("java-runtime-gamma"),
                                    modernLibraries(true)),
                     index);
    batch.writeMappings();
    batch.writeManifest();

    // 未提供 all.json：需要查询官方运行时的目标按输入缺失记录；Linux ARM64 本来就没有
    // all.json 平台键，不因清单缺失而被误判为输入缺失。
    {
        const auto result = runCompatCheck(batch.options());
        QVERIFY2(result.ok, qPrintable(result.error));
        for (const auto &target : compatTargets()) {
            const auto record = recordFor(result.report, QStringLiteral("1.20.1"), target.id);
            if (target.id == QStringLiteral("linux-arm64")) {
                QCOMPARE(record.value(QStringLiteral("status")).toString(),
                         QStringLiteral("pending-verification"));
                QCOMPARE(record.value(QStringLiteral("planAvailable")).toBool(), true);
                QCOMPARE(record.value(QStringLiteral("requiresUserJava")).toBool(), true);
                QVERIFY(!hasCode(record.value(QStringLiteral("inputGaps")).toArray(),
                                 QStringLiteral("java-catalog-missing")));
                QVERIFY(hasCode(record.value(QStringLiteral("limitations")).toArray(),
                                QStringLiteral("official-runtime-missing")));
            } else {
                QCOMPARE(record.value(QStringLiteral("status")).toString(),
                         QStringLiteral("input-missing"));
                QVERIFY(hasCode(record.value(QStringLiteral("inputGaps")).toArray(),
                                QStringLiteral("java-catalog-missing")));
                QCOMPARE(record.value(QStringLiteral("planAvailable")).toBool(), false);
                QCOMPARE(record.value(QStringLiteral("java")).toObject()
                             .value(QStringLiteral("officialRuntime")).toObject()
                             .value(QStringLiteral("checked")).toBool(), false);
                // 其它维度仍然完成核对。
                QCOMPARE(record.value(QStringLiteral("libraries")).toObject()
                             .value(QStringLiteral("checked")).toBool(), true);
                QCOMPARE(record.value(QStringLiteral("arguments")).toObject()
                             .value(QStringLiteral("gameArgumentsForTarget")).toInt(), 6);
                QCOMPARE(record.value(QStringLiteral("assetIndex")).toObject()
                             .value(QStringLiteral("verified")).toBool(), true);
            }
        }
    }
    // 清单存在但不是 JSON 对象：java-catalog-invalid。
    putFile(batch.auxDirectory + QStringLiteral("/java/all.json"), QByteArray("{bad-java"));
    batch.urlMap.insert(javaRuntimesUrl(), QStringLiteral("aux/java/all.json"));
    batch.writeMappings();
    {
        const auto result = runCompatCheck(batch.options());
        QVERIFY2(result.ok, qPrintable(result.error));
        const auto record = recordFor(result.report, QStringLiteral("1.20.1"), QStringLiteral("windows-amd64"));
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("input-missing"));
        QVERIFY(hasCode(record.value(QStringLiteral("inputGaps")).toArray(),
                        QStringLiteral("java-catalog-invalid")));
        const auto linuxArm = recordFor(result.report, QStringLiteral("1.20.1"), QStringLiteral("linux-arm64"));
        QCOMPARE(linuxArm.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
    }
}

void CompatTests::ledgerRecordRejectsInvalidAndProtectsOtherCombinations()
{
    QTemporaryDir temp;
    const auto ledgerPath = temp.filePath(QStringLiteral("ledger/records.json"));
    auto linuxRecord = verifiedRecord(QStringLiteral("vanilla"), QStringLiteral("1.20.1"),
                                      QStringLiteral("linux-amd64"), QStringLiteral("linux"),
                                      QStringLiteral("amd64"), QStringLiteral("x86_64"),
                                      QStringLiteral("native"), 17,
                                      QStringLiteral("java-runtime-gamma"));
    auto windowsRecord = verifiedRecord(QStringLiteral("vanilla"), QStringLiteral("1.20.1"),
                                        QStringLiteral("windows-amd64"), QStringLiteral("windows"),
                                        QStringLiteral("amd64"), QStringLiteral("x86_64"),
                                        QStringLiteral("native"), 17,
                                        QStringLiteral("java-runtime-gamma"));

    CompatRecordOptions options;
    options.now = QStringLiteral("2026-12-22T06:00:00Z");
    const auto first = recordCompatResult(ledgerPath, linuxRecord, options);
    QVERIFY2(first.ok, qPrintable(first.error));
    QVERIFY(first.changed);
    QVERIFY(!first.replaced);
    QCOMPARE(first.recordCount, 1);
    QVERIFY(QFileInfo::exists(ledgerPath));
    const auto afterFirst = readAll(ledgerPath);

    const auto second = recordCompatResult(ledgerPath, windowsRecord, options);
    QVERIFY2(second.ok, qPrintable(second.error));
    QVERIFY(second.changed);
    QCOMPARE(second.recordCount, 2);
    const auto afterSecond = readAll(ledgerPath);
    auto secondBefore = QJsonDocument::fromJson(afterSecond).object()
                            .value(QStringLiteral("records")).toArray();
    QCOMPARE(secondBefore.size(), 2);

    // 同一组合相同内容重复回填：不改写台账。
    {
        CompatRecordOptions later;
        later.now = QStringLiteral("2026-12-22T07:00:00Z");
        const auto repeat = recordCompatResult(ledgerPath, linuxRecord, later);
        QVERIFY2(repeat.ok, qPrintable(repeat.error));
        QVERIFY(!repeat.changed);
        QVERIFY(!repeat.replaced);
        QCOMPARE(repeat.recordCount, 2);
        QCOMPARE(readAll(ledgerPath), afterSecond);
    }
    // 同一组合不同内容默认拒绝，原文件不变。
    {
        QJsonObject changed = linuxRecord;
        auto evidence = changed.value(QStringLiteral("evidence")).toObject();
        evidence.insert(QStringLiteral("observation"), QStringLiteral("夹具：补充新的实机观察"));
        changed.insert(QStringLiteral("evidence"), evidence);
        const auto conflict = recordCompatResult(ledgerPath, changed, options);
        QVERIFY(!conflict.ok);
        QVERIFY(conflict.error.contains(QStringLiteral("--replace")));
        QVERIFY(conflict.error.contains(QStringLiteral("其他组合不会被改动")));
        QCOMPARE(readAll(ledgerPath), afterSecond);

        CompatRecordOptions replaceOptions;
        replaceOptions.replace = true;
        replaceOptions.now = QStringLiteral("2026-12-22T08:00:00Z");
        const auto replaced = recordCompatResult(ledgerPath, changed, replaceOptions);
        QVERIFY2(replaced.ok, qPrintable(replaced.error));
        QVERIFY(replaced.changed);
        QVERIFY(replaced.replaced);
        QCOMPARE(replaced.recordCount, 2);
        const auto afterReplace = ledgerRecords(ledgerPath);
        QCOMPARE(afterReplace.size(), 2);
        // 另一组合（Windows AMD64）内容保持原值，只更新目标组合。
        QJsonObject windowsAfter;
        QJsonObject linuxAfter;
        for (const auto &value : afterReplace) {
            const auto record = value.toObject();
            if (record.value(QStringLiteral("target")).toString() == QStringLiteral("windows-amd64"))
                windowsAfter = record;
            if (record.value(QStringLiteral("target")).toString() == QStringLiteral("linux-amd64"))
                linuxAfter = record;
        }
        QJsonObject windowsBefore;
        for (const auto &value : secondBefore) {
            const auto record = value.toObject();
            if (record.value(QStringLiteral("target")).toString() == QStringLiteral("windows-amd64"))
                windowsBefore = record;
        }
        QCOMPARE(windowsAfter, windowsBefore);
        QCOMPARE(linuxAfter.value(QStringLiteral("updatedAt")).toString(),
                 QStringLiteral("2026-12-22T08:00:00Z"));
        QCOMPARE(linuxAfter.value(QStringLiteral("evidence")).toObject()
                     .value(QStringLiteral("observation")).toString(),
                 QStringLiteral("夹具：补充新的实机观察"));
    }
    // 同一版本不同 Java 组合分别保存，不覆盖其他组合。
    {
        auto java21 = linuxRecord;
        QJsonObject java;
        java.insert(QStringLiteral("major"), 21);
        java.insert(QStringLiteral("component"), QStringLiteral("java-runtime-delta"));
        java21.insert(QStringLiteral("java"), java);
        auto evidence = java21.value(QStringLiteral("evidence")).toObject();
        evidence.insert(QStringLiteral("javaVersion"), QStringLiteral("21.0.1"));
        evidence.insert(QStringLiteral("javaComponent"), QStringLiteral("java-runtime-delta"));
        java21.insert(QStringLiteral("evidence"), evidence);
        const auto third = recordCompatResult(ledgerPath, java21, options);
        QVERIFY2(third.ok, qPrintable(third.error));
        QVERIFY(third.changed);
        QCOMPARE(third.recordCount, 3);
        QCOMPARE(third.key, QStringLiteral("vanilla:1.20.1|linux-amd64|x86_64|native|java:21:java-runtime-delta"));
        const auto all = ledgerRecords(ledgerPath);
        QSet<QString> keys;
        int java17Count = 0;
        int java21Count = 0;
        for (const auto &value : all) {
            auto record = value.toObject();
            const auto target = record.value(QStringLiteral("target")).toString();
            const auto major = record.value(QStringLiteral("java")).toObject()
                                   .value(QStringLiteral("major")).toInt();
            if (target == QStringLiteral("linux-amd64") && major == 17) ++java17Count;
            if (target == QStringLiteral("linux-amd64") && major == 21) ++java21Count;
            CompatEvidenceRecord parsed;
            QString error;
            QVERIFY2(CompatEvidenceRecord::fromJson(record, &parsed, &error), qPrintable(error));
            keys.insert(parsed.key());
        }
        QCOMPARE(java17Count, 1);
        QCOMPARE(java21Count, 1);
        QCOMPARE(keys.size(), 3);
    }

    // 台账校验：架构/目标不一致、错误字段、未知状态等一律拒绝，且不改写文件。
    const auto beforeInvalid = readAll(ledgerPath);
    QVector<QJsonObject> invalidCases;
    {
        auto bad = linuxRecord;
        bad.insert(QStringLiteral("architecture"), QStringLiteral("arm64"));
        invalidCases.append(bad);
    }
    {
        auto bad = verifiedRecord(QStringLiteral("vanilla"), QStringLiteral("1.20.1"),
                                  QStringLiteral("windows-arm64"), QStringLiteral("windows"),
                                  QStringLiteral("arm64"), QStringLiteral("x86_64"),
                                  QStringLiteral("native"), 17,
                                  QStringLiteral("java-runtime-gamma"));
        invalidCases.append(bad); // arm64 目标的原生组合不能填 x86_64
    }
    {
        auto bad = verifiedRecord(QStringLiteral("vanilla"), QStringLiteral("1.20.1"),
                                  QStringLiteral("linux-amd64"), QStringLiteral("linux"),
                                  QStringLiteral("amd64"), QStringLiteral("x86_64"),
                                  QStringLiteral("translated"), 17,
                                  QStringLiteral("java-runtime-gamma"));
        invalidCases.append(bad); // 非 ARM64 目标不能记录整套 x64 转译
    }
    {
        auto bad = linuxRecord;
        bad.insert(QStringLiteral("target"), QStringLiteral("linux-x86"));
        invalidCases.append(bad);
    }
    {
        auto bad = linuxRecord;
        bad.insert(QStringLiteral("status"), QStringLiteral("done"));
        invalidCases.append(bad);
    }
    {
        auto bad = linuxRecord;
        auto evidence = bad.value(QStringLiteral("evidence")).toObject();
        evidence.insert(QStringLiteral("interactive"), false);
        bad.insert(QStringLiteral("evidence"), evidence);
        invalidCases.append(bad); // verified 必须进入可交互界面
    }
    {
        auto bad = linuxRecord;
        auto evidence = bad.value(QStringLiteral("evidence")).toObject();
        evidence.insert(QStringLiteral("report"), QString());
        bad.insert(QStringLiteral("evidence"), evidence);
        invalidCases.append(bad);
    }
    {
        auto bad = linuxRecord;
        auto evidence = bad.value(QStringLiteral("evidence")).toObject();
        evidence.insert(QStringLiteral("javaVersion"), QString());
        bad.insert(QStringLiteral("evidence"), evidence);
        invalidCases.append(bad);
    }
    {
        auto bad = linuxRecord;
        bad.insert(QStringLiteral("status"), QStringLiteral("known-limitation"));
        invalidCases.append(bad); // 缺 limitation/alternative
    }
    {
        auto bad = linuxRecord;
        bad.insert(QStringLiteral("kind"), QStringLiteral("component"));
        invalidCases.append(bad); // component 缺 component 对象
    }
    {
        auto bad = linuxRecord;
        QJsonObject java;
        java.insert(QStringLiteral("major"), 0);
        java.insert(QStringLiteral("component"), QStringLiteral("jre-legacy"));
        bad.insert(QStringLiteral("java"), java);
        invalidCases.append(bad);
    }
    for (const auto &bad : invalidCases) {
        const auto outcome = recordCompatResult(ledgerPath, bad, options);
        QVERIFY2(!outcome.ok, qPrintable(QJsonDocument(bad).toJson(QJsonDocument::Compact)));
        QCOMPARE(readAll(ledgerPath), beforeInvalid);
    }
    // 损坏台账：拒绝记录，不覆盖原文件。
    const auto corruptPath = temp.filePath(QStringLiteral("corrupt.json"));
    putFile(corruptPath, QByteArray("{broken"));
    const auto corruptResult = recordCompatResult(corruptPath, linuxRecord, options);
    QVERIFY(!corruptResult.ok);
    QVERIFY(corruptResult.error.contains(QStringLiteral("证据台账")));
    QCOMPARE(readAll(corruptPath), QByteArray("{broken"));

    // 状态证据持久化：写入台账后重新检查，verified 状态与 Java/目标精确绑定。
    TestBatch batch;
    const auto modern = batch.registerIndex(QStringLiteral("5"), simpleIndex(false, false, 2, QStringLiteral("m")));
    batch.addVersion(QStringLiteral("1.20.1"), QStringLiteral("release"),
                     modernMetadata(QStringLiteral("1.20.1"), QStringLiteral("release"), 17,
                                    QStringLiteral("java-runtime-gamma"),
                                    modernLibraries(true)),
                     modern);
    batch.writeJavaCatalog(defaultJavaCatalog());
    batch.writeMappings();
    batch.writeManifest();
    const auto copyPath = temp.filePath(QStringLiteral("copy.json"));
    QFile::copy(ledgerPath, copyPath);
    const auto firstCheck = runCompatCheck(batch.options(copyPath));
    QVERIFY2(firstCheck.ok, qPrintable(firstCheck.error));
    for (const auto &target : {QStringLiteral("linux-amd64"), QStringLiteral("windows-amd64")}) {
        const auto record = recordFor(firstCheck.report, QStringLiteral("1.20.1"), target);
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("verified"));
    }
    // java21 记录与当前方案不一致 → 不附着，保留为警告。
    const auto warnings = firstCheck.report.value(QStringLiteral("evidenceWarnings")).toArray();
    QCOMPARE(warnings.size(), 1);
    QCOMPARE(warnings.at(0).toObject().value(QStringLiteral("reason")).toString(),
             QStringLiteral("java-mismatch"));
    // 再次读取同一份持久化台账，状态保持一致。
    const auto secondCheck = runCompatCheck(batch.options(copyPath));
    QVERIFY2(secondCheck.ok, qPrintable(secondCheck.error));
    for (const auto &target : {QStringLiteral("linux-amd64"), QStringLiteral("windows-amd64")}) {
        const auto record = recordFor(secondCheck.report, QStringLiteral("1.20.1"), target);
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("verified"));
    }
    QCOMPARE(recordFor(secondCheck.report, QStringLiteral("1.20.1"), QStringLiteral("macos-amd64"))
                 .value(QStringLiteral("status")).toString(),
             QStringLiteral("pending-verification"));
}

void CompatTests::officialEvidenceLedgerAttachesAndSamplesCoverRequirements()
{
    TestBatch batch;
    makeFullBaseline(batch);
    const auto ledgerPath = QFINDTESTDATA("../docs/evidence/31-compat-evidence.json");
    QVERIFY2(QFileInfo::exists(ledgerPath), qPrintable(ledgerPath));
    const auto result = runCompatCheck(batch.options(ledgerPath));
    QVERIFY2(result.ok, qPrintable(result.error));
    const auto &report = result.report;

    // 官方原版：工单 14/15 的 6 个 Linux AMD64 组合 + 工单 33 的 1.17.1/1.21.11/26.4.1。
    const QSet<QString> expectedVerified{
        QStringLiteral("1.20.1"), QStringLiteral("1.12.2"), QStringLiteral("1.6.4"),
        QStringLiteral("13w41a"), QStringLiteral("a1.2.6"), QStringLiteral("b1.7.3"),
        QStringLiteral("1.17.1"), QStringLiteral("1.21.11"), QStringLiteral("26.4.1")};
    const auto verifiedMatrix = report.value(QStringLiteral("totals")).toObject()
                                    .value(QStringLiteral("verifiedMatrix")).toArray();
    QCOMPARE(verifiedMatrix.size(), 9);
    QSet<QString> actualVerified;
    for (const auto &value : verifiedMatrix) {
        const auto object = value.toObject();
        QCOMPARE(object.value(QStringLiteral("target")).toString(), QStringLiteral("linux-amd64"));
        QCOMPARE(object.value(QStringLiteral("runtimeMode")).toString(), QStringLiteral("native"));
        actualVerified.insert(object.value(QStringLiteral("version")).toString());
    }
    QCOMPARE(actualVerified, expectedVerified);
    for (const auto &value : report.value(QStringLiteral("records")).toArray()) {
        const auto record = value.toObject();
        const auto version = record.value(QStringLiteral("version")).toString();
        const auto target = record.value(QStringLiteral("target")).toString();
        if (expectedVerified.contains(version) && target == QStringLiteral("linux-amd64")) {
            QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("verified"));
            QCOMPARE(record.value(QStringLiteral("evidence")).toObject()
                         .value(QStringLiteral("interactive")).toBool(), true);
            QCOMPARE(record.value(QStringLiteral("evidence")).toObject()
                         .value(QStringLiteral("sourceMode")).toString(),
                     QStringLiteral("official"));
        } else {
            QVERIFY2(record.value(QStringLiteral("status")).toString() != QStringLiteral("verified"),
                     qPrintable(version + QLatin1Char('@') + target));
        }
    }
    // 1.12.2 原版与 1.10.2：前者已实测；后者原版仍待验证（只实测了 LiteLoader 组合）。
    QCOMPARE(recordFor(report, QStringLiteral("1.12.2"), QStringLiteral("linux-amd64"))
                 .value(QStringLiteral("status")).toString(),
             QStringLiteral("verified"));
    QCOMPARE(recordFor(report, QStringLiteral("1.10.2"), QStringLiteral("linux-amd64"))
                 .value(QStringLiteral("status")).toString(),
             QStringLiteral("pending-verification"));

    // 组件：9 个兼容定义 × 6 目标，只有 Linux AMD64 已实测；其余目标明确待验证。
    const auto components = report.value(QStringLiteral("components")).toArray();
    QCOMPARE(components.size(), 54);
    int componentVerified = 0;
    int componentKnownLimitation = 0;
    for (const auto &value : components) {
        const auto record = value.toObject();
        const auto status = record.value(QStringLiteral("status")).toString();
        const auto target = record.value(QStringLiteral("target")).toString();
        if (status == QStringLiteral("verified")) {
            ++componentVerified;
            QCOMPARE(target, QStringLiteral("linux-amd64"));
            QVERIFY(record.value(QStringLiteral("evidence")).isObject());
            QCOMPARE(record.value(QStringLiteral("planAvailable")).toBool(), true);
        } else {
            QVERIFY(!record.value(QStringLiteral("evidence")).isObject());
            QCOMPARE(record.value(QStringLiteral("planAvailable")).toBool(), false);
            QVERIFY(hasCode(record.value(QStringLiteral("pendingReasons")).toArray(),
                            QStringLiteral("component-evidence-missing"))
                    || hasCode(record.value(QStringLiteral("pendingReasons")).toArray(),
                               QStringLiteral("component-base-limitation")));
        }
        if (status == QStringLiteral("known-limitation")) ++componentKnownLimitation;
    }
    QCOMPARE(componentVerified, 9);
    QCOMPARE(componentKnownLimitation, 3);
    // 工单 28 的 Forge 47.2.18 + OptiFine I6 是独立的精确组件组合。
    {
        const auto record = findComponent(report, QStringLiteral("forge-optifine"),
                                          QStringLiteral("47.2.18+HD_U_I6"),
                                          QStringLiteral("linux-amd64"));
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("verified"));
        QCOMPARE(record.value(QStringLiteral("target")).toString(), QStringLiteral("linux-amd64"));
        QVERIFY(record.value(QStringLiteral("evidence")).toObject()
                    .value(QStringLiteral("observation")).toString()
                    .contains(QStringLiteral("OptiFine HD I6 Ultra")));
        for (const auto &target : {QStringLiteral("windows-amd64"), QStringLiteral("windows-arm64"),
                                   QStringLiteral("linux-arm64"), QStringLiteral("macos-amd64"),
                                   QStringLiteral("macos-arm64")}) {
            const auto other = findComponent(report, QStringLiteral("forge-optifine"),
                                             QStringLiteral("47.2.18+HD_U_I6"), target);
            QCOMPARE(other.value(QStringLiteral("status")).toString(),
                     QStringLiteral("pending-verification"));
        }
    }
    // LiteLoader 1.10.2：原版待验证，但加载器组合已实测。
    {
        const auto record = findComponent(report, QStringLiteral("liteloader"), QStringLiteral("1.10.2"),
                                          QStringLiteral("linux-amd64"));
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("verified"));
        QCOMPARE(record.value(QStringLiteral("version")).toString(), QStringLiteral("1.10.2"));
        QCOMPARE(record.value(QStringLiteral("baseTargetStatus")).toString(),
                 QStringLiteral("pending-verification"));
        QCOMPARE(record.value(QStringLiteral("evidence")).toObject()
                     .value(QStringLiteral("sourceMode")).toString(),
                 QStringLiteral("official+bmclapi（官方 201 + BMCLAPI 1 + 本地层 1；发布方主机 500）"));
    }
    // NeoForge 保留实际来源方式（BMCLAPI 镜像 + 官方 PGP）。
    {
        const auto record = findComponent(report, QStringLiteral("neoforge"), QStringLiteral("47.1.106"),
                                          QStringLiteral("linux-amd64"));
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("verified"));
        QVERIFY(record.value(QStringLiteral("evidence")).toObject()
                    .value(QStringLiteral("sourceMode")).toString().contains(QStringLiteral("bmclapi")));
        QVERIFY(record.value(QStringLiteral("evidence")).toObject()
                    .value(QStringLiteral("observation")).toString().contains(QStringLiteral("NeoForge v47.1.106")));
    }
    for (const auto &target : {QStringLiteral("windows-amd64"), QStringLiteral("windows-arm64"),
                               QStringLiteral("linux-arm64"), QStringLiteral("macos-amd64"),
                               QStringLiteral("macos-arm64")}) {
        const auto record = findComponent(report, QStringLiteral("fabric-loader"),
                                          QStringLiteral("0.20.1"), target);
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(record.value(QStringLiteral("planAvailable")).toBool(), false);
        QVERIFY(record.value(QStringLiteral("evidence")).isNull());
    }

    // 清单外实验版：深度暗黑实验版 Linux AMD64 已实测；1_16_combat-6 仅预览，全部待验证；
    // 官方清单计数不受影响。
    const auto external = report.value(QStringLiteral("catalogExternal")).toArray();
    QCOMPARE(external.size(), 12);
    const auto deepDark = findExternal(report, QStringLiteral("1.19_deep_dark_experimental_snapshot-1"),
                                       QStringLiteral("linux-amd64"));
    QCOMPARE(deepDark.value(QStringLiteral("status")).toString(), QStringLiteral("verified"));
    QVERIFY(deepDark.value(QStringLiteral("evidence")).isObject());
    QCOMPARE(deepDark.value(QStringLiteral("evidence")).toObject()
                 .value(QStringLiteral("interactive")).toBool(), true);
    QCOMPARE(deepDark.value(QStringLiteral("evidence")).toObject()
                 .value(QStringLiteral("sourceMode")).toString(),
             QStringLiteral("official"));
    for (const auto &target : compatTargets()) {
        if (target.id == QStringLiteral("linux-amd64")) continue;
        const auto record = findExternal(report, QStringLiteral("1.19_deep_dark_experimental_snapshot-1"),
                                         target.id);
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QVERIFY(record.value(QStringLiteral("evidence")).isNull());
        QVERIFY(hasCode(record.value(QStringLiteral("pendingReasons")).toArray(),
                        QStringLiteral("catalog-external-no-evidence")));
    }
    for (const auto &target : compatTargets()) {
        const auto record = findExternal(report, QStringLiteral("1_16_combat-6"), target.id);
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QVERIFY(hasCode(record.value(QStringLiteral("pendingReasons")).toArray(),
                        QStringLiteral("catalog-external-no-evidence")));
    }
    QCOMPARE(report.value(QStringLiteral("totals")).toObject()
                 .value(QStringLiteral("officialVersions")).toInt(), 13);
    QCOMPARE(report.value(QStringLiteral("totals")).toObject()
                 .value(QStringLiteral("combinations")).toInt(), 78);
    QCOMPARE(report.value(QStringLiteral("totals")).toObject()
                 .value(QStringLiteral("catalogExternal")).toObject()
                 .value(QStringLiteral("records")).toInt(), 12);
    QCOMPARE(report.value(QStringLiteral("totals")).toObject()
                 .value(QStringLiteral("catalogExternal")).toObject()
                 .value(QStringLiteral("verified")).toArray().size(), 1);

    // 证据全部精确匹配，没有未匹配记录。
    QVERIFY(report.value(QStringLiteral("evidenceWarnings")).toArray().isEmpty());
    const auto evidenceTotals = report.value(QStringLiteral("totals")).toObject()
                                    .value(QStringLiteral("evidence")).toObject();
    QCOMPARE(evidenceTotals.value(QStringLiteral("records")).toInt(), 19);
    QCOMPARE(evidenceTotals.value(QStringLiteral("attached")).toInt(), 19);
    QCOMPARE(evidenceTotals.value(QStringLiteral("unmatched")).toInt(), 0);

    // 代表样例覆盖工单要求的类别与 Java 8/16/17/21/25，并逐目标列出仍缺实机证据的组合。
    const auto samples = report.value(QStringLiteral("samples")).toArray();
    QCOMPARE(samples.size(), 13);
    QSet<int> javaMajors;
    for (const auto &value : samples) {
        const auto sample = value.toObject();
        if (sample.value(QStringLiteral("javaMajor")).toInt() > 0)
            javaMajors.insert(sample.value(QStringLiteral("javaMajor")).toInt());
        const auto statuses = sample.value(QStringLiteral("targetStatuses")).toObject();
        QCOMPARE(statuses.size(), 6);
        int counted = 0;
        for (const auto &key : {QStringLiteral("verifiedTargets"), QStringLiteral("pendingTargets"),
                                QStringLiteral("limitationTargets"), QStringLiteral("inputMissingTargets")})
            counted += sample.value(key).toArray().size();
        QCOMPARE(counted, 6);
        QCOMPARE(sample.value(QStringLiteral("lacksRealEvidence")).toArray().size(),
                 6 - sample.value(QStringLiteral("verifiedTargets")).toArray().size());
    }
    for (const int major : {8, 16, 17, 21, 25}) QVERIFY2(javaMajors.contains(major), qPrintable(QString::number(major)));
    for (const auto &id : {QStringLiteral("a1.2.6"), QStringLiteral("b1.7.3"),
                           QStringLiteral("1.12.2"), QStringLiteral("1.6.4"),
                           QStringLiteral("1.20.1"), QStringLiteral("26.4.1"),
                           QStringLiteral("1.17.1"), QStringLiteral("1.21.11"),
                           QStringLiteral("13w41a"), QStringLiteral("24w14potato"),
                           QStringLiteral("3D Shareware v1.34"),
                           QStringLiteral("1.14 Pre-Release 1"),
                           QStringLiteral("1.19_deep_dark_experimental_snapshot-1")}) {
        const auto sample = findSample(report, id);
        QVERIFY2(!sample.isEmpty(), qPrintable(id));
        QCOMPARE(sample.value(QStringLiteral("present")).toBool(), true);
    }
    {
        const auto sample = findSample(report, QStringLiteral("1.20.1"));
        QCOMPARE(sample.value(QStringLiteral("verifiedTargets")).toArray().size(), 1);
        QCOMPARE(sample.value(QStringLiteral("verifiedTargets")).toArray().at(0).toString(),
                 QStringLiteral("linux-amd64"));
        QCOMPARE(sample.value(QStringLiteral("lacksRealEvidence")).toArray().size(), 5);
        QCOMPARE(sample.value(QStringLiteral("argumentStyle")).toString(), QStringLiteral("arguments"));
    }
    {
        const auto sample = findSample(report, QStringLiteral("a1.2.6"));
        QCOMPARE(sample.value(QStringLiteral("verifiedTargets")).toArray().at(0).toString(),
                 QStringLiteral("linux-amd64"));
        QCOMPARE(sample.value(QStringLiteral("limitationTargets")).toArray().at(0).toString(),
                 QStringLiteral("linux-arm64"));
        QCOMPARE(sample.value(QStringLiteral("javaMajor")).toInt(), 8);
        QCOMPARE(sample.value(QStringLiteral("argumentStyle")).toString(),
                 QStringLiteral("minecraftArguments"));
    }
    {
        const auto sample = findSample(report, QStringLiteral("1.17.1"));
        QCOMPARE(sample.value(QStringLiteral("javaMajor")).toInt(), 16);
        QCOMPARE(sample.value(QStringLiteral("verifiedTargets")).toArray().size(), 1);
        QCOMPARE(sample.value(QStringLiteral("verifiedTargets")).toArray().at(0).toString(),
                 QStringLiteral("linux-amd64"));
        QCOMPARE(sample.value(QStringLiteral("pendingTargets")).toArray().size(), 4);
        QCOMPARE(sample.value(QStringLiteral("limitationTargets")).toArray().at(0).toString(),
                 QStringLiteral("linux-arm64"));
    }
    {
        const auto sample = findSample(report, QStringLiteral("1.21.11"));
        QCOMPARE(sample.value(QStringLiteral("javaMajor")).toInt(), 21);
        QCOMPARE(sample.value(QStringLiteral("verifiedTargets")).toArray().size(), 1);
    }
    {
        const auto sample = findSample(report, QStringLiteral("26.4.1"));
        QCOMPARE(sample.value(QStringLiteral("javaMajor")).toInt(), 25);
        QCOMPARE(sample.value(QStringLiteral("verifiedTargets")).toArray().size(), 1);
        QCOMPARE(sample.value(QStringLiteral("verifiedTargets")).toArray().at(0).toString(),
                 QStringLiteral("linux-amd64"));
    }
    {
        const auto sample = findSample(report, QStringLiteral("1.19_deep_dark_experimental_snapshot-1"));
        QCOMPARE(sample.value(QStringLiteral("external")).toBool(), true);
        QCOMPARE(sample.value(QStringLiteral("inOfficialCatalog")).toBool(), false);
        QCOMPARE(sample.value(QStringLiteral("verifiedTargets")).toArray().at(0).toString(),
                 QStringLiteral("linux-amd64"));
        QCOMPARE(sample.value(QStringLiteral("javaMajor")).toInt(), 17);
    }
    // 特殊标识的原始空格与标点保留。
    {
        const auto record = recordFor(report, QStringLiteral("3D Shareware v1.34"), QStringLiteral("linux-amd64"));
        QCOMPARE(record.value(QStringLiteral("version")).toString(), QStringLiteral("3D Shareware v1.34"));
        QVERIFY(record.value(QStringLiteral("key")).toString().startsWith(QStringLiteral("vanilla:3D Shareware v1.34|")));
        QVERIFY(report.value(QStringLiteral("manifest")).toObject()
                    .value(QStringLiteral("specialIds")).toArray().contains(QStringLiteral("3D Shareware v1.34")));
        QVERIFY(report.value(QStringLiteral("manifest")).toObject()
                    .value(QStringLiteral("specialIds")).toArray().contains(QStringLiteral("1.14 Pre-Release 1")));
    }
    QVERIFY(result.summary.contains(QStringLiteral("已实测官方原版（9）")));
    QVERIFY(result.summary.contains(QStringLiteral("证据台账：19 条记录，精确匹配 19 条，未匹配 0 条")));
}

void CompatTests::manifestAndLedgerIntegrityFailuresRejectWholeBatch()
{
    // 1) 缺清单。
    {
        TestBatch batch;
        QDir().mkpath(batch.cacheDirectory);
        const auto result = runCompatCheck(batch.options());
        QVERIFY(!result.ok);
        QVERIFY(result.error.contains(QStringLiteral("冻结版本清单")));
        QVERIFY(result.report.isEmpty());
        QVERIFY(result.summary.contains(QStringLiteral("失败")));
    }
    // 2) 清单校验值与 catalog-index.json 不一致。
    {
        TestBatch batch;
        const auto index = batch.registerIndex(QStringLiteral("5"), simpleIndex(false, false, 1));
        batch.addVersion(QStringLiteral("1.20.1"), QStringLiteral("release"),
                         modernMetadata(QStringLiteral("1.20.1"), QStringLiteral("release"), 17,
                                        QStringLiteral("java-runtime-gamma"),
                                        modernLibraries(true)),
                         index);
        batch.writeJavaCatalog(defaultJavaCatalog());
        batch.writeMappings();
        batch.writeManifest();
        const auto manifestPath = batch.cacheDirectory + QStringLiteral("/version_manifest_v2.json");
        putFile(manifestPath, readAll(manifestPath) + QByteArray("\n"));
        const auto result = runCompatCheck(batch.options());
        QVERIFY(!result.ok);
        QVERIFY(result.error.contains(QStringLiteral("冻结清单 SHA1")));
    }
    // 3) 清单 JSON 非法。
    {
        TestBatch batch;
        const auto index = batch.registerIndex(QStringLiteral("5"), simpleIndex(false, false, 1));
        batch.addVersion(QStringLiteral("1.20.1"), QStringLiteral("release"),
                         modernMetadata(QStringLiteral("1.20.1"), QStringLiteral("release"), 17,
                                        QStringLiteral("java-runtime-gamma"),
                                        modernLibraries(true)),
                         index);
        batch.writeJavaCatalog(defaultJavaCatalog());
        batch.writeMappings();
        batch.writeManifest();
        putFile(batch.cacheDirectory + QStringLiteral("/version_manifest_v2.json"), QByteArray("not-json"));
        const auto result = runCompatCheck(batch.options());
        QVERIFY(!result.ok);
        QVERIFY(result.error.contains(QStringLiteral("冻结版本清单")));
    }
    // 4) 版本标识重复：整体拒绝，避免 5616 组合完整性被破坏。
    {
        TestBatch batch;
        const auto index = batch.registerIndex(QStringLiteral("5"), simpleIndex(false, false, 1));
        batch.addVersion(QStringLiteral("1.20.1"), QStringLiteral("release"),
                         modernMetadata(QStringLiteral("1.20.1"), QStringLiteral("release"), 17,
                                        QStringLiteral("java-runtime-gamma"),
                                        modernLibraries(true)),
                         index);
        batch.manifestEntries.append(batch.manifestEntries.at(0));
        batch.writeJavaCatalog(defaultJavaCatalog());
        batch.writeMappings();
        batch.writeManifest();
        const auto result = runCompatCheck(batch.options());
        QVERIFY(!result.ok);
        QVERIFY(result.error.contains(QStringLiteral("重复版本标识")));
    }
    // 5) 指定了不存在的证据台账 / 损坏的证据台账：整体拒绝，不静默丢失证据。
    {
        TestBatch batch;
        const auto index = batch.registerIndex(QStringLiteral("5"), simpleIndex(false, false, 1));
        batch.addVersion(QStringLiteral("1.20.1"), QStringLiteral("release"),
                         modernMetadata(QStringLiteral("1.20.1"), QStringLiteral("release"), 17,
                                        QStringLiteral("java-runtime-gamma"),
                                        modernLibraries(true)),
                         index);
        batch.writeJavaCatalog(defaultJavaCatalog());
        batch.writeMappings();
        batch.writeManifest();
        const auto missing = runCompatCheck(batch.options(batch.absolute(QStringLiteral("nope.json"))));
        QVERIFY(!missing.ok);
        QVERIFY(missing.error.contains(QStringLiteral("证据台账不存在")));

        putFile(batch.evidencePath, QByteArray("{broken"));
        const auto corrupt = runCompatCheck(batch.options(batch.evidencePath));
        QVERIFY(!corrupt.ok);
        QVERIFY(corrupt.error.contains(QStringLiteral("证据台账")));

        // 台账内记录架构与目标不一致：严格解析失败，指出第几条。
        QJsonArray badRecords;
        badRecords.append(verifiedRecord(QStringLiteral("vanilla"), QStringLiteral("1.20.1"),
                                         QStringLiteral("linux-amd64"), QStringLiteral("linux"),
                                         QStringLiteral("arm64"), QStringLiteral("arm64"),
                                         QStringLiteral("native"), 17,
                                         QStringLiteral("java-runtime-gamma")));
        writeLedger(batch.evidencePath, badRecords);
        const auto schema = runCompatCheck(batch.options(batch.evidencePath));
        QVERIFY(!schema.ok);
        QVERIFY(schema.error.contains(QStringLiteral("第 1 条记录")));
        QVERIFY(schema.error.contains(QStringLiteral("architecture")));
    }
    // 6) 显式 catalog-index.json 不存在/校验失败：整体拒绝。
    {
        TestBatch batch;
        const auto index = batch.registerIndex(QStringLiteral("5"), simpleIndex(false, false, 1));
        batch.addVersion(QStringLiteral("1.20.1"), QStringLiteral("release"),
                         modernMetadata(QStringLiteral("1.20.1"), QStringLiteral("release"), 17,
                                        QStringLiteral("java-runtime-gamma"),
                                        modernLibraries(true)),
                         index);
        batch.writeJavaCatalog(defaultJavaCatalog());
        batch.writeMappings();
        batch.writeManifest();
        auto options = batch.options();
        options.catalogIndexPath = batch.absolute(QStringLiteral("missing-index.json"));
        const auto result = runCompatCheck(options);
        QVERIFY(!result.ok);
        QVERIFY(result.error.contains(QStringLiteral("catalog-index.json")));
    }
}

void CompatTests::checkIsReadOnlyAndDeterministic()
{
    TestBatch batch;
    makeFullBaseline(batch);
    const auto ledgerPath = QFINDTESTDATA("../docs/evidence/31-compat-evidence.json");
    QVERIFY2(QFileInfo::exists(ledgerPath), qPrintable(ledgerPath));
    // 复制台账到临时批次内，连同输入缓存一起检查只读性。
    const auto localLedger = batch.absolute(QStringLiteral("evidence.json"));
    putFile(localLedger, readAll(ledgerPath));
    const auto before = snapshotTree(batch.root);
    const auto options = batch.options(localLedger);

    const auto first = runCompatCheck(options);
    const auto second = runCompatCheck(options);
    QVERIFY2(first.ok, qPrintable(first.error));
    QVERIFY2(second.ok, qPrintable(second.error));
    const auto firstJson = QJsonDocument(first.report).toJson(QJsonDocument::Compact);
    const auto secondJson = QJsonDocument(second.report).toJson(QJsonDocument::Compact);
    QVERIFY(firstJson == secondJson);
    QCOMPARE(first.summary, second.summary);
    QCOMPARE(snapshotTree(batch.root), before);
    QVERIFY(first.report.value(QStringLiteral("readOnly")).toBool());
    QCOMPARE(first.report.value(QStringLiteral("generatedAt")).toString(),
             QStringLiteral("2026-12-22T06:00:00Z"));
    QCOMPARE(first.report.value(QStringLiteral("manifest")).toObject()
                 .value(QStringLiteral("fetchedAt")).toString(),
             QStringLiteral("2026-12-22T05:13:54Z"));
    QCOMPARE(first.report.value(QStringLiteral("manifest")).toObject()
                 .value(QStringLiteral("fetchedAtSource")).toString(),
             QStringLiteral("catalog-snapshot.generated_at"));
    // 摘要保持简明：包含关键数字，但行数受控。
    QVERIFY(first.summary.contains(QStringLiteral("组合：6 个目标 × 13 个版本 = 78 条记录")));
    QVERIFY(first.summary.split(QLatin1Char('\n')).size() < 40);
}

void CompatTests::officialCacheSweepWhenAvailable()
{
    // 官方 936 版本缓存位于工作区 build/spec-evidence/full-catalog（忽略目录）。
    QString official;
    if (qEnvironmentVariableIsSet("LAUNCHER_COMPAT_OFFICIAL_DIR"))
        official = qEnvironmentVariable("LAUNCHER_COMPAT_OFFICIAL_DIR");
    if (official.isEmpty()) {
        const auto source = QFINDTESTDATA("../docs/evidence/31-compat-evidence.json");
        const auto worktree = QFileInfo(source).absolutePath() + QStringLiteral("/../..");
        const QStringList candidates{
            QDir::cleanPath(worktree + QStringLiteral("/../../../build/spec-evidence/full-catalog")),
            QDir::cleanPath(worktree + QStringLiteral("/../build/spec-evidence/full-catalog")),
            QDir::cleanPath(worktree + QStringLiteral("/build/spec-evidence/full-catalog"))};
        for (const auto &candidate : candidates) {
            if (QFileInfo::exists(candidate + QStringLiteral("/cache/version_manifest_v2.json"))
                && QFileInfo::exists(candidate + QStringLiteral("/aux-assets-java/url-to-local.json"))) {
                official = candidate;
                break;
            }
        }
    }
    if (official.isEmpty()
        || !QFileInfo::exists(official + QStringLiteral("/cache/version_manifest_v2.json"))
        || !QFileInfo::exists(official + QStringLiteral("/aux-assets-java/url-to-local.json"))) {
        QSKIP("官方 936 版本缓存不存在（build/spec-evidence/full-catalog）；跳过实际 5616 扫描");
    }
    const auto ledgerPath = QFINDTESTDATA("../docs/evidence/31-compat-evidence.json");
    QVERIFY2(QFileInfo::exists(ledgerPath), qPrintable(ledgerPath));

    CompatCheckOptions options;
    options.catalogCacheDirectory = official + QStringLiteral("/cache");
    options.catalogIndexPath = official + QStringLiteral("/catalog-index.json");
    options.catalogSnapshotPath = official + QStringLiteral("/catalog-snapshot.json");
    options.auxDirectory = official + QStringLiteral("/aux-assets-java");
    options.workspaceRoot = QDir::cleanPath(official + QStringLiteral("/../.."));
    options.evidencePath = ledgerPath;
    options.now = QStringLiteral("2026-12-22T06:00:00Z");

    const auto result = runCompatCheck(options);
    QVERIFY2(result.ok, qPrintable(result.error));
    const auto &report = result.report;

    // 输入与完整性：936 个官方标识、58 个唯一资源索引、5616 条唯一组合。
    const auto manifest = report.value(QStringLiteral("manifest")).toObject();
    QCOMPARE(manifest.value(QStringLiteral("versionCount")).toInt(), 936);
    QCOMPARE(manifest.value(QStringLiteral("fetchedAt")).toString(),
             QStringLiteral("2026-12-22T05:13:54Z"));
    QCOMPARE(manifest.value(QStringLiteral("liveManifestCheckedAt")).toString(),
             QStringLiteral("2026-12-22T05:15:02Z"));
    QCOMPARE(manifest.value(QStringLiteral("sha1")).toString(),
             QStringLiteral("25d4dc261aa72ffd55db2ee31a812a27f18a4540"));
    QCOMPARE(manifest.value(QStringLiteral("versions")).toArray().size(), 936);
    const auto typeCounts = manifest.value(QStringLiteral("typeCounts")).toObject();
    QCOMPARE(typeCounts.value(QStringLiteral("old_alpha")).toInt(), 35);
    QCOMPARE(typeCounts.value(QStringLiteral("old_beta")).toInt(), 26);
    QCOMPARE(typeCounts.value(QStringLiteral("release")).toInt(), 105);
    QCOMPARE(typeCounts.value(QStringLiteral("snapshot")).toInt(), 770);
    const auto specialIds = manifest.value(QStringLiteral("specialIds")).toArray();
    QCOMPARE(specialIds.size(), 12);
    QVERIFY(specialIds.contains(QStringLiteral("3D Shareware v1.34")));
    QVERIFY(specialIds.contains(QStringLiteral("1.14 Pre-Release 1")));

    const auto inputs = report.value(QStringLiteral("inputs")).toObject();
    const auto metadata = inputs.value(QStringLiteral("metadata")).toObject();
    QCOMPARE(metadata.value(QStringLiteral("total")).toInt(), 936);
    QCOMPARE(metadata.value(QStringLiteral("verified")).toInt(), 936);
    QCOMPARE(metadata.value(QStringLiteral("sha1Mismatch")).toInt(), 0);
    QCOMPARE(metadata.value(QStringLiteral("missing")).toInt(), 0);
    QCOMPARE(metadata.value(QStringLiteral("jsonInvalid")).toInt(), 0);
    QCOMPARE(metadata.value(QStringLiteral("idMismatch")).toInt(), 0);
    const auto downloadItems = inputs.value(QStringLiteral("downloadItems")).toObject();
    QCOMPARE(downloadItems.value(QStringLiteral("libraryFiles")).toInt(), 54734);
    QCOMPARE(downloadItems.value(QStringLiteral("classifierFiles")).toInt(), 9856);
    QCOMPARE(downloadItems.value(QStringLiteral("loggingConfigs")).toInt(), 822);
    QCOMPARE(downloadItems.value(QStringLiteral("invalidFiles")).toInt(), 0);
    const auto assetIndexes = inputs.value(QStringLiteral("assetIndexes")).toObject();
    QCOMPARE(assetIndexes.value(QStringLiteral("declaredReferences")).toInt(), 936);
    QCOMPARE(assetIndexes.value(QStringLiteral("uniqueDeclared")).toInt(), 58);
    QCOMPARE(assetIndexes.value(QStringLiteral("verified")).toInt(), 58);
    QCOMPARE(assetIndexes.value(QStringLiteral("failed")).toInt(), 0);
    const auto javaCatalog = inputs.value(QStringLiteral("javaCatalog")).toObject();
    QCOMPARE(javaCatalog.value(QStringLiteral("ok")).toBool(), true);
    QCOMPARE(javaCatalog.value(QStringLiteral("sha1")).toString(),
             QStringLiteral("0d928e40da1139593e5d251f289778fcb307c1c4"));
    QCOMPARE(javaCatalog.value(QStringLiteral("platformKeys")).toArray().size(), 8);
    // java-runtimes-summary.json 不含 all.json 的校验和，因此这里只记录其自身 SHA1；
    // 与 all.json 的交叉核对在 aux-snapshot.json，报告不把缺失的摘要值当通过。
    QVERIFY(javaCatalog.value(QStringLiteral("matchesSummary")).isNull());
    const auto auxInputs = inputs.value(QStringLiteral("aux")).toObject();
    QCOMPARE(auxInputs.value(QStringLiteral("javaSummarySha1")).toString(),
             sha1Hex(readAll(official + QStringLiteral("/aux-assets-java/java-runtimes-summary.json"))));
    QCOMPARE(auxInputs.value(QStringLiteral("urlToLocalSha1")).toString(),
             sha1Hex(readAll(official + QStringLiteral("/aux-assets-java/url-to-local.json"))));
    const auto evidenceInput = inputs.value(QStringLiteral("evidence")).toObject();
    QCOMPARE(evidenceInput.value(QStringLiteral("records")).toInt(), 19);

    const auto completeness = report.value(QStringLiteral("completeness")).toObject();
    QCOMPARE(completeness.value(QStringLiteral("complete")).toBool(), true);
    QCOMPARE(completeness.value(QStringLiteral("expectedCombinations")).toInt(), 5616);
    QCOMPARE(completeness.value(QStringLiteral("records")).toInt(), 5616);
    QCOMPARE(completeness.value(QStringLiteral("uniqueKeys")).toInt(), 5616);
    QVERIFY(completeness.value(QStringLiteral("missingPairs")).toArray().isEmpty());
    QVERIFY(completeness.value(QStringLiteral("duplicateKeys")).toArray().isEmpty());

    // 实际状态计数（2026-12-22 冻结缓存 + 证据台账）。
    const auto totals = report.value(QStringLiteral("totals")).toObject();
    QCOMPARE(totals.value(QStringLiteral("officialVersions")).toInt(), 936);
    QCOMPARE(totals.value(QStringLiteral("targets")).toInt(), 6);
    QCOMPARE(totals.value(QStringLiteral("combinations")).toInt(), 5616);
    const auto byStatus = totals.value(QStringLiteral("byStatus")).toObject();
    QCOMPARE(byStatus.value(QStringLiteral("verified")).toInt(), 9);
    QCOMPARE(byStatus.value(QStringLiteral("pending-verification")).toInt(), 4737);
    QCOMPARE(byStatus.value(QStringLiteral("known-limitation")).toInt(), 870);
    QCOMPARE(byStatus.value(QStringLiteral("input-missing")).toInt(), 0);

    const auto byTarget = totals.value(QStringLiteral("byTarget")).toObject();
    auto expectTarget = [&byTarget](const QString &id, int pending, int limitation, int verified,
                                    int planAvailable, int requiresJava, int officialJava) {
        const auto object = byTarget.value(id).toObject();
        QCOMPARE(object.value(QStringLiteral("total")).toInt(), 936);
        const auto statuses = object.value(QStringLiteral("byStatus")).toObject();
        QCOMPARE(statuses.value(QStringLiteral("pending-verification")).toInt(), pending);
        QCOMPARE(statuses.value(QStringLiteral("known-limitation")).toInt(), limitation);
        QCOMPARE(statuses.value(QStringLiteral("input-missing")).toInt(), 0);
        QCOMPARE(statuses.value(QStringLiteral("verified")).toInt(), verified);
        QCOMPARE(object.value(QStringLiteral("planAvailable")).toInt(), planAvailable);
        QCOMPARE(object.value(QStringLiteral("requiresUserJava")).toInt(), requiresJava);
        QCOMPARE(object.value(QStringLiteral("officialRuntimeAvailable")).toInt(), officialJava);
    };
    expectTarget(QStringLiteral("windows-amd64"), 936, 0, 0, 936, 0, 936);
    expectTarget(QStringLiteral("windows-arm64"), 936, 0, 0, 136, 0, 341);
    expectTarget(QStringLiteral("linux-amd64"), 927, 0, 9, 936, 0, 936);
    expectTarget(QStringLiteral("linux-arm64"), 66, 870, 0, 66, 66, 0);
    expectTarget(QStringLiteral("macos-amd64"), 936, 0, 0, 817, 0, 936);
    expectTarget(QStringLiteral("macos-arm64"), 936, 0, 0, 244, 0, 341);

    const auto limitationCodes = totals.value(QStringLiteral("limitationCodes")).toObject();
    QCOMPARE(limitationCodes.value(QStringLiteral("native-libraries-missing")).toInt(), 870);
    QCOMPARE(limitationCodes.value(QStringLiteral("translation-unsupported")).toInt(), 870);
    QCOMPARE(limitationCodes.value(QStringLiteral("official-runtime-missing")).toInt(), 2126);
    const auto pendingCodes = totals.value(QStringLiteral("pendingReasonCodes")).toObject();
    // 工单 33 修复后：macOS-only 原生库族不再在 Linux/Windows 上算缺项，
    // 模糊覆盖待验证从 341 降到 121（仍为待验证，不是已实测）。
    QCOMPARE(pendingCodes.value(QStringLiteral("native-coverage-ambiguous")).toInt(), 121);
    QCOMPARE(pendingCodes.value(QStringLiteral("translation-unconfirmed")).toInt(), 1490);
    QVERIFY(totals.value(QStringLiteral("inputGapCodes")).toObject().isEmpty());

    // 已实测精确组合与样例依据。
    const auto verifiedMatrix = totals.value(QStringLiteral("verifiedMatrix")).toArray();
    QCOMPARE(verifiedMatrix.size(), 9);
    QSet<QString> verifiedIds;
    for (const auto &value : verifiedMatrix) {
        const auto object = value.toObject();
        QCOMPARE(object.value(QStringLiteral("target")).toString(), QStringLiteral("linux-amd64"));
        verifiedIds.insert(object.value(QStringLiteral("version")).toString());
    }
    QCOMPARE(verifiedIds, QSet<QString>({QStringLiteral("1.20.1"), QStringLiteral("1.12.2"),
                                          QStringLiteral("1.6.4"), QStringLiteral("13w41a"),
                                          QStringLiteral("a1.2.6"), QStringLiteral("b1.7.3"),
                                          QStringLiteral("1.17.1"), QStringLiteral("1.21.11"),
                                          QStringLiteral("26.4.1")}));
    QCOMPARE(report.value(QStringLiteral("totals")).toObject()
                 .value(QStringLiteral("components")).toObject()
                 .value(QStringLiteral("verified")).toArray().size(), 9);
    QCOMPARE(report.value(QStringLiteral("totals")).toObject()
                 .value(QStringLiteral("catalogExternal")).toObject()
                 .value(QStringLiteral("verified")).toArray().size(), 1);
    QVERIFY(report.value(QStringLiteral("evidenceWarnings")).toArray().isEmpty());
    QCOMPARE(report.value(QStringLiteral("samples")).toArray().size(), 13);

    // 18 个未声明 Java 的版本走 legacy-java-fallback，且 Java 主版本为 8。
    QSet<QString> fallbackIds;
    for (const auto &value : report.value(QStringLiteral("records")).toArray()) {
        const auto record = value.toObject();
        if (record.value(QStringLiteral("target")).toString() != QStringLiteral("linux-amd64"))
            continue;
        const auto requirement = record.value(QStringLiteral("java")).toObject()
                                     .value(QStringLiteral("requirement")).toObject();
        if (requirement.value(QStringLiteral("basis")).toString()
            == QStringLiteral("legacy-java-fallback")) {
            QCOMPARE(requirement.value(QStringLiteral("major")).toInt(), 8);
            QCOMPARE(requirement.value(QStringLiteral("declared")).toBool(), false);
            fallbackIds.insert(record.value(QStringLiteral("version")).toString());
        }
    }
    QCOMPARE(fallbackIds.size(), 18);
    QVERIFY(fallbackIds.contains(QStringLiteral("1.6.4")));
    QVERIFY(fallbackIds.contains(QStringLiteral("13w38c")));
    QVERIFY(!fallbackIds.contains(QStringLiteral("1.20.1")));

    // 关键组合的实际分类：
    // - 1.20.1 Linux ARM64：7 个已核实兼容库补齐，需本机 ARM64 Java，待验证。
    {
        const auto record = recordFor(report, QStringLiteral("1.20.1"), QStringLiteral("linux-arm64"));
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(record.value(QStringLiteral("runtimeMode")).toString(), QStringLiteral("compatible-native"));
        QCOMPARE(record.value(QStringLiteral("requiresUserJava")).toBool(), true);
        QCOMPARE(record.value(QStringLiteral("libraries")).toObject()
                     .value(QStringLiteral("compatibleNative")).toArray().size(), 7);
        QVERIFY(hasCode(record.value(QStringLiteral("limitations")).toArray(),
                        QStringLiteral("official-runtime-missing")));
    }
    // - 1.17 Windows ARM64：Java 16 无官方 ARM64 运行时，原生库缺 ARM64 版本，转译待确认。
    {
        const auto record = recordFor(report, QStringLiteral("1.17"), QStringLiteral("windows-arm64"));
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(record.value(QStringLiteral("planAvailable")).toBool(), false);
        QVERIFY(hasCode(record.value(QStringLiteral("pendingReasons")).toArray(),
                        QStringLiteral("translation-unconfirmed")));
        QVERIFY(hasCode(record.value(QStringLiteral("limitations")).toArray(),
                        QStringLiteral("official-runtime-missing")));
    }
    // - 1.17 macOS ARM64：官方 Java 17？不，声明为 Java 16 alpha；同样缺官方 ARM64 16。
    {
        const auto record = recordFor(report, QStringLiteral("1.17"), QStringLiteral("macos-arm64"));
        QCOMPARE(record.value(QStringLiteral("officialRuntimeAvailable")).toBool(), false);
        QVERIFY(hasCode(record.value(QStringLiteral("pendingReasons")).toArray(),
                        QStringLiteral("translation-unconfirmed")));
    }
    // - 26.4.1 Windows AMD64：lwjgl-vulkan 只在 macOS 声明 natives；工单 33 修复后
    // 不再算作 Windows 缺项：方案可用、原生；无实机证据所以仍是待验证而非已知限制。
    {
        const auto record = recordFor(report, QStringLiteral("26.4.1"), QStringLiteral("windows-amd64"));
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(record.value(QStringLiteral("runtimeMode")).toString(), QStringLiteral("native"));
        QCOMPARE(record.value(QStringLiteral("planAvailable")).toBool(), true);
        QVERIFY(!hasCode(record.value(QStringLiteral("pendingReasons")).toArray(),
                         QStringLiteral("native-coverage-ambiguous")));
        QVERIFY(record.value(QStringLiteral("libraries")).toObject()
                    .value(QStringLiteral("missingFamilies")).toArray().isEmpty());
        QVERIFY(!record.value(QStringLiteral("libraries")).toObject()
                     .value(QStringLiteral("coverageAmbiguous")).toBool());
        QCOMPARE(record.value(QStringLiteral("java")).toObject()
                     .value(QStringLiteral("requirement")).toObject()
                     .value(QStringLiteral("major")).toInt(), 25);
        QCOMPARE(record.value(QStringLiteral("java")).toObject()
                     .value(QStringLiteral("officialRuntime")).toObject()
                     .value(QStringLiteral("version")).toString(),
                 QStringLiteral("25.0.5.1-1"));
    }
    // - 1.21.4 macOS AMD64：natives-macos-patch 无法识别架构后缀 → 待验证。
    {
        const auto record = recordFor(report, QStringLiteral("1.21.4"), QStringLiteral("macos-amd64"));
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("pending-verification"));
        QCOMPARE(record.value(QStringLiteral("libraries")).toObject()
                     .value(QStringLiteral("missingClassification")).toObject()
                     .value(QStringLiteral("unknownArchClassifier")).toArray().at(0).toString(),
                 QStringLiteral("org.lwjgl:lwjgl-freetype:3.3.3"));
    }
    // - 26.4.1 Linux ARM64：明确缺项 + 无系统级 x64 转译 + 无官方 Java → 已知限制。
    {
        const auto record = recordFor(report, QStringLiteral("26.4.1"), QStringLiteral("linux-arm64"));
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("known-limitation"));
        QCOMPARE(record.value(QStringLiteral("planAvailable")).toBool(), false);
        QVERIFY(hasCode(record.value(QStringLiteral("limitations")).toArray(),
                        QStringLiteral("native-libraries-missing")));
        QVERIFY(hasCode(record.value(QStringLiteral("limitations")).toArray(),
                        QStringLiteral("translation-unsupported")));
    }
    // - 旧版快照/远古版：特殊标识与资源布局在真实缓存中正确识别。
    {
        const auto record = recordFor(report, QStringLiteral("1.6.4"), QStringLiteral("linux-amd64"));
        QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("verified"));
        QCOMPARE(record.value(QStringLiteral("java")).toObject()
                     .value(QStringLiteral("requirement")).toObject()
                     .value(QStringLiteral("basis")).toString(),
                 QStringLiteral("legacy-java-fallback"));
        QCOMPARE(record.value(QStringLiteral("assetIndex")).toObject()
                     .value(QStringLiteral("layout")).toString(), QStringLiteral("virtual"));
        const auto alpha = recordFor(report, QStringLiteral("a1.2.6"), QStringLiteral("linux-amd64"));
        QCOMPARE(alpha.value(QStringLiteral("assetIndex")).toObject()
                     .value(QStringLiteral("layout")).toString(), QStringLiteral("map_to_resources"));
        QCOMPARE(alpha.value(QStringLiteral("arguments")).toObject()
                     .value(QStringLiteral("pre16Assets")).toBool(), true);
        QCOMPARE(alpha.value(QStringLiteral("status")).toString(), QStringLiteral("verified"));
    }
    // 摘要包含精确总数与已实测组合。
    QVERIFY(result.summary.contains(QStringLiteral("官方清单：936 个版本")));
    QVERIFY(result.summary.contains(QStringLiteral("5616 条记录")));
    QVERIFY(result.summary.contains(QStringLiteral("待验证 4737")));
    QVERIFY(result.summary.contains(QStringLiteral("已知兼容限制 870")));
    QVERIFY(result.summary.contains(QStringLiteral("已实测 9")));
    QVERIFY(result.summary.contains(QStringLiteral("证据台账：19 条记录，精确匹配 19 条，未匹配 0 条")));
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("local-launcher-test"));
    CompatTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_compat.moc"
