#include "gameruntime.h"

#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QtTest>

namespace {

const QString lwjglFamilies[] = {
    QStringLiteral("org.lwjgl:lwjgl:3.3.1"),
    QStringLiteral("org.lwjgl:lwjgl-glfw:3.3.1"),
    QStringLiteral("org.lwjgl:lwjgl-jemalloc:3.3.1"),
    QStringLiteral("org.lwjgl:lwjgl-openal:3.3.1"),
    QStringLiteral("org.lwjgl:lwjgl-opengl:3.3.1"),
    QStringLiteral("org.lwjgl:lwjgl-stb:3.3.1"),
    QStringLiteral("org.lwjgl:lwjgl-tinyfd:3.3.1"),
};

QJsonObject artifact(const QString &path, const QByteArray &bytes = "lib")
{
    return QJsonObject{{QStringLiteral("path"), path},
                       {QStringLiteral("sha1"), QString::fromLatin1(
                                                    QCryptographicHash::hash(bytes, QCryptographicHash::Sha1)
                                                        .toHex())},
                       {QStringLiteral("size"), bytes.size()}};
}

QJsonObject rule(const QString &os, const QString &arch = {})
{
    QJsonObject osObject{{QStringLiteral("name"), os}};
    if (!arch.isEmpty()) osObject.insert(QStringLiteral("arch"), arch);
    return QJsonObject{{QStringLiteral("action"), QStringLiteral("allow")},
                       {QStringLiteral("os"), osObject}};
}

QJsonObject library(const QString &name, const QString &path)
{
    return QJsonObject{{QStringLiteral("name"), name},
                       {QStringLiteral("downloads"),
                        QJsonObject{{QStringLiteral("artifact"), artifact(path)}}}};
}

QJsonObject nativeLibrary(const QString &name, const QString &platform, const QString &path)
{
    auto entry = library(name, path);
    entry.insert(QStringLiteral("rules"), QJsonArray{rule(platform)});
    return entry;
}

// 1.20.1 的公开发布只带 x86_64 的 Linux 原生库；macOS/Windows 另带 arm64 分类器。
QJsonObject recordedLibraries()
{
    QJsonArray libraries;
    for (const auto &family : lwjglFamilies) {
        const auto group = family.section(':', 0, 1);
        const auto version = family.section(':', 2);
        const auto file = group.section(':', -1);
        const auto base = group + ':' + version;
        QString folder = group;
        folder.replace(':', '/').replace('.', '/');
        folder += '/' + version;
        libraries.append(library(base, folder + '/' + file + '-' + version + ".jar"));
        libraries.append(nativeLibrary(base + QStringLiteral(":natives-linux"), QStringLiteral("linux"),
                                       folder + '/' + file + '-' + version
                                           + "-natives-linux.jar"));
        libraries.append(nativeLibrary(base + QStringLiteral(":natives-macos"), QStringLiteral("osx"),
                                       file + "-natives-macos.jar"));
        libraries.append(nativeLibrary(base + QStringLiteral(":natives-macos-arm64"),
                                       QStringLiteral("osx"), file + "-natives-macos-arm64.jar"));
        libraries.append(nativeLibrary(base + QStringLiteral(":natives-windows"),
                                       QStringLiteral("windows"), file + "-natives-windows.jar"));
        libraries.append(nativeLibrary(base + QStringLiteral(":natives-windows-arm64"),
                                       QStringLiteral("windows"),
                                       file + "-natives-windows-arm64.jar"));
    }
    libraries.append(library(QStringLiteral("io.netty:netty-transport-native-epoll:4.1.82.Final:"
                                            "linux-x86_64"),
                             QStringLiteral("epoll-linux-x86_64.jar")));
    libraries.append(library(QStringLiteral("io.netty:netty-transport-native-epoll:4.1.82.Final:"
                                            "linux-aarch_64"),
                             QStringLiteral("epoll-linux-aarch_64.jar")));
    return QJsonObject{{QStringLiteral("id"), QStringLiteral("1.20.1")},
                       {QStringLiteral("javaVersion"),
                        QJsonObject{{QStringLiteral("majorVersion"), 17}}},
                       {QStringLiteral("libraries"), libraries}};
}

// 只有 x86_64 分类器的版本描述：用来验证「本机原生不完整、只能整套转译」。
QJsonObject x64OnlyLibraries()
{
    auto data = recordedLibraries();
    QJsonArray kept;
    for (const auto &value : data.value(QStringLiteral("libraries")).toArray()) {
        const auto name = value.toObject().value(QStringLiteral("name")).toString();
        if (name.endsWith(QStringLiteral("arm64"))) continue;
        kept.append(value);
    }
    data.insert(QStringLiteral("libraries"), kept);
    return data;
}

// 26.x 的 lwjgl-vulkan：基础 jar 适用于所有平台，原生库只有 macOS（MoltenVK）。
// Linux/Windows 使用系统 Vulkan 驱动，不发布也不加载该族的原生 jar。
QJsonObject macosOnlyNativeLibraries()
{
    auto data = recordedLibraries();
    auto libraries = data.value(QStringLiteral("libraries")).toArray();
    const QString base = QStringLiteral("org.lwjgl:lwjgl-vulkan:3.4.3-mojang");
    const QString folder = QStringLiteral("org/lwjgl/lwjgl-vulkan/3.4.3-mojang/");
    libraries.append(library(base, folder + QStringLiteral("lwjgl-vulkan-3.4.3-mojang.jar")));
    libraries.append(nativeLibrary(base + QStringLiteral(":natives-macos"), QStringLiteral("osx"),
                                   folder
                                       + QStringLiteral(
                                           "lwjgl-vulkan-3.4.3-mojang-natives-macos.jar")));
    libraries.append(nativeLibrary(base + QStringLiteral(":natives-macos-arm64"),
                                   QStringLiteral("osx"),
                                   folder
                                       + QStringLiteral(
                                           "lwjgl-vulkan-3.4.3-mojang-natives-macos-arm64.jar")));
    data.insert(QStringLiteral("libraries"), libraries);
    return data;
}

QStringList nativePaths(const LibrarySelection &selection)
{
    QStringList paths;
    for (const auto &entry : selection.libraries) {
        if (entry.native) paths << entry.path;
    }
    paths.sort();
    return paths;
}

QStringList classpathPaths(const LibrarySelection &selection)
{
    QStringList paths;
    for (const auto &entry : selection.libraries) {
        if (!entry.native) paths << entry.path;
    }
    paths.sort();
    return paths;
}

NativeFallbackArtifact fallbackFor(const QString &family)
{
    NativeFallbackArtifact entry;
    entry.family = family;
    entry.classifier = QStringLiteral("natives-linux-arm64");
    entry.relativePath = family.section(':', 0, 1).replace(':', '/') + "/arm64.jar";
    entry.url = QUrl(QStringLiteral("https://repo1.maven.org/maven2/example-arm64.jar"));
    entry.sha1 = QStringLiteral("0123456789abcdef0123456789abcdef01234567");
    entry.size = 1234;
    entry.source = QStringLiteral("maven-central");
    return entry;
}

QVector<NativeFallbackArtifact> completeFallbacks()
{
    QVector<NativeFallbackArtifact> fallbacks;
    for (const auto &family : lwjglFamilies) fallbacks.append(fallbackFor(family));
    return fallbacks;
}

void writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        qFatal("测试文件写入失败");
}

