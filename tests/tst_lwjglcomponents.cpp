#include "lwjglcomponents.h"

#include "gameruntime.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <functional>

using namespace components;

namespace {

QString hostPlatform()
{
    return mcmeta::platformName();
}

QString hostArchitecture()
{
    return mcmeta::nativeArchitecture();
}

QString sha1Hex(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

QByteArray jarBytes(const QString &relativePath, const QString &salt = QStringLiteral("v1"))
{
    return QByteArray("JAR:") + relativePath.toUtf8() + ':' + salt.toUtf8() + '!';
}

QStringList modernFamilies()
{
    return {QStringLiteral("lwjgl"), QStringLiteral("lwjgl-glfw"),
            QStringLiteral("lwjgl-jemalloc"), QStringLiteral("lwjgl-openal"),
            QStringLiteral("lwjgl-opengl"), QStringLiteral("lwjgl-stb"),
            QStringLiteral("lwjgl-tinyfd")};
}

QStringList allNativeClassifiers()
{
    return {QStringLiteral("natives-linux"), QStringLiteral("natives-linux-arm64"),
            QStringLiteral("natives-windows"), QStringLiteral("natives-windows-arm64"),
            QStringLiteral("natives-macos"), QStringLiteral("natives-macos-arm64")};
}

// 当前平台 + 宿主架构会被 gameruntime 选中的现代 natives 分类器。
QString hostClassifier()
{
    const QString platform = hostPlatform();
    const bool arm64 = hostArchitecture() == QStringLiteral("arm64");
    if (platform == QStringLiteral("windows"))
        return arm64 ? QStringLiteral("natives-windows-arm64") : QStringLiteral("natives-windows");
    if (platform == QStringLiteral("osx"))
        return arm64 ? QStringLiteral("natives-macos-arm64") : QStringLiteral("natives-macos");
    return arm64 ? QStringLiteral("natives-linux-arm64") : QStringLiteral("natives-linux");
}

QString classifierPlatform(const QString &classifier)
{
    if (classifier.contains(QStringLiteral("linux"))) return QStringLiteral("linux");
    if (classifier.contains(QStringLiteral("windows"))) return QStringLiteral("windows");
    return QStringLiteral("osx");
}

// 旧式 LWJGL 2（原生库来自 downloads.classifiers + natives 映射）使用的平台分类器。
QString oldHostClassifier()
{
    const QString platform = hostPlatform();
    if (platform == QStringLiteral("windows")) return QStringLiteral("natives-windows");
    if (platform == QStringLiteral("osx")) return QStringLiteral("natives-osx");
    return QStringLiteral("natives-linux");
}

void writeFile(const QString &absolutePath, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(absolutePath).absolutePath());
    QFile file(absolutePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        qFatal("无法写入测试文件 %s", qPrintable(absolutePath));
    if (file.write(bytes) != bytes.size()) qFatal("无法写入测试文件");
    file.close();
}

class Fixture
{
public:
    Fixture()
    {
        if (!m_temp.isValid()) qFatal("无法创建临时目录");
        QDir().mkpath(gameRoot() + QStringLiteral("/versions"));
        QDir().mkpath(gameRoot() + QStringLiteral("/libraries"));
    }

    QString gameRoot() const { return m_temp.path() + QStringLiteral("/game"); }
    QString libraryPath(const QString &relative) const
    {
        return gameRoot() + QStringLiteral("/libraries/") + relative;
    }
    QString versionJsonPath(const QString &id) const
    {
        return gameRoot() + QStringLiteral("/versions/") + id + '/' + id + QStringLiteral(".json");
    }

    QJsonObject writeProfile(const QString &id, const QJsonObject &profile)
    {
        writeFile(versionJsonPath(id), QJsonDocument(profile).toJson(QJsonDocument::Compact));
        return profile;
    }

    QJsonObject readProfile(const QString &id) const
    {
        QFile file(versionJsonPath(id));
        if (!file.open(QIODevice::ReadOnly)) return {};
        return QJsonDocument::fromJson(file.readAll()).object();
    }

    QByteArray readBytes(const QString &absolutePath) const
    {
        QFile file(absolutePath);
        if (!file.open(QIODevice::ReadOnly)) return {};
        return file.readAll();
    }

    QString makeLibrary(const QString &relative, const QByteArray &bytes)
    {
        writeFile(libraryPath(relative), bytes);
        return sha1Hex(bytes);
    }

    QByteArray makeJar(const QString &relative, const QString &salt = QStringLiteral("v1"))
    {
        const QByteArray bytes = jarBytes(relative, salt);
        makeLibrary(relative, bytes);
        return bytes;
    }

private:
    QTemporaryDir m_temp;
};

QJsonObject jarDownload(const QString &relative, const QString &sha1, qint64 size)
{
    return QJsonObject{{QStringLiteral("path"), relative},
                       {QStringLiteral("sha1"), sha1},
                       {QStringLiteral("size"), size},
                       {QStringLiteral("url"), QStringLiteral("https://libraries.minecraft.net/") + relative}};
}

struct Lwjgl3Spec {
    QStringList families = modernFamilies();
    QStringList baseOnlyFamilies;
    QStringList nativeClassifiers = allNativeClassifiers();
    bool natives = true;
    bool hostNativeFile = true;
    bool baseFiles = true;
    QString salt = QStringLiteral("v1");
};

// 生成一组 LWJGL 3 依赖条目；只为当前平台架构写原生库文件，其他平台变体只写条目
// （与真实本机一致：其他平台的 JAR 不会下载到本机）。
QJsonArray lwjgl3Libraries(Fixture &fixture, const QString &version, const Lwjgl3Spec &spec = {})
{
    QJsonArray libraries;
    auto addBase = [&](const QString &artifact) {
        const QString relative = QStringLiteral("org/lwjgl/") + artifact + '/' + version + '/'
                                 + artifact + '-' + version + QStringLiteral(".jar");
        const QByteArray bytes = jarBytes(relative, spec.salt);
        if (spec.baseFiles) fixture.makeLibrary(relative, bytes);
        QJsonObject entry;
        entry.insert(QStringLiteral("name"), QStringLiteral("org.lwjgl:") + artifact + ':' + version);
        entry.insert(QStringLiteral("downloads"),
                     QJsonObject{{QStringLiteral("artifact"),
                                  jarDownload(relative, sha1Hex(bytes), bytes.size())}});
        libraries.append(entry);
    };
    for (const auto &artifact : spec.families) {
        addBase(artifact);
        if (!spec.natives) continue;
        for (const auto &classifier : spec.nativeClassifiers) {
            const QString relative = QStringLiteral("org/lwjgl/") + artifact + '/' + version + '/'
                                     + artifact + '-' + version + '-' + classifier + QStringLiteral(".jar");
            const QByteArray bytes = jarBytes(relative, spec.salt);
            if (classifier == hostClassifier() && spec.hostNativeFile)
                fixture.makeLibrary(relative, bytes);
            QJsonObject entry;
            entry.insert(QStringLiteral("name"),
                         QStringLiteral("org.lwjgl:") + artifact + ':' + version + ':' + classifier);
            entry.insert(QStringLiteral("downloads"),
                         QJsonObject{{QStringLiteral("artifact"),
                                      jarDownload(relative, sha1Hex(bytes), bytes.size())}});
            QJsonObject os;
            os.insert(QStringLiteral("name"), classifierPlatform(classifier));
            QJsonObject rule;
            rule.insert(QStringLiteral("action"), QStringLiteral("allow"));
            rule.insert(QStringLiteral("os"), os);
            entry.insert(QStringLiteral("rules"), QJsonArray{rule});
            libraries.append(entry);
        }
    }
    for (const auto &artifact : spec.baseOnlyFamilies) addBase(artifact);
    return libraries;
}

QJsonObject installModern(Fixture &fixture, const QString &id, const QString &lwjglVersion,
                          const Lwjgl3Spec &spec = {})
{
    QJsonArray libraries;
    libraries.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("com.example:before:1.0")}});
    const auto lwjgl = lwjgl3Libraries(fixture, lwjglVersion, spec);
    for (const auto &entry : lwjgl) libraries.append(entry);
    libraries.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("com.example:after:1.0")}});
    QJsonObject profile;
    profile.insert(QStringLiteral("id"), id);
    profile.insert(QStringLiteral("libraries"), libraries);
    return fixture.writeProfile(id, profile);
}