QByteArray elfFor(quint16 machine)
{
    QByteArray bytes(64, '\0');
    bytes[0] = char(0x7f);
    bytes[1] = 'E';
    bytes[2] = 'L';
    bytes[3] = 'F';
    bytes[4] = 2;  // 64-bit
    bytes[5] = 1;  // little endian
    bytes[18] = char(machine & 0xff);
    bytes[19] = char((machine >> 8) & 0xff);
    return bytes;
}

QByteArray peFor(quint16 machine)
{
    QByteArray bytes(256, '\0');
    bytes[0] = 'M';
    bytes[1] = 'Z';
    const int header = 0x80;
    bytes[0x3c] = char(header & 0xff);
    bytes[0x3d] = char((header >> 8) & 0xff);
    bytes[header] = 'P';
    bytes[header + 1] = 'E';
    bytes[header + 4] = char(machine & 0xff);
    bytes[header + 5] = char((machine >> 8) & 0xff);
    return bytes;
}

QByteArray machOFor(quint32 cpuType)
{
    QByteArray bytes(64, '\0');
    bytes[0] = char(0xcf);
    bytes[1] = char(0xfa);
    bytes[2] = char(0xed);
    bytes[3] = char(0xfe);
    bytes[4] = char(cpuType & 0xff);
    bytes[5] = char((cpuType >> 8) & 0xff);
    bytes[6] = char((cpuType >> 16) & 0xff);
    bytes[7] = char((cpuType >> 24) & 0xff);
    return bytes;
}

} // namespace