// 旧式 LWJGL 2：loaderStyle=false 使用 downloads.artifact/classifiers（原版 1.6/1.12 形态）；
// loaderStyle=true 只带 Maven 坐标与 url（Legacy Fabric 兼容条目形态），路径由库代码推导。
QJsonArray oldLwjglLibraries(Fixture &fixture, const QString &version, bool loaderStyle,
                            const QString &salt = QStringLiteral("v1"))
{
    QJsonArray libraries;
    for (const auto &artifact : {QStringLiteral("lwjgl"), QStringLiteral("lwjgl_util")}) {
        const QString relative = QStringLiteral("org/lwjgl/lwjgl/") + artifact + '/' + version + '/'
                                 + artifact + '-' + version + QStringLiteral(".jar");
        const QByteArray bytes = jarBytes(relative, salt);
        QJsonObject entry;
        entry.insert(QStringLiteral("name"),
                     QStringLiteral("org.lwjgl.lwjgl:") + artifact + ':' + version);
        if (loaderStyle) {
            entry.insert(QStringLiteral("url"), QStringLiteral("https://maven.legacyfabric.net/"));
        } else {
            entry.insert(QStringLiteral("downloads"),
                         QJsonObject{{QStringLiteral("artifact"),
                                      jarDownload(relative, sha1Hex(bytes), bytes.size())}});
        }
        fixture.makeLibrary(relative, bytes);
        libraries.append(entry);
    }
    const QJsonObject natives{{QStringLiteral("linux"), QStringLiteral("natives-linux")},
                              {QStringLiteral("osx"), QStringLiteral("natives-osx")},
                              {QStringLiteral("windows"), QStringLiteral("natives-windows")}};
    QJsonObject platformEntry;
    platformEntry.insert(QStringLiteral("name"),
                         QStringLiteral("org.lwjgl.lwjgl:lwjgl-platform:") + version);
    platformEntry.insert(QStringLiteral("natives"), natives);
    platformEntry.insert(QStringLiteral("extract"),
                         QJsonObject{{QStringLiteral("exclude"), QJsonArray{QStringLiteral("META-INF/")}}});
    if (loaderStyle) {
        platformEntry.insert(QStringLiteral("url"), QStringLiteral("https://maven.legacyfabric.net/"));
        const QString relative = QStringLiteral("org/lwjgl/lwjgl/lwjgl-platform/") + version
                                 + QStringLiteral("/lwjgl-platform-") + version + '-' + oldHostClassifier()
                                 + QStringLiteral(".jar");
        fixture.makeJar(relative, salt);
    } else {
        QJsonObject classifiers;
        for (const auto &classifier : {QStringLiteral("natives-linux"), QStringLiteral("natives-osx"),
                                       QStringLiteral("natives-windows")}) {
            const QString relative = QStringLiteral("org/lwjgl/lwjgl/lwjgl-platform/") + version
                                     + QStringLiteral("/lwjgl-platform-") + version + '-' + classifier
                                     + QStringLiteral(".jar");
            const QByteArray bytes = jarBytes(relative, salt);
            if (classifier == oldHostClassifier()) fixture.makeLibrary(relative, bytes);
            classifiers.insert(classifier, jarDownload(relative, sha1Hex(bytes), bytes.size()));
        }
        platformEntry.insert(QStringLiteral("downloads"),
                             QJsonObject{{QStringLiteral("classifiers"), classifiers}});
    }
    libraries.append(platformEntry);
    return libraries;
}

QJsonObject installOld(Fixture &fixture, const QString &id, const QString &lwjglVersion,
                       bool loaderStyle = false, const QString &salt = QStringLiteral("v1"))
{
    QJsonArray libraries;
    libraries.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("com.example:alpha:1.0")}});
    const auto lwjgl = oldLwjglLibraries(fixture, lwjglVersion, loaderStyle, salt);
    for (const auto &entry : lwjgl) libraries.append(entry);
    libraries.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("com.example:omega:1.0")}});
    QJsonObject profile;
    profile.insert(QStringLiteral("id"), id);
    profile.insert(QStringLiteral("libraries"), libraries);
    return fixture.writeProfile(id, profile);
}

QJsonObject installLegacyFabric(Fixture &fixture, const QString &id, const QString &inheritsFrom,
                                const QString &lwjglVersion, const QString &salt)
{
    QJsonArray libraries;
    libraries.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("net.fabricmc:fabric-loader:0.20.1")}});
    const auto lwjgl = oldLwjglLibraries(fixture, lwjglVersion, true, salt);
    for (const auto &entry : lwjgl) libraries.append(entry);
    QJsonObject profile;
    profile.insert(QStringLiteral("id"), id);
    profile.insert(QStringLiteral("inheritsFrom"), inheritsFrom);
    profile.insert(QStringLiteral("libraries"), libraries);
    return fixture.writeProfile(id, profile);
}

QJsonObject layerProfile(const QString &id, const QString &inheritsFrom, const QJsonArray &libraries)
{
    QJsonObject profile;
    profile.insert(QStringLiteral("id"), id);
    profile.insert(QStringLiteral("inheritsFrom"), inheritsFrom);
    profile.insert(QStringLiteral("libraries"), libraries);
    return profile;
}

QJsonObject modifyLibrary(const QJsonObject &profile, const QString &libraryName,
                          const std::function<void(QJsonObject *)> &mutate)
{
    QJsonArray libraries = profile.value(QStringLiteral("libraries")).toArray();
    for (int index = 0; index < libraries.size(); ++index) {
        QJsonObject library = libraries.at(index).toObject();
        if (library.value(QStringLiteral("name")).toString() != libraryName) continue;
        mutate(&library);
        libraries.replace(index, library);
    }
    QJsonObject result = profile;
    result.insert(QStringLiteral("libraries"), libraries);
    return result;
}

QJsonObject withArtifactField(const QJsonObject &profile, const QString &libraryName,
                              const QString &key, const QJsonValue &value)
{
    return modifyLibrary(profile, libraryName, [&](QJsonObject *library) {
        QJsonObject downloads = library->value(QStringLiteral("downloads")).toObject();
        QJsonObject artifact = downloads.value(QStringLiteral("artifact")).toObject();
        artifact.insert(key, value);
        downloads.insert(QStringLiteral("artifact"), artifact);
        library->insert(QStringLiteral("downloads"), downloads);
    });
}

QJsonObject withRenamedLwjglVersion(const QJsonObject &profile, const QString &from, const QString &to)
{
    QJsonArray libraries = profile.value(QStringLiteral("libraries")).toArray();
    for (int index = 0; index < libraries.size(); ++index) {
        QJsonObject library = libraries.at(index).toObject();
        QString name = library.value(QStringLiteral("name")).toString();
        if (name.contains(':' + from) && (name.startsWith(QStringLiteral("org.lwjgl:"))
                                          || name.startsWith(QStringLiteral("org.lwjgl.lwjgl:")))) {
            name.replace(':' + from, ':' + to);
            library.insert(QStringLiteral("name"), name);
        }
        libraries.replace(index, library);
    }
    QJsonObject result = profile;
    result.insert(QStringLiteral("libraries"), libraries);
    return result;
}

QStringList libraryNames(const QJsonArray &libraries)
{
    QStringList names;
    for (const auto &value : libraries) names.append(value.toObject().value(QStringLiteral("name")).toString());
    return names;
}

QStringList lwjglNames(const QJsonArray &libraries)
{
    QStringList names;
    for (const auto &name : libraryNames(libraries)) {
        const auto parts = name.split(':');
        if (parts.size() >= 3
            && (parts.at(0) == QStringLiteral("org.lwjgl")
                || parts.at(0) == QStringLiteral("org.lwjgl.lwjgl")))
            names.append(name);
    }
    return names;
}

QStringList lwjglVersionsIn(const QJsonArray &libraries)
{
    QStringList versions;
    for (const auto &name : lwjglNames(libraries)) versions.append(name.split(':').at(2));
    versions.removeDuplicates();
    return versions;
}

QByteArray serialized(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

} // namespace

class TestLwjglComponents : public QObject
{
    Q_OBJECT

private slots:
    void versionReading();
    void modernChoices();
    void applyModernAndRestore();
    void applyPreservesOrder();
    void rejectsIncompatibleGeneration();
    void rejectsMissingComponent();
    void rejectsMissingNativeRole();
    void rejectsOtherArchitectureNatives();
    void rejectsMissingFile();
    void rejectsWrongSize();
    void rejectsWrongSha1();
    void rejectsInvalidSha1AndAcceptsUppercase();
    void loaderProfileAndInstanceLayer();
    void missingAndInvalidInheritedVersion();
    void noLwjglComponent();
    void invalidGameRootAndNullVersion();
    void cacheRefreshesOnChanges();
    void multipleProviders();
    void lwjgl2PatchUpgrade();
    void lwjgl2LoaderStyleAndDerivedNative();
    void legacyFabricLayering();
};

void TestLwjglComponents::versionReading()
{
    QVERIFY(lwjglVersion(QJsonObject{}).isEmpty());

    QJsonObject version;
    version.insert(QStringLiteral("libraries"), QJsonArray{
        QJsonObject{{QStringLiteral("name"), QStringLiteral("com.example:gson:2.10")}},
        QJsonObject{{QStringLiteral("name"), QStringLiteral("org.lwjgl:lwjgl:3.3.1")}},
        QJsonObject{{QStringLiteral("name"), QStringLiteral("org.lwjgl:lwjgl-glfw:3.3.1")}},
        QJsonObject{{QStringLiteral("name"), QStringLiteral("org.lwjgl:lwjgl-glfw:3.3.1:natives-linux")}},
        QJsonObject{{QStringLiteral("name"), QStringLiteral("com.example:org.lwjgl:9.9.9")}},
        QJsonValue(QStringLiteral("not-an-object"))});
    QCOMPARE(lwjglVersion(version), QStringLiteral("3.3.1"));

    // 没有核心族时取出现最多的版本；并列取先出现的。
    QJsonObject noCore;
    noCore.insert(QStringLiteral("libraries"), QJsonArray{
        QJsonObject{{QStringLiteral("name"), QStringLiteral("org.lwjgl:lwjgl-glfw:3.3.3")}},
        QJsonObject{{QStringLiteral("name"), QStringLiteral("org.lwjgl:lwjgl-stb:3.3.2")}},
        QJsonObject{{QStringLiteral("name"), QStringLiteral("org.lwjgl:lwjgl-stb:3.3.2:natives-linux")}}});
    QCOMPARE(lwjglVersion(noCore), QStringLiteral("3.3.2"));

    QJsonObject tie;
    tie.insert(QStringLiteral("libraries"), QJsonArray{
        QJsonObject{{QStringLiteral("name"), QStringLiteral("org.lwjgl:lwjgl-glfw:3.3.3")}},
        QJsonObject{{QStringLiteral("name"), QStringLiteral("org.lwjgl:lwjgl-stb:3.3.2")}}});
    QCOMPARE(lwjglVersion(tie), QStringLiteral("3.3.3"));

    // LWJGL 2 核心族。
    QJsonObject old;
    old.insert(QStringLiteral("libraries"), QJsonArray{
        QJsonObject{{QStringLiteral("name"), QStringLiteral("org.lwjgl.lwjgl:lwjgl_util:2.9.4-nightly-20150209")}},
        QJsonObject{{QStringLiteral("name"), QStringLiteral("org.lwjgl.lwjgl:lwjgl:2.9.4-nightly-20150209")}}});
    QCOMPARE(lwjglVersion(old), QStringLiteral("2.9.4-nightly-20150209"));

    // 相似但不同的 group 不算 LWJGL。
    QJsonObject fake;
    fake.insert(QStringLiteral("libraries"), QJsonArray{
        QJsonObject{{QStringLiteral("name"), QStringLiteral("org.lwjgl3:lwjgl:9.9.9")}},
        QJsonObject{{QStringLiteral("name"), QStringLiteral("org.lwjglx:lwjgl:8.8.8")}},
        QJsonObject{{QStringLiteral("name"), QStringLiteral("org.lwjgl:onlytwo")}}});
    QVERIFY(lwjglVersion(fake).isEmpty());
}

void TestLwjglComponents::modernChoices()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.20.1"), QStringLiteral("3.3.1"));
    installModern(fixture, QStringLiteral("1.20.4"), QStringLiteral("3.3.2"));
    Lwjgl3Spec withFreetype;
    withFreetype.baseOnlyFamilies = {QStringLiteral("lwjgl-freetype")};
    installModern(fixture, QStringLiteral("1.21.1"), QStringLiteral("3.3.3"), withFreetype);
    installModern(fixture, QStringLiteral("1.21.4"), QStringLiteral("3.3.3"), withFreetype);
    installModern(fixture, QStringLiteral("1.18.2"), QStringLiteral("3.2.1"));
    installModern(fixture, QStringLiteral("26.1"), QStringLiteral("3.4.3-mojang"));
    installModern(fixture, QStringLiteral("26.2"), QStringLiteral("3.4.4-mojang"));
    installModern(fixture, QStringLiteral("26.3"), QStringLiteral("3.4.4"));
    installOld(fixture, QStringLiteral("1.12.2"), QStringLiteral("2.9.4-nightly-20150209"));
    const QString root = fixture.gameRoot();

    // 1.20.1：3.3.2 来自 1.20.4，3.3.3 来自 1.21.x（带额外 lwjgl-freetype 族也接受）；
    // 3.2.1、3.4.x、2.9.x 不同代；当前 3.3.1 不出现。
    QStringList expected{"3.3.2", "3.3.3"};
    QCOMPARE(lwjglChoices(root, fixture.readProfile(QStringLiteral("1.20.1"))), expected);

    // 当前已是 3.3.2 时仍可换回 3.3.1 或换成 3.3.3。
    expected = QStringList{"3.3.1", "3.3.3"};
    QCOMPARE(lwjglChoices(root, fixture.readProfile(QStringLiteral("1.20.4"))), expected);

    // 1.21.1 带 lwjgl-freetype（8 个族）：3.3.1/3.3.2 缺该族不能换；3.3.3 是当前版本，
    // 同版本换不产生变更，所以没有候选。
    QVERIFY(lwjglChoices(root, fixture.readProfile(QStringLiteral("1.21.1"))).isEmpty());

    // 26.x：只接受同为 -mojang 构建的 3.4.4-mojang；无后缀的 3.4.4 与 3.4.3 都不同代。
    expected = QStringList{"3.4.4-mojang"};
    QCOMPARE(lwjglChoices(root, fixture.readProfile(QStringLiteral("26.1"))), expected);
    QVERIFY(lwjglChoices(root, fixture.readProfile(QStringLiteral("26.3"))).isEmpty());

    // 没有其他 3.2.x 安装版本。
    QVERIFY(lwjglChoices(root, fixture.readProfile(QStringLiteral("1.18.2"))).isEmpty());
}