class GameRuntimeTests : public QObject {
    Q_OBJECT

private slots:
    void linuxArm64HasNoSystemTranslation()
    {
        const auto caps = platformCapabilities(QStringLiteral("linux"), QStringLiteral("arm64"));
        QCOMPARE(caps.translation, TranslationSupport::Unsupported);
        QVERIFY(caps.hostIsArm64());
        QVERIFY(caps.translationDetail.contains(QStringLiteral("转译")));
    }

    void arm64TranslationNeedsConfirmationOnWindowsAndMac()
    {
        // 只有实际探测到系统能力才按支持处理：基线一律 Unknown。
        QCOMPARE(platformCapabilities(QStringLiteral("windows"), QStringLiteral("arm64")).translation,
                 TranslationSupport::Unknown);
        QCOMPARE(platformCapabilities(QStringLiteral("osx"), QStringLiteral("arm64")).translation,
                 TranslationSupport::Unknown);
        QCOMPARE(platformCapabilities(QStringLiteral("linux"), QStringLiteral("x86_64")).translation,
                 TranslationSupport::Unknown);
    }

    void probeReportsThisMachineConservatively()
    {
        const auto caps = probePlatformCapabilities();
        QCOMPARE(caps.platform, mcmeta::platformName());
        QCOMPARE(caps.hostArchitecture, mcmeta::nativeArchitecture());
        if (caps.hostArchitecture != QStringLiteral("arm64")
            || caps.platform == QStringLiteral("linux")) {
            QVERIFY(caps.translation != TranslationSupport::Supported);
        }
    }

    void recordedLinuxMetadataIsNativeComplete()
    {
        const auto selection =
            selectLibraries(recordedLibraries(), QStringLiteral("linux"), QStringLiteral("x86_64"));
        QVERIFY2(selection.nativesComplete(), qPrintable(selection.missingFamilies.join(',')));
        QVERIFY(selection.problems.isEmpty());
        const auto natives = nativePaths(selection);
        QVERIFY(natives.contains(QStringLiteral(
            "org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1-natives-linux.jar")));
        QVERIFY(!natives.join('\n').contains(QStringLiteral("arm64")));
        QVERIFY(!natives.join('\n').contains(QStringLiteral("macos")));
        // 架构专用的 Java 库只保留与目标架构一致的那一个。
        const auto classpath = classpathPaths(selection);
        QVERIFY(classpath.contains(QStringLiteral("epoll-linux-x86_64.jar")));
        QVERIFY(!classpath.contains(QStringLiteral("epoll-linux-aarch_64.jar")));
    }