void TestLwjglComponents::applyModernAndRestore()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.20.1"), QStringLiteral("3.3.1"));
    installModern(fixture, QStringLiteral("1.20.4"), QStringLiteral("3.3.2"));
    Lwjgl3Spec withFreetype;
    withFreetype.baseOnlyFamilies = {QStringLiteral("lwjgl-freetype")};
    installModern(fixture, QStringLiteral("1.21.1"), QStringLiteral("3.3.3"), withFreetype);
    const QString root = fixture.gameRoot();

    QJsonObject target = fixture.readProfile(QStringLiteral("1.20.1"));
    target.insert(QStringLiteral("mainClass"), QStringLiteral("net.minecraft.client.main.Main"));
    target.insert(QStringLiteral("javaVersion"), QJsonObject{{QStringLiteral("majorVersion"), 17}});
    target.insert(QStringLiteral("arguments"),
                  QJsonObject{{QStringLiteral("game"), QJsonArray{QStringLiteral("--demo")}}});
    target.insert(QStringLiteral("releaseTime"), QStringLiteral("2023-06-12T13:25:51+00:00"));
    const QJsonObject snapshot = target;
    const QJsonArray originalLibraries = target.value(QStringLiteral("libraries")).toArray();

    // 共享版本文件与共享 JAR 的当前状态。
    const QByteArray shared20Before = serialized(fixture.readProfile(QStringLiteral("1.20.1")));
    const QByteArray shared21Before = serialized(fixture.readProfile(QStringLiteral("1.21.1")));
    const QString oldJar = QStringLiteral("org/lwjgl/lwjgl-stb/3.3.1/lwjgl-stb-3.3.1.jar");
    const QString newJar = QStringLiteral("org/lwjgl/lwjgl-stb/3.3.3/lwjgl-stb-3.3.3.jar");
    const QByteArray oldJarBefore = fixture.readBytes(fixture.libraryPath(oldJar));
    const QByteArray newJarBefore = fixture.readBytes(fixture.libraryPath(newJar));
    const QDateTime oldJarTime = QFileInfo(fixture.libraryPath(oldJar)).lastModified();
    const QDateTime newJarTime = QFileInfo(fixture.libraryPath(newJar)).lastModified();
    QVERIFY(!oldJarBefore.isEmpty());
    QVERIFY(!newJarBefore.isEmpty());

    QString error = QStringLiteral("sentinel");
    QVERIFY2(applyLwjgl(&target, root, QStringLiteral("3.3.3"), &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(lwjglVersion(target), QStringLiteral("3.3.3"));
    QJsonArray libraries = target.value(QStringLiteral("libraries")).toArray();
    QCOMPARE(lwjglVersionsIn(libraries), QStringList{QStringLiteral("3.3.3")});
    QCOMPARE(lwjglNames(libraries).size(), 49);  // 7 个族 × (1 基础 JAR + 6 个平台变体)
    // 候选多出的 lwjgl-freetype 不加入，原组件集合保持 7 个族。
    for (const auto &name : lwjglNames(libraries))
        QVERIFY2(!name.contains(QStringLiteral("lwjgl-freetype")), qPrintable(name));
    QCOMPARE(libraryNames(libraries).first(), QStringLiteral("com.example:before:1.0"));
    QCOMPARE(libraryNames(libraries).last(), QStringLiteral("com.example:after:1.0"));
    QCOMPARE(libraries.size(), 51);

    // 其余字段与 LWJGL 之外的依赖对象原样保留。
    QCOMPARE(target.value(QStringLiteral("mainClass")).toString(),
             QStringLiteral("net.minecraft.client.main.Main"));
    QCOMPARE(target.value(QStringLiteral("javaVersion")).toObject().value(QStringLiteral("majorVersion")).toInt(), 17);
    QCOMPARE(target.value(QStringLiteral("releaseTime")).toString(),
             QStringLiteral("2023-06-12T13:25:51+00:00"));
    QCOMPARE(serialized(target.value(QStringLiteral("arguments")).toObject()),
             serialized(snapshot.value(QStringLiteral("arguments")).toObject()));
    QCOMPARE(libraries.at(0).toObject().value(QStringLiteral("name")).toString(),
             QStringLiteral("com.example:before:1.0"));
    QCOMPARE(libraries.at(libraries.size() - 1).toObject().value(QStringLiteral("name")).toString(),
             QStringLiteral("com.example:after:1.0"));

    // 只动内存对象：共享版本描述、候选版本描述与所有共享 JAR 都没被改写。
    QCOMPARE(serialized(fixture.readProfile(QStringLiteral("1.20.1"))), shared20Before);
    QCOMPARE(serialized(fixture.readProfile(QStringLiteral("1.21.1"))), shared21Before);
    QCOMPARE(fixture.readBytes(fixture.libraryPath(oldJar)), oldJarBefore);
    QCOMPARE(fixture.readBytes(fixture.libraryPath(newJar)), newJarBefore);
    QCOMPARE(QFileInfo(fixture.libraryPath(oldJar)).lastModified(), oldJarTime);
    QCOMPARE(QFileInfo(fixture.libraryPath(newJar)).lastModified(), newJarTime);

    // 其他实例（1.20.4）的候选列表不受影响。
    QStringList expected{"3.3.1", "3.3.3"};
    QCOMPARE(lwjglChoices(root, fixture.readProfile(QStringLiteral("1.20.4"))), expected);

    // 切换后：当前 3.3.3 不再出现，原生 3.3.1 与 3.3.2 可选（原生版本可用于切回）。
    expected = QStringList{"3.3.1", "3.3.2"};
    QCOMPARE(lwjglChoices(root, target), expected);
    QVERIFY2(applyLwjgl(&target, root, QStringLiteral("3.3.2"), &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(lwjglVersion(target), QStringLiteral("3.3.2"));
    expected = QStringList{"3.3.1", "3.3.3"};
    QCOMPARE(lwjglChoices(root, target), expected);

    // requested 为空：恢复原生默认 3.3.1，内容与修改前完全一致。
    QVERIFY2(applyLwjgl(&target, root, QString(), &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(lwjglVersion(target), QStringLiteral("3.3.1"));
    QCOMPARE(serialized(target), serialized(snapshot));
    QCOMPARE(target.value(QStringLiteral("libraries")).toArray(), originalLibraries);

    // 已是原生默认时再次恢复是无副作用的成功。
    QVERIFY(applyLwjgl(&target, root, QString(), &error));
    QVERIFY(error.isEmpty());
    QCOMPARE(serialized(target), serialized(snapshot));
}

void TestLwjglComponents::applyPreservesOrder()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.21.1"), QStringLiteral("3.3.3"));
    const QString root = fixture.gameRoot();

    // 目标把非 LWJGL 条目穿插在 LWJGL 条目之间，并混入形似 LWJGL 的其他 group。
    const QJsonArray lwjgl = lwjgl3Libraries(fixture, QStringLiteral("3.3.1"));
    QJsonArray libraries;
    libraries.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("com.example:alpha:1.0")}});
    libraries.append(lwjgl.at(0));
    libraries.append(lwjgl.at(1));
    libraries.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("com.example:beta:1.0")}});
    for (int index = 2; index < lwjgl.size(); ++index) libraries.append(lwjgl.at(index));
    libraries.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("com.example:gamma:1.0")}});
    libraries.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("org.lwjglx:not-lwjgl:1.0")}});
    libraries.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("org.lwjgl3:not-lwjgl:1.0")}});
    libraries.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("com.example:delta:1.0")}});
    QJsonObject profile;
    profile.insert(QStringLiteral("id"), QStringLiteral("1.20.1-order"));
    profile.insert(QStringLiteral("libraries"), libraries);
    fixture.writeProfile(QStringLiteral("1.20.1-order"), profile);

    QJsonObject target = fixture.readProfile(QStringLiteral("1.20.1-order"));
    QString error;
    QVERIFY2(applyLwjgl(&target, root, QStringLiteral("3.3.3"), &error), qPrintable(error));
    const QJsonArray updated = target.value(QStringLiteral("libraries")).toArray();
    const QStringList names = libraryNames(updated);
    const QStringList expectedNames{QStringLiteral("com.example:alpha:1.0"),
                                    QStringLiteral("com.example:beta:1.0"),
                                    QStringLiteral("com.example:gamma:1.0"),
                                    QStringLiteral("org.lwjglx:not-lwjgl:1.0"),
                                    QStringLiteral("org.lwjgl3:not-lwjgl:1.0"),
                                    QStringLiteral("com.example:delta:1.0")};
    QStringList actualNonLwjgl;
    for (const auto &name : names) {
        const auto parts = name.split(':');
        const bool lwjglEntry = parts.size() >= 3
            && (parts.at(0) == QStringLiteral("org.lwjgl")
                || parts.at(0) == QStringLiteral("org.lwjgl.lwjgl"));
        if (!lwjglEntry) actualNonLwjgl.append(name);
    }
    QCOMPARE(actualNonLwjgl, expectedNames);
    QCOMPARE(lwjglNames(updated).size(), 49);
    QCOMPARE(lwjglVersionsIn(updated), QStringList{QStringLiteral("3.3.3")});
    // 新子集整体落在原第一个 LWJGL 条目的位置（alpha 之后），其余条目紧随其后。
    QCOMPARE(names.at(0), QStringLiteral("com.example:alpha:1.0"));
    QCOMPARE(names.mid(1, 49), lwjglNames(updated));
    QCOMPARE(names.at(50), QStringLiteral("com.example:beta:1.0"));
    QCOMPARE(names.at(51), QStringLiteral("com.example:gamma:1.0"));
    QCOMPARE(names.at(52), QStringLiteral("org.lwjglx:not-lwjgl:1.0"));
    QCOMPARE(names.at(53), QStringLiteral("org.lwjgl3:not-lwjgl:1.0"));
    QCOMPARE(names.at(54), QStringLiteral("com.example:delta:1.0"));
    QCOMPARE(names.size(), 55);
    QCOMPARE(lwjglNames(updated).first(), QStringLiteral("org.lwjgl:lwjgl:3.3.3"));
    // 形似 LWJGL 的其他 group 条目对象保持不变。
    QCOMPARE(updated.at(52).toObject(), libraries.at(libraries.size() - 3).toObject());
    QCOMPARE(updated.at(53).toObject(), libraries.at(libraries.size() - 2).toObject());
}

void TestLwjglComponents::rejectsIncompatibleGeneration()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.20.1"), QStringLiteral("3.3.1"));
    installModern(fixture, QStringLiteral("1.18.2"), QStringLiteral("3.2.1"));
    installModern(fixture, QStringLiteral("26.1"), QStringLiteral("3.4.3-mojang"));
    installOld(fixture, QStringLiteral("1.12.2"), QStringLiteral("2.9.4-nightly-20150209"));
    const QString root = fixture.gameRoot();
    QJsonObject target = fixture.readProfile(QStringLiteral("1.20.1"));
    const QByteArray snapshot = serialized(target);

    QVERIFY(lwjglChoices(root, target).isEmpty());

    const QStringList incompatible{QStringLiteral("3.2.1"), QStringLiteral("3.4.3-mojang"),
                                   QStringLiteral("2.9.4-nightly-20150209"), QStringLiteral("latest")};
    for (const auto &requested : incompatible) {
        QString error;
        QVERIFY2(!applyLwjgl(&target, root, requested, &error), qPrintable(requested));
        QVERIFY2(!error.isEmpty(), qPrintable(requested));
        QVERIFY2(error.contains(QStringLiteral("不同代")), qPrintable(error));
        QCOMPARE(serialized(target), snapshot);
    }

    // 与当前/原生相同的版本号本身是已验证的兼容版本：直接请求是无改动成功；
    // lwjglChoices 不把它列为候选（上面已确认），界面不会出现无意义的“换成”项。
    QString error;
    QVERIFY2(applyLwjgl(&target, root, QStringLiteral("3.3.1"), &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(serialized(target), snapshot);
    QVERIFY(!applyLwjgl(&target, root, QStringLiteral("3.3.9"), &error));
    QVERIFY2(error.contains(QStringLiteral("没有安装")), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);

    // 空指针与空 error 指针都不应崩溃，且不修改对象。
    QVERIFY(!applyLwjgl(nullptr, root, QStringLiteral("3.3.3"), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!applyLwjgl(nullptr, root, QString(), nullptr));
    QVERIFY(!applyLwjgl(&target, root, QStringLiteral("3.2.1"), nullptr));
    QCOMPARE(serialized(target), snapshot);
}

void TestLwjglComponents::rejectsMissingComponent()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.20.1"), QStringLiteral("3.3.1"));
    Lwjgl3Spec partial;
    partial.families.removeAll(QStringLiteral("lwjgl-stb"));
    installModern(fixture, QStringLiteral("1.21.1"), QStringLiteral("3.3.3"), partial);
    const QString root = fixture.gameRoot();
    QJsonObject target = fixture.readProfile(QStringLiteral("1.20.1"));
    const QByteArray snapshot = serialized(target);

    QVERIFY(lwjglChoices(root, target).isEmpty());
    QString error;
    QVERIFY(!applyLwjgl(&target, root, QStringLiteral("3.3.3"), &error));
    QVERIFY2(error.contains(QStringLiteral("缺少原版本的组件")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("org.lwjgl:lwjgl-stb")), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);
}

void TestLwjglComponents::rejectsMissingNativeRole()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.20.1"), QStringLiteral("3.3.1"));
    Lwjgl3Spec baseOnly;
    baseOnly.natives = false;
    installModern(fixture, QStringLiteral("1.20.4"), QStringLiteral("3.3.2"), baseOnly);
    const QString root = fixture.gameRoot();
    QJsonObject target = fixture.readProfile(QStringLiteral("1.20.1"));
    const QByteArray snapshot = serialized(target);

    QVERIFY(lwjglChoices(root, target).isEmpty());
    QString error;
    QVERIFY(!applyLwjgl(&target, root, QStringLiteral("3.3.2"), &error));
    QVERIFY2(error.contains(QStringLiteral("没有覆盖原组件在当前平台的文件")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("原生库")), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);
}

void TestLwjglComponents::rejectsOtherArchitectureNatives()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.20.1"), QStringLiteral("3.3.1"));
    // 候选只提供“另一种架构”的 Linux/Windows 原生库：当前架构选不到，必须拒绝。
    Lwjgl3Spec otherArchitecture;
    if (hostArchitecture() == QStringLiteral("x86_64")) {
        otherArchitecture.nativeClassifiers = {QStringLiteral("natives-linux-arm64"),
                                               QStringLiteral("natives-windows-arm64")};
    } else {
        otherArchitecture.nativeClassifiers = {QStringLiteral("natives-linux"),
                                               QStringLiteral("natives-windows")};
    }
    installModern(fixture, QStringLiteral("1.21.1"), QStringLiteral("3.3.3"), otherArchitecture);
    const QString root = fixture.gameRoot();
    QJsonObject target = fixture.readProfile(QStringLiteral("1.20.1"));
    const QByteArray snapshot = serialized(target);

    QVERIFY(lwjglChoices(root, target).isEmpty());
    QString error;
    QVERIFY(!applyLwjgl(&target, root, QStringLiteral("3.3.3"), &error));
    QVERIFY2(error.contains(QStringLiteral("缺少当前平台")), qPrintable(error));
    QVERIFY2(error.contains(hostPlatform() + '/' + hostArchitecture()), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("原生库")), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);
}

void TestLwjglComponents::rejectsMissingFile()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.20.1"), QStringLiteral("3.3.1"));
    installModern(fixture, QStringLiteral("1.21.1"), QStringLiteral("3.3.3"));
    const QString root = fixture.gameRoot();
    QJsonObject target = fixture.readProfile(QStringLiteral("1.20.1"));
    const QByteArray snapshot = serialized(target);
    const QString relative = QStringLiteral("org/lwjgl/lwjgl-stb/3.3.3/lwjgl-stb-3.3.3.jar");
    QVERIFY(QFile::remove(fixture.libraryPath(relative)));

    QVERIFY(lwjglChoices(root, target).isEmpty());
    QString error;
    QVERIFY(!applyLwjgl(&target, root, QStringLiteral("3.3.3"), &error));
    QVERIFY2(error.contains(QStringLiteral("本地文件不可用")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("本机缺少 libraries/")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("lwjgl-stb-3.3.3.jar")), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);

    // 文件补齐后候选恢复可用（扫描缓存不会把缺失状态固化）。
    fixture.makeJar(relative, QStringLiteral("v1"));
    QStringList expected{"3.3.3"};
    QCOMPARE(lwjglChoices(root, target), expected);
    QVERIFY2(applyLwjgl(&target, root, QStringLiteral("3.3.3"), &error), qPrintable(error));
    QCOMPARE(lwjglVersion(target), QStringLiteral("3.3.3"));
}

void TestLwjglComponents::rejectsWrongSize()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.20.1"), QStringLiteral("3.3.1"));
    installModern(fixture, QStringLiteral("1.21.1"), QStringLiteral("3.3.3"));
    const QString root = fixture.gameRoot();
    QJsonObject target = fixture.readProfile(QStringLiteral("1.20.1"));
    const QByteArray snapshot = serialized(target);
    const QString relative = QStringLiteral("org/lwjgl/lwjgl-stb/3.3.3/lwjgl-stb-3.3.3.jar");
    QByteArray bytes = fixture.readBytes(fixture.libraryPath(relative));
    QVERIFY(!bytes.isEmpty());
    bytes.append("corrupted");
    fixture.makeLibrary(relative, bytes);

    QVERIFY(lwjglChoices(root, target).isEmpty());
    QString error;
    QVERIFY(!applyLwjgl(&target, root, QStringLiteral("3.3.3"), &error));
    QVERIFY2(error.contains(QStringLiteral("大小不符")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("lwjgl-stb-3.3.3.jar")), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);
}

void TestLwjglComponents::rejectsWrongSha1()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.20.1"), QStringLiteral("3.3.1"));
    installModern(fixture, QStringLiteral("1.21.1"), QStringLiteral("3.3.3"));
    const QString root = fixture.gameRoot();
    QJsonObject target = fixture.readProfile(QStringLiteral("1.20.1"));
    const QByteArray snapshot = serialized(target);
    const QString relative = QStringLiteral("org/lwjgl/lwjgl-stb/3.3.1/lwjgl-stb-3.3.1.jar");
    // 候选自带的 3.3.3 JAR 被同大小篡改：未命中摘要缓存的第一轮就必须拒绝。
    const QString candidateJar = QStringLiteral("org/lwjgl/lwjgl-stb/3.3.3/lwjgl-stb-3.3.3.jar");
    QByteArray bytes = fixture.readBytes(fixture.libraryPath(candidateJar));
    QVERIFY(!bytes.isEmpty());
    bytes[0] = 'X';
    fixture.makeLibrary(candidateJar, bytes);

    QVERIFY(lwjglChoices(root, target).isEmpty());
    QString error;
    QVERIFY(!applyLwjgl(&target, root, QStringLiteral("3.3.3"), &error));
    QVERIFY2(error.contains(QStringLiteral("SHA-1 摘要不符")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("lwjgl-stb-3.3.3.jar")), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);
    QVERIFY(!fixture.readBytes(fixture.libraryPath(relative)).isEmpty());
}

void TestLwjglComponents::rejectsInvalidSha1AndAcceptsUppercase()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.20.1"), QStringLiteral("3.3.1"));
    installModern(fixture, QStringLiteral("1.20.4"), QStringLiteral("3.3.2"));
    installModern(fixture, QStringLiteral("1.21.1"), QStringLiteral("3.3.3"));
    const QString root = fixture.gameRoot();
    QJsonObject target = fixture.readProfile(QStringLiteral("1.20.1"));
    const QByteArray snapshot = serialized(target);
    const QString libraryName = QStringLiteral("org.lwjgl:lwjgl:3.3.3");
    const QJsonObject original = fixture.readProfile(QStringLiteral("1.21.1"));

    // 声明了无法核对的摘要：视为不可用。
    fixture.writeProfile(QStringLiteral("1.21.1"),
                         withArtifactField(original, libraryName, QStringLiteral("sha1"),
                                           QStringLiteral("not-a-sha1")));
    QStringList expected{"3.3.2"};
    QCOMPARE(lwjglChoices(root, target), expected);
    QString error;
    QVERIFY(!applyLwjgl(&target, root, QStringLiteral("3.3.3"), &error));
    QVERIFY2(error.contains(QStringLiteral("摘要声明无效")), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);

    // 大写十六进制摘要仍按同一摘要核对。
    QString declared;
    for (const auto &value : original.value(QStringLiteral("libraries")).toArray()) {
        const QJsonObject library = value.toObject();
        if (library.value(QStringLiteral("name")).toString() != libraryName) continue;
        declared = library.value(QStringLiteral("downloads")).toObject()
                       .value(QStringLiteral("artifact")).toObject()
                       .value(QStringLiteral("sha1")).toString();
    }
    const QString upper = declared.toUpper();
    QVERIFY(declared.size() == 40);
    QVERIFY(upper != upper.toLower());
    fixture.writeProfile(QStringLiteral("1.21.1"),
                         withArtifactField(original, libraryName, QStringLiteral("sha1"), upper));
    expected = QStringList{"3.3.2", "3.3.3"};
    QCOMPARE(lwjglChoices(root, target), expected);
    QVERIFY2(applyLwjgl(&target, root, QStringLiteral("3.3.3"), &error), qPrintable(error));
    QCOMPARE(lwjglVersion(target), QStringLiteral("3.3.3"));
}