    void arm64LinuxMetadataLacksEveryNativeFamily()
    {
        const auto selection =
            selectLibraries(recordedLibraries(), QStringLiteral("linux"), QStringLiteral("arm64"));
        QVERIFY(!selection.nativesComplete());
        QCOMPARE(selection.missingFamilies.size(), 7);
        QVERIFY(selection.missingFamilies.contains(QStringLiteral("org.lwjgl:lwjgl:3.3.1")));
        // 只有原生库缺口；纯 Java 依赖与 aarch_64 专用库仍然可用。
        const auto classpath = classpathPaths(selection);
        QVERIFY(classpath.contains(QStringLiteral("epoll-linux-aarch_64.jar")));
        QVERIFY(!classpath.contains(QStringLiteral("epoll-linux-x86_64.jar")));
        QVERIFY(nativePaths(selection).isEmpty());
    }

    void macosArm64MetadataProvidesNativeLibraries()
    {
        const auto selection =
            selectLibraries(recordedLibraries(), QStringLiteral("osx"), QStringLiteral("arm64"));
        QVERIFY2(selection.nativesComplete(), qPrintable(selection.missingFamilies.join(',')));
        QVERIFY(nativePaths(selection).join('\n').contains(QStringLiteral("natives-macos-arm64")));
        QVERIFY(!nativePaths(selection).join('\n').contains(QStringLiteral("natives-macos.jar")));
    }

    void missingNativeFamilyIsNamedPrecisely()
    {
        auto data = recordedLibraries();
        auto libraries = data.value(QStringLiteral("libraries")).toArray();
        QJsonArray kept;
        for (const auto &entry : libraries) {
            const auto name = entry.toObject().value(QStringLiteral("name")).toString();
            if (name == QStringLiteral("org.lwjgl:lwjgl-jemalloc:3.3.1:natives-linux")) continue;
            kept.append(entry);
        }
        data.insert(QStringLiteral("libraries"), kept);
        const auto selection =
            selectLibraries(data, QStringLiteral("linux"), QStringLiteral("x86_64"));
        QCOMPARE(selection.missingFamilies,
                 QStringList{QStringLiteral("org.lwjgl:lwjgl-jemalloc:3.3.1")});
    }

    void macosOnlyNativeFamilyIsNotRequiredOnOtherPlatforms()
    {
        const auto data = macosOnlyNativeLibraries();

        const auto linuxSelection =
            selectLibraries(data, QStringLiteral("linux"), QStringLiteral("x86_64"));
        QVERIFY2(linuxSelection.nativesComplete(),
                 qPrintable(linuxSelection.missingFamilies.join(',')));
        QVERIFY(classpathPaths(linuxSelection).contains(
            QStringLiteral("org/lwjgl/lwjgl-vulkan/3.4.3-mojang/lwjgl-vulkan-3.4.3-mojang.jar")));
        QVERIFY(!nativePaths(linuxSelection).join('\n').contains(QStringLiteral("lwjgl-vulkan")));

        // macOS 上仍然需要并选择对应架构的 MoltenVK 原生库。
        const auto macSelection =
            selectLibraries(data, QStringLiteral("osx"), QStringLiteral("arm64"));
        QVERIFY2(macSelection.nativesComplete(), qPrintable(macSelection.missingFamilies.join(',')));
        QVERIFY(nativePaths(macSelection).join('\n').contains(
            QStringLiteral("lwjgl-vulkan-3.4.3-mojang-natives-macos-arm64.jar")));

        // ARM64 Linux 缺的是 7 个 LWJGL 原生库；只有 macOS 的 lwjgl-vulkan 不算 Linux 缺项。
        const auto armSelection =
            selectLibraries(data, QStringLiteral("linux"), QStringLiteral("arm64"));
        QVERIFY(!armSelection.nativesComplete());
        QVERIFY(!armSelection.missingFamilies.contains(
            QStringLiteral("org.lwjgl:lwjgl-vulkan:3.4.3-mojang")));
        QCOMPARE(armSelection.missingFamilies.size(), 7);
    }