void TestLwjglComponents::loaderProfileAndInstanceLayer()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.20.1"), QStringLiteral("3.3.1"));
    installModern(fixture, QStringLiteral("1.21.1"), QStringLiteral("3.3.3"));
    QJsonObject loader;
    loader.insert(QStringLiteral("id"), QStringLiteral("fabric-loader-0.20.1-1.20.1"));
    loader.insert(QStringLiteral("inheritsFrom"), QStringLiteral("1.20.1"));
    loader.insert(QStringLiteral("libraries"),
                  QJsonArray{QJsonObject{{QStringLiteral("name"),
                                          QStringLiteral("net.fabricmc:fabric-loader:0.20.1")}}});
    fixture.writeProfile(QStringLiteral("fabric-loader-0.20.1-1.20.1"), loader);
    const QString root = fixture.gameRoot();

    // 传入共享 Fabric profile 解析后的版本描述：原生默认应回到 1.20.1 的 3.3.1。
    mcmeta::LayeredVersion layered;
    QString resolveError;
    QVERIFY2(mcmeta::resolveVersion(root + QStringLiteral("/versions/fabric-loader-0.20.1-1.20.1"),
                                    &layered, &resolveError),
             qPrintable(resolveError));
    QJsonObject resolved = layered.data;
    const QByteArray snapshot = serialized(resolved);
    QCOMPARE(lwjglVersion(resolved), QStringLiteral("3.3.1"));
    const QByteArray sharedBefore = serialized(fixture.readProfile(QStringLiteral("1.20.1")));
    const QByteArray candidateBefore = serialized(fixture.readProfile(QStringLiteral("1.21.1")));

    QStringList expected{"3.3.3"};
    QCOMPARE(lwjglChoices(root, resolved), expected);
    QString error;
    QVERIFY2(applyLwjgl(&resolved, root, QStringLiteral("3.3.3"), &error), qPrintable(error));
    QCOMPARE(lwjglVersion(resolved), QStringLiteral("3.3.3"));
    QJsonArray libraries = resolved.value(QStringLiteral("libraries")).toArray();
    // 非 LWJGL 条目（加载器层在前、原版前后条目）原样保留顺序。
    QStringList nonLwjgl;
    for (const auto &name : libraryNames(libraries)) {
        if (!name.startsWith(QStringLiteral("org.lwjgl:"))) nonLwjgl.append(name);
    }
    const QStringList expectedNonLwjgl{QStringLiteral("net.fabricmc:fabric-loader:0.20.1"),
                                        QStringLiteral("com.example:before:1.0"),
                                        QStringLiteral("com.example:after:1.0")};
    QCOMPARE(nonLwjgl, expectedNonLwjgl);
    QCOMPARE(lwjglNames(libraries).size(), 49);
    expected = QStringList{"3.3.1"};
    QCOMPARE(lwjglChoices(root, resolved), expected);
    QVERIFY2(applyLwjgl(&resolved, root, QString(), &error), qPrintable(error));
    QCOMPARE(lwjglVersion(resolved), QStringLiteral("3.3.1"));
    QCOMPARE(serialized(resolved), snapshot);
    QCOMPARE(serialized(fixture.readProfile(QStringLiteral("1.20.1"))), sharedBefore);
    QCOMPARE(serialized(fixture.readProfile(QStringLiteral("1.21.1"))), candidateBefore);

    // 实例层：inheritsFrom 指向共享 Fabric profile；自身只有覆盖条目。
    QJsonObject layer = layerProfile(QStringLiteral("instance-layer"),
                                     QStringLiteral("fabric-loader-0.20.1-1.20.1"),
                                     QJsonArray{QJsonObject{{QStringLiteral("name"),
                                                             QStringLiteral("com.example:extra:1.0")}}});
    QVERIFY(lwjglVersion(layer).isEmpty());
    expected = QStringList{"3.3.3"};
    QCOMPARE(lwjglChoices(root, layer), expected);
    QVERIFY2(applyLwjgl(&layer, root, QStringLiteral("3.3.3"), &error), qPrintable(error));
    QCOMPARE(lwjglVersion(layer), QStringLiteral("3.3.3"));
    libraries = layer.value(QStringLiteral("libraries")).toArray();
    QCOMPARE(libraries.size(), 50);
    QCOMPARE(libraries.at(0).toObject().value(QStringLiteral("name")).toString(),
             QStringLiteral("com.example:extra:1.0"));
    QCOMPARE(lwjglNames(libraries).size(), 49);
    expected = QStringList{"3.3.1"};
    QCOMPARE(lwjglChoices(root, layer), expected);
    QVERIFY2(applyLwjgl(&layer, root, QStringLiteral("3.3.1"), &error), qPrintable(error));
    QCOMPARE(lwjglVersion(layer), QStringLiteral("3.3.1"));
    QVERIFY2(applyLwjgl(&layer, root, QString(), &error), qPrintable(error));
    QCOMPARE(lwjglVersion(layer), QStringLiteral("3.3.1"));
    QCOMPARE(layer.value(QStringLiteral("libraries")).toArray().size(), 50);

    // 尚未覆盖的实例层：恢复默认不应把原生条目塞进层里；切换时才写入覆盖子集。
    QJsonObject fresh = layerProfile(QStringLiteral("instance-fresh"), QStringLiteral("1.20.1"),
                                     QJsonArray{QJsonObject{{QStringLiteral("name"),
                                                             QStringLiteral("com.example:extra:1.0")}}});
    expected = QStringList{"3.3.3"};
    QCOMPARE(lwjglChoices(root, fresh), expected);
    QVERIFY2(applyLwjgl(&fresh, root, QString(), &error), qPrintable(error));
    QCOMPARE(fresh.value(QStringLiteral("libraries")).toArray().size(), 1);
    QVERIFY(lwjglVersion(fresh).isEmpty());
    QVERIFY2(applyLwjgl(&fresh, root, QStringLiteral("3.3.3"), &error), qPrintable(error));
    QCOMPARE(lwjglVersion(fresh), QStringLiteral("3.3.3"));
    QCOMPARE(fresh.value(QStringLiteral("libraries")).toArray().size(), 50);
    QVERIFY2(applyLwjgl(&fresh, root, QString(), &error), qPrintable(error));
    QCOMPARE(lwjglVersion(fresh), QStringLiteral("3.3.1"));
    QCOMPARE(fresh.value(QStringLiteral("libraries")).toArray().size(), 50);
    expected = QStringList{"3.3.3"};
    QCOMPARE(lwjglChoices(root, fresh), expected);
}

void TestLwjglComponents::missingAndInvalidInheritedVersion()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.20.1"), QStringLiteral("3.3.1"));
    installModern(fixture, QStringLiteral("1.21.1"), QStringLiteral("3.3.3"));
    const QString root = fixture.gameRoot();
    fixture.writeProfile(QStringLiteral("broken-layer"),
                         layerProfile(QStringLiteral("broken-layer"), QStringLiteral("9.9.9"),
                                      QJsonArray{}));

    QJsonObject target = fixture.readProfile(QStringLiteral("broken-layer"));
    const QByteArray snapshot = serialized(target);
    QVERIFY(lwjglChoices(root, target).isEmpty());
    QString error;
    QVERIFY(!applyLwjgl(&target, root, QString(), &error));
    QVERIFY2(error.contains(QStringLiteral("找不到继承的原版版本 9.9.9")), qPrintable(error));
    error.clear();
    QVERIFY(!applyLwjgl(&target, root, QStringLiteral("3.3.3"), &error));
    QVERIFY2(error.contains(QStringLiteral("找不到继承的原版版本 9.9.9")), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);

    // 继承标识越界：不读取版本目录之外的文件。
    QJsonObject escape = layerProfile(QStringLiteral("escape-layer"), QStringLiteral("../escape"),
                                      QJsonArray{});
    const QByteArray escapeSnapshot = serialized(escape);
    QVERIFY(lwjglChoices(root, escape).isEmpty());
    QVERIFY(!applyLwjgl(&escape, root, QStringLiteral("3.3.3"), &error));
    QVERIFY2(error.contains(QStringLiteral("继承版本标识无效")), qPrintable(error));
    error.clear();
    QVERIFY(!applyLwjgl(&escape, root, QString(), &error));
    QVERIFY2(error.contains(QStringLiteral("继承版本标识无效")), qPrintable(error));
    QCOMPARE(serialized(escape), escapeSnapshot);

    // 内存里带 LWJGL 覆盖条目的实例层，继承版本缺失时同样拒绝且不改动。
    QJsonObject memoryLayer = layerProfile(QStringLiteral("memory-layer"), QStringLiteral("9.9.9"),
                                           lwjgl3Libraries(fixture, QStringLiteral("3.3.3")));
    const QByteArray memorySnapshot = serialized(memoryLayer);
    QVERIFY(lwjglChoices(root, memoryLayer).isEmpty());
    QVERIFY(!applyLwjgl(&memoryLayer, root, QString(), &error));
    QVERIFY(error.contains(QStringLiteral("找不到继承的原版版本 9.9.9")));
    QCOMPARE(serialized(memoryLayer), memorySnapshot);
}

void TestLwjglComponents::noLwjglComponent()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.20.1"), QStringLiteral("3.3.1"));
    installModern(fixture, QStringLiteral("1.21.1"), QStringLiteral("3.3.3"));
    QJsonObject custom;
    custom.insert(QStringLiteral("id"), QStringLiteral("custom"));
    custom.insert(QStringLiteral("libraries"),
                  QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("com.example:alpha:1.0")}}});
    fixture.writeProfile(QStringLiteral("custom"), custom);
    const QString root = fixture.gameRoot();
    QJsonObject target = fixture.readProfile(QStringLiteral("custom"));
    const QByteArray snapshot = serialized(target);

    QVERIFY(lwjglVersion(target).isEmpty());
    QVERIFY(lwjglChoices(root, target).isEmpty());
    QString error;
    QVERIFY(!applyLwjgl(&target, root, QStringLiteral("3.3.3"), &error));
    QVERIFY2(error.contains(QStringLiteral("没有可替换的 LWJGL 组件")), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);
    QVERIFY2(applyLwjgl(&target, root, QString(), &error), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);

    // 完全空的版本描述：恢复默认成功且不凭空写入 libraries。
    QJsonObject empty;
    QVERIFY(lwjglVersion(empty).isEmpty());
    QVERIFY(lwjglChoices(root, empty).isEmpty());
    QVERIFY(!applyLwjgl(&empty, root, QStringLiteral("3.3.3"), &error));
    QVERIFY(error.contains(QStringLiteral("没有可替换的 LWJGL 组件")));
    QVERIFY2(applyLwjgl(&empty, root, QString(), &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QVERIFY(empty.isEmpty());
}

void TestLwjglComponents::invalidGameRootAndNullVersion()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.20.1"), QStringLiteral("3.3.1"));
    installModern(fixture, QStringLiteral("1.21.1"), QStringLiteral("3.3.3"));
    QJsonObject target = fixture.readProfile(QStringLiteral("1.20.1"));
    const QByteArray snapshot = serialized(target);
    const QString missingRoot = fixture.gameRoot() + QStringLiteral("/does-not-exist");

    QVERIFY(lwjglChoices(missingRoot, target).isEmpty());
    QVERIFY(lwjglChoices(QString(), target).isEmpty());
    QString error;
    QVERIFY(!applyLwjgl(&target, missingRoot, QStringLiteral("3.3.3"), &error));
    QVERIFY2(error.contains(QStringLiteral("没有安装")), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);
    error.clear();
    QVERIFY(!applyLwjgl(&target, QString(), QStringLiteral("3.3.3"), &error));
    QVERIFY2(error.contains(QStringLiteral("没有安装")), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);
    // 没有磁盘上的原始版本时，当前子集即原生默认：恢复为空是无改动成功。
    QVERIFY2(applyLwjgl(&target, missingRoot, QString(), &error), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);
    QVERIFY2(applyLwjgl(&target, QString(), QString(), &error), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);

    QVERIFY(!applyLwjgl(nullptr, fixture.gameRoot(), QStringLiteral("3.3.3"), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!applyLwjgl(nullptr, fixture.gameRoot(), QString(), nullptr));
}

void TestLwjglComponents::cacheRefreshesOnChanges()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.20.1"), QStringLiteral("3.3.1"));
    installModern(fixture, QStringLiteral("1.21.1"), QStringLiteral("3.3.3"));
    const QString root = fixture.gameRoot();
    QJsonObject target = fixture.readProfile(QStringLiteral("1.20.1"));
    QStringList expected{"3.3.3"};
    QCOMPARE(lwjglChoices(root, target), expected);
    QCOMPARE(lwjglChoices(root, target), expected);  // 命中缓存结果一致

    // 新增已安装版本：无需重启或手动清缓存即可发现 3.3.2。
    installModern(fixture, QStringLiteral("1.20.4"), QStringLiteral("3.3.2"));
    expected = QStringList{"3.3.2", "3.3.3"};
    QCOMPARE(lwjglChoices(root, target), expected);

    // 改写已安装版本描述的 LWJGL 版本：3.3.2 变成 3.2.2 后不再兼容。
    fixture.writeProfile(QStringLiteral("1.20.4"),
                         withRenamedLwjglVersion(fixture.readProfile(QStringLiteral("1.20.4")),
                                                 QStringLiteral("3.3.2"), QStringLiteral("3.2.2")));
    expected = QStringList{"3.3.3"};
    QCOMPARE(lwjglChoices(root, target), expected);

    // 删除提供 3.3.3 的版本目录后候选消失；重装后恢复。
    QVERIFY(QDir(root + QStringLiteral("/versions/1.21.1")).removeRecursively());
    QVERIFY(lwjglChoices(root, target).isEmpty());
    installModern(fixture, QStringLiteral("1.21.1"), QStringLiteral("3.3.3"));
    expected = QStringList{"3.3.3"};
    QCOMPARE(lwjglChoices(root, target), expected);

    // 共享 JAR 被改写（大小变化）后候选必须重新核对摘要；恢复后重新可用。
    const QString relative = QStringLiteral("org/lwjgl/lwjgl-stb/3.3.3/lwjgl-stb-3.3.3.jar");
    const QByteArray good = jarBytes(relative, QStringLiteral("v1"));
    fixture.makeLibrary(relative, good + QByteArray("corruption"));
    QVERIFY(lwjglChoices(root, target).isEmpty());
    fixture.makeLibrary(relative, good);
    expected = QStringList{"3.3.3"};
    QCOMPARE(lwjglChoices(root, target), expected);
    QString error;
    QVERIFY2(applyLwjgl(&target, root, QStringLiteral("3.3.3"), &error), qPrintable(error));
    QCOMPARE(lwjglVersion(target), QStringLiteral("3.3.3"));
}

void TestLwjglComponents::multipleProviders()
{
    Fixture fixture;
    installModern(fixture, QStringLiteral("1.20.1"), QStringLiteral("3.3.1"));
    // 1.21.1 提供 3.3.3 + 额外 lwjgl-freetype 族，但它的 lwjgl-stb 基础 JAR 指向不存在的路径。
    Lwjgl3Spec withFreetype;
    withFreetype.baseOnlyFamilies = {QStringLiteral("lwjgl-freetype")};
    installModern(fixture, QStringLiteral("1.21.1"), QStringLiteral("3.3.3"), withFreetype);
    fixture.writeProfile(QStringLiteral("1.21.1"),
                         withArtifactField(fixture.readProfile(QStringLiteral("1.21.1")),
                                           QStringLiteral("org.lwjgl:lwjgl-stb:3.3.3"),
                                           QStringLiteral("path"),
                                           QStringLiteral("custom/lwjgl-stb-3.3.3.jar")));
    const QString root = fixture.gameRoot();
    QJsonObject target = fixture.readProfile(QStringLiteral("1.20.1"));
    const QByteArray snapshot = serialized(target);

    QVERIFY(lwjglChoices(root, target).isEmpty());
    QString error;
    QVERIFY(!applyLwjgl(&target, root, QStringLiteral("3.3.3"), &error));
    QVERIFY2(error.contains(QStringLiteral("本地文件不可用")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("custom/lwjgl-stb-3.3.3.jar")), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);

    // 另一个安装的 1.21.2 只提供与原集合完全一致的 7 个族且文件齐全：优先采用它。
    installModern(fixture, QStringLiteral("1.21.2"), QStringLiteral("3.3.3"));
    QStringList expected{"3.3.3"};
    QCOMPARE(lwjglChoices(root, target), expected);
    QVERIFY2(applyLwjgl(&target, root, QStringLiteral("3.3.3"), &error), qPrintable(error));
    QCOMPARE(lwjglVersion(target), QStringLiteral("3.3.3"));
    QString stbPath;
    for (const auto &value : target.value(QStringLiteral("libraries")).toArray()) {
        const QJsonObject library = value.toObject();
        if (library.value(QStringLiteral("name")).toString() == QStringLiteral("org.lwjgl:lwjgl-stb:3.3.3")) {
            stbPath = library.value(QStringLiteral("downloads")).toObject()
                          .value(QStringLiteral("artifact")).toObject()
                          .value(QStringLiteral("path")).toString();
        }
    }
    QCOMPARE(stbPath, QStringLiteral("org/lwjgl/lwjgl-stb/3.3.3/lwjgl-stb-3.3.3.jar"));
    QCOMPARE(lwjglNames(target.value(QStringLiteral("libraries")).toArray()).size(), 49);

    // 删除完好的提供者后，只剩坏提供者：候选消失，请求被拒绝。
    QVERIFY(QDir(root + QStringLiteral("/versions/1.21.2")).removeRecursively());
    QJsonObject fresh = fixture.readProfile(QStringLiteral("1.20.1"));
    QVERIFY(lwjglChoices(root, fresh).isEmpty());
    QVERIFY(!applyLwjgl(&fresh, root, QStringLiteral("3.3.3"), &error));
    QVERIFY2(error.contains(QStringLiteral("本地文件不可用")), qPrintable(error));
}