    void legacyNativesMapSelectsTheTargetClassifier()
    {
        // 1.6.4 的旧格式：natives 映射给出本平台分类器，文件在 downloads.classifiers 下。
        const QJsonObject classifiers{
            {QStringLiteral("natives-linux"), artifact(QStringLiteral("legacy-natives-linux.jar"))},
            {QStringLiteral("natives-windows-64"),
             artifact(QStringLiteral("legacy-natives-windows-64.jar"))},
            {QStringLiteral("natives-windows-32"),
             artifact(QStringLiteral("legacy-natives-windows-32.jar"))}};
        QJsonObject entry{{QStringLiteral("name"), QStringLiteral("org.lwjgl.lwjgl:lwjgl-platform:2.9.0")},
                          {QStringLiteral("downloads"),
                           QJsonObject{{QStringLiteral("artifact"),
                                       artifact(QStringLiteral("lwjgl-platform-2.9.0.jar"))},
                                      {QStringLiteral("classifiers"), classifiers}}},
                          {QStringLiteral("natives"),
                           QJsonObject{{QStringLiteral("linux"), QStringLiteral("natives-linux")},
                                       {QStringLiteral("windows"),
                                        QStringLiteral("natives-windows-${arch}")}}}};
        const auto data = QJsonObject{{QStringLiteral("libraries"), QJsonArray{entry}}};

        const auto linuxSelection =
            selectLibraries(data, QStringLiteral("linux"), QStringLiteral("x86_64"));
        QVERIFY2(linuxSelection.nativesComplete(), qPrintable(linuxSelection.missingFamilies.join(',')));
        QCOMPARE(nativePaths(linuxSelection), QStringList{QStringLiteral("legacy-natives-linux.jar")});
        QVERIFY(classpathPaths(linuxSelection).contains(QStringLiteral("lwjgl-platform-2.9.0.jar")));

        const auto windowsSelection =
            selectLibraries(data, QStringLiteral("windows"), QStringLiteral("x86_64"));
        QVERIFY2(windowsSelection.nativesComplete(), qPrintable(windowsSelection.missingFamilies.join(',')));
        QCOMPARE(nativePaths(windowsSelection), QStringList{QStringLiteral("legacy-natives-windows-64.jar")});

        // ${arch} 无法映射到 arm64：不猜测，按缺失处理。
        const auto armSelection = selectLibraries(data, QStringLiteral("windows"), QStringLiteral("arm64"));
        QVERIFY(!armSelection.nativesComplete());
        QCOMPARE(armSelection.missingFamilies,
                 QStringList{QStringLiteral("org.lwjgl.lwjgl:lwjgl-platform:2.9.0")});
    }

    void verifiedFallbacksOnlyFillDeclaredFamilies()
    {
        auto fallbacks = completeFallbacks();
        fallbacks.remove(0);
        fallbacks.remove(0);
        const auto partial = selectLibraries(recordedLibraries(), QStringLiteral("linux"),
                                             QStringLiteral("arm64"), fallbacks);
        QVERIFY(!partial.nativesComplete());
        QCOMPARE(partial.missingFamilies.size(), 2);
        QVERIFY(partial.usesFallbacks());

        const auto complete = selectLibraries(recordedLibraries(), QStringLiteral("linux"),
                                              QStringLiteral("arm64"), completeFallbacks());
        QVERIFY2(complete.nativesComplete(), qPrintable(complete.missingFamilies.join(',')));
        QVERIFY(complete.usesFallbacks());
        QCOMPARE(nativePaths(complete).size(), 7);
    }

    void fallbackClassifierMustMatchTheTargetArchitecture()
    {
        auto wrong = fallbackFor(QStringLiteral("org.lwjgl:lwjgl:3.3.1"));
        wrong.classifier = QStringLiteral("natives-linux");
        const auto selection = selectLibraries(recordedLibraries(), QStringLiteral("linux"),
                                               QStringLiteral("arm64"),
                                               QVector<NativeFallbackArtifact>{wrong});
        QVERIFY(!selection.nativesComplete());
        QVERIFY(selection.missingFamilies.contains(QStringLiteral("org.lwjgl:lwjgl:3.3.1")));
        QVERIFY(!selection.usesFallbacks());
    }

    void nativeIsPreferredEvenWhenTranslationIsAvailable()
    {
        auto caps = platformCapabilities(QStringLiteral("osx"), QStringLiteral("arm64"));
        caps.translation = TranslationSupport::Supported;
        const auto plan = planGameRuntime(recordedLibraries(), caps);
        QCOMPARE(plan.choice, GameRuntimeChoice::Native);
        QCOMPARE(plan.gameArchitecture, QStringLiteral("arm64"));
        QVERIFY(!plan.translated);
    }

    void compatibleLibrariesKeepTheGameNative()
    {
        auto caps = platformCapabilities(QStringLiteral("linux"), QStringLiteral("arm64"));
        caps.translation = TranslationSupport::Unsupported;
        const auto plan =
            planGameRuntime(recordedLibraries(), caps, completeFallbacks());
        QCOMPARE(plan.choice, GameRuntimeChoice::CompatibleNative);
        QCOMPARE(plan.gameArchitecture, QStringLiteral("arm64"));
        QVERIFY(!plan.translated);
        QVERIFY2(plan.notes.join('\n').contains(QStringLiteral("兼容库")),
                 qPrintable(plan.notes.join('\n')));
    }

    void translationUsesTheWholeX86_64Set()
    {
        auto caps = platformCapabilities(QStringLiteral("windows"), QStringLiteral("arm64"));
        caps.translation = TranslationSupport::Supported;
        caps.translationDetail = QStringLiteral("Windows 11 ARM64 内置 x64 模拟");
        const auto plan = planGameRuntime(x64OnlyLibraries(), caps);
        QCOMPARE(plan.choice, GameRuntimeChoice::Translated);
        QCOMPARE(plan.gameArchitecture, QStringLiteral("x86_64"));
        QVERIFY(plan.translated);
        QVERIFY(plan.missing.isEmpty());
        QVERIFY2(plan.notes.join('\n').contains(QStringLiteral("转译")),
                 qPrintable(plan.notes.join('\n')));
        // 整套 x86_64：只出现 x86_64 的库，绝不混入 arm64。
        const auto paths = nativePaths(plan.libraries) + classpathPaths(plan.libraries);
        QVERIFY(!paths.join('\n').contains(QStringLiteral("aarch_64")));
        QVERIFY(!paths.join('\n').contains(QStringLiteral("arm64")));
    }

    void translationIsChosenOverIncompleteCompatibleLibraries()
    {
        auto caps = platformCapabilities(QStringLiteral("windows"), QStringLiteral("arm64"));
        caps.translation = TranslationSupport::Supported;
        auto partial = completeFallbacks();
        partial.remove(0);
        const auto plan = planGameRuntime(x64OnlyLibraries(), caps, partial);
        QCOMPARE(plan.choice, GameRuntimeChoice::Translated);
        QCOMPARE(plan.gameArchitecture, QStringLiteral("x86_64"));
    }

    void noViableCombinationNamesEveryMissingComponent()
    {
        auto caps = platformCapabilities(QStringLiteral("linux"), QStringLiteral("arm64"));
        caps.translation = TranslationSupport::Unsupported;
        const auto plan = planGameRuntime(recordedLibraries(), caps);
        QCOMPARE(plan.choice, GameRuntimeChoice::Unavailable);
        QVERIFY(!plan.usable());
        QVERIFY(plan.gameArchitecture.isEmpty());
        const auto reported = plan.missing.join('\n');
        for (const auto &family : lwjglFamilies) {
            QVERIFY2(reported.contains(family), qPrintable(family));
        }
        QVERIFY2(reported.contains(QStringLiteral("转译")), qPrintable(reported));
        QVERIFY2(reported.contains(QStringLiteral("linux/arm64")), qPrintable(reported));
    }