void TestLwjglComponents::lwjgl2PatchUpgrade()
{
    if (hostArchitecture() != QStringLiteral("x86_64"))
        QSKIP("LWJGL 2 原生库只有 x86/x86_64；非 x86_64 宿主走转译，不在本模块校验范围");
    Fixture fixture;
    installOld(fixture, QStringLiteral("1.6.4"), QStringLiteral("2.9.0"));
    installOld(fixture, QStringLiteral("1.6.4-new"), QStringLiteral("2.9.1"));
    const QString root = fixture.gameRoot();
    QJsonObject target = fixture.readProfile(QStringLiteral("1.6.4"));
    const QByteArray snapshot = serialized(target);
    QCOMPARE(lwjglVersion(target), QStringLiteral("2.9.0"));

    QStringList expected{"2.9.1"};
    QCOMPARE(lwjglChoices(root, target), expected);
    QString error;
    QVERIFY2(applyLwjgl(&target, root, QStringLiteral("2.9.1"), &error), qPrintable(error));
    QCOMPARE(lwjglVersion(target), QStringLiteral("2.9.1"));
    const QJsonArray libraries = target.value(QStringLiteral("libraries")).toArray();
    QCOMPARE(lwjglNames(libraries).size(), 3);
    QCOMPARE(lwjglVersionsIn(libraries), QStringList{QStringLiteral("2.9.1")});
    QCOMPARE(libraryNames(libraries).first(), QStringLiteral("com.example:alpha:1.0"));
    QCOMPARE(libraryNames(libraries).last(), QStringLiteral("com.example:omega:1.0"));
    QCOMPARE(libraries.size(), 5);
    expected = QStringList{"2.9.0"};
    QCOMPARE(lwjglChoices(root, target), expected);
    QVERIFY2(applyLwjgl(&target, root, QString(), &error), qPrintable(error));
    QCOMPARE(lwjglVersion(target), QStringLiteral("2.9.0"));
    QCOMPARE(serialized(target), snapshot);

    // LWJGL 2.9.4-nightly 与 Legacy Fabric 重建版 2.9.4+legacyfabric.18 是不同构建，不互换。
    installOld(fixture, QStringLiteral("1.12.2"), QStringLiteral("2.9.4-nightly-20150209"));
    installLegacyFabric(fixture, QStringLiteral("fabric-loader-0.20.1-1.12.2"),
                        QStringLiteral("1.12.2"), QStringLiteral("2.9.4+legacyfabric.18"),
                        QStringLiteral("lf"));
    installOld(fixture, QStringLiteral("1.8.9"), QStringLiteral("2.9.4-nightly-20150209"));
    QJsonObject oldTarget = fixture.readProfile(QStringLiteral("1.12.2"));
    const QByteArray oldSnapshot = serialized(oldTarget);
    QVERIFY(lwjglChoices(root, oldTarget).isEmpty());
    QVERIFY(!applyLwjgl(&oldTarget, root, QStringLiteral("2.9.4+legacyfabric.18"), &error));
    QVERIFY2(error.contains(QStringLiteral("不同代")), qPrintable(error));
    QCOMPARE(serialized(oldTarget), oldSnapshot);
}

void TestLwjglComponents::lwjgl2LoaderStyleAndDerivedNative()
{
    if (hostArchitecture() != QStringLiteral("x86_64"))
        QSKIP("LWJGL 2 原生库只有 x86/x86_64；非 x86_64 宿主走转译，不在本模块校验范围");
    Fixture fixture;
    installOld(fixture, QStringLiteral("1.12.2-x"), QStringLiteral("2.9.3"), true, QStringLiteral("s1"));
    installOld(fixture, QStringLiteral("1.12.2-y"), QStringLiteral("2.9.4"), true, QStringLiteral("s2"));
    const QString root = fixture.gameRoot();
    QJsonObject target = fixture.readProfile(QStringLiteral("1.12.2-x"));
    const QByteArray snapshot = serialized(target);
    QCOMPARE(lwjglVersion(target), QStringLiteral("2.9.3"));

    // 原生库只以 Maven 坐标 + natives 映射声明：文件路径由旧式推导规则得出，必须逐一核对。
    const QString nativeRelative = QStringLiteral("org/lwjgl/lwjgl/lwjgl-platform/2.9.4/lwjgl-platform-2.9.4-")
                                   + oldHostClassifier() + QStringLiteral(".jar");
    QVERIFY(QFile::remove(fixture.libraryPath(nativeRelative)));
    QVERIFY(lwjglChoices(root, target).isEmpty());
    QString error;
    QVERIFY(!applyLwjgl(&target, root, QStringLiteral("2.9.4"), &error));
    QVERIFY2(error.contains(QStringLiteral("本地文件不可用")), qPrintable(error));
    QVERIFY2(error.contains(nativeRelative), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);

    fixture.makeJar(nativeRelative, QStringLiteral("s2"));
    QStringList expected{"2.9.4"};
    QCOMPARE(lwjglChoices(root, target), expected);
    QVERIFY2(applyLwjgl(&target, root, QStringLiteral("2.9.4"), &error), qPrintable(error));
    QCOMPARE(lwjglVersion(target), QStringLiteral("2.9.4"));
    QCOMPARE(lwjglNames(target.value(QStringLiteral("libraries")).toArray()).size(), 3);
    QCOMPARE(target.value(QStringLiteral("libraries")).toArray().size(), 5);
    expected = QStringList{"2.9.3"};
    QCOMPARE(lwjglChoices(root, target), expected);
    QVERIFY2(applyLwjgl(&target, root, QString(), &error), qPrintable(error));
    QCOMPARE(serialized(target), snapshot);
}

void TestLwjglComponents::legacyFabricLayering()
{
    if (hostArchitecture() != QStringLiteral("x86_64"))
        QSKIP("LWJGL 2 原生库只有 x86/x86_64；非 x86_64 宿主走转译，不在本模块校验范围");
    Fixture fixture;
    installOld(fixture, QStringLiteral("1.12.2"), QStringLiteral("2.9.4-nightly-20150209"));
    installLegacyFabric(fixture, QStringLiteral("fabric-loader-0.20.1-1.12.2"),
                        QStringLiteral("1.12.2"), QStringLiteral("2.9.4+legacyfabric.18"),
                        QStringLiteral("lf"));
    const QString root = fixture.gameRoot();

    // 解析后的 Legacy Fabric 版本：加载器层的 2.9.4+legacyfabric.18 替换原版 LWJGL 2。
    mcmeta::LayeredVersion layered;
    QString resolveError;
    QVERIFY2(mcmeta::resolveVersion(root + QStringLiteral("/versions/fabric-loader-0.20.1-1.12.2"),
                                    &layered, &resolveError),
             qPrintable(resolveError));
    QJsonObject resolved = layered.data;
    const QByteArray snapshot = serialized(resolved);
    QCOMPARE(lwjglVersion(resolved), QStringLiteral("2.9.4+legacyfabric.18"));

    // 没有同构建的可选版本：原版 2.9.4-nightly 被明确拒绝而不是悄悄替换。
    QVERIFY(lwjglChoices(root, resolved).isEmpty());
    QString error;
    QVERIFY(!applyLwjgl(&resolved, root, QStringLiteral("2.9.4-nightly-20150209"), &error));
    QVERIFY2(error.contains(QStringLiteral("不同代")), qPrintable(error));
    QVERIFY(!applyLwjgl(&resolved, root, QStringLiteral("2.9.3"), &error));
    QVERIFY2(error.contains(QStringLiteral("不同代")), qPrintable(error));
    QCOMPARE(serialized(resolved), snapshot);

    // 恢复默认为无改动成功。
    QVERIFY2(applyLwjgl(&resolved, root, QString(), &error), qPrintable(error));
    QCOMPARE(serialized(resolved), snapshot);
}

QTEST_MAIN(TestLwjglComponents)
#include "tst_lwjglcomponents.moc"