    void unknownTranslationIsNotTreatedAsSupported()
    {
        auto caps = platformCapabilities(QStringLiteral("osx"), QStringLiteral("arm64"));
        caps.translation = TranslationSupport::Unknown;
        caps.translationDetail = QStringLiteral("未探测到 Rosetta 2");
        const auto plan = planGameRuntime(x64OnlyLibraries(), caps);
        QCOMPARE(plan.choice, GameRuntimeChoice::Unavailable);
        QVERIFY2(plan.missing.join('\n').contains(QStringLiteral("无法确认")),
                 qPrintable(plan.missing.join('\n')));
    }

    void builtinFallbacksAreVerifiedUpstreamArtifacts()
    {
        const auto linuxArm64 = verifiedNativeFallbacks(QStringLiteral("linux"),
                                                        QStringLiteral("arm64"));
        QCOMPARE(linuxArm64.size(), 7);
        for (const auto &entry : linuxArm64) {
            QCOMPARE(entry.classifier, QStringLiteral("natives-linux-arm64"));
            QCOMPARE(entry.sha1.size(), 40);
            QVERIFY(entry.size > 0);
            QCOMPARE(entry.url.scheme(), QStringLiteral("https"));
            QCOMPARE(entry.url.host(), QStringLiteral("repo1.maven.org"));
            QVERIFY(entry.matches(QStringLiteral("linux"), QStringLiteral("arm64")));
            QVERIFY(!entry.matches(QStringLiteral("linux"), QStringLiteral("x86_64")));
        }
        QVERIFY(verifiedNativeFallbacks(QStringLiteral("linux"), QStringLiteral("x86_64")).isEmpty());
        QVERIFY(verifiedNativeFallbacks(QStringLiteral("windows"), QStringLiteral("arm64")).isEmpty());
    }

    void plannedFallbacksComeFromTheEnvironment()
    {
        const auto environment = RuntimeEnvironment::detected();
        const auto plan = planGameRuntime(recordedLibraries(), environment);
        if (plan.platform == QStringLiteral("linux") && plan.gameArchitecture == QStringLiteral("arm64"))
            QCOMPARE(plan.choice, GameRuntimeChoice::CompatibleNative);
    }

    void javaRuntimeArchitectureComesFromReleaseOrTheBinary()
    {
        QTemporaryDir temp;
        const auto runtime = temp.filePath("jdk");
        const auto executable = runtime + QStringLiteral("/bin/java");
        writeFile(executable, "not a runtime yet");
        writeFile(runtime + QStringLiteral("/release"), "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\"aarch64\"\n");
        QCOMPARE(javaRuntimeArchitecture(executable), QStringLiteral("arm64"));

        // Mojang 的 Java 17 Linux 运行时没有 OS_ARCH：从 ELF 头识别。
        writeFile(runtime + QStringLiteral("/release"), "JAVA_VERSION=\"17.0.21.1\"\n");
        writeFile(executable, elfFor(0x3e));
        QCOMPARE(javaRuntimeArchitecture(executable), QStringLiteral("x86_64"));
        writeFile(executable, elfFor(0xb7));
        QCOMPARE(javaRuntimeArchitecture(executable), QStringLiteral("arm64"));
        writeFile(executable, peFor(0x8664));
        QCOMPARE(javaRuntimeArchitecture(executable), QStringLiteral("x86_64"));
        writeFile(executable, peFor(0xaa64));
        QCOMPARE(javaRuntimeArchitecture(executable), QStringLiteral("arm64"));
        writeFile(executable, machOFor(0x01000007));
        QCOMPARE(javaRuntimeArchitecture(executable), QStringLiteral("x86_64"));
        writeFile(executable, machOFor(0x0100000c));
        QCOMPARE(javaRuntimeArchitecture(executable), QStringLiteral("arm64"));

        // 既没有 release 的架构也没有可识别头：架构未核验。
        writeFile(executable, "#!/bin/sh\n");
        QVERIFY(javaRuntimeArchitecture(executable).isEmpty());
    }
};

QTEST_GUILESS_MAIN(GameRuntimeTests)
#include "tst_gameruntime.moc"
