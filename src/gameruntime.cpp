#include "gameruntime.h"
#include "i18n.h"

#include "legacy.h"
#include "versionmeta.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonValue>
#include <QOperatingSystemVersion>
#include <QSysInfo>
#include <QHash>
#include <QSet>

namespace {

QString normalizedPlatform(QString value)
{
    value = value.toLower();
    if (value == QStringLiteral("macos") || value == QStringLiteral("mac")
        || value == QStringLiteral("darwin"))
        return QStringLiteral("osx");
    return value;
}

QString normalizedArchitecture(const QString &value)
{
    return mcmeta::architecture(value);
}

// 版本描述里出现的分类器：natives-linux、natives-macos-arm64、natives-windows-x86、
// 以及旧格式经过 ${arch} 展开后的 natives-windows-64 等。识别不了就返回空，
// 绝不按本机架构猜一个出来。
struct ClassifierTag {
    QString platform;
    QString architecture;
};

QString normalizedArchToken(QString value)
{
    value = value.toLower();
    if (value == QStringLiteral("arm64") || value == QStringLiteral("aarch_64")
        || value == QStringLiteral("aarch64") || value == QStringLiteral("arm8"))
        return QStringLiteral("arm64");
    if (value == QStringLiteral("x86_64") || value == QStringLiteral("x64")
        || value == QStringLiteral("amd64") || value == QStringLiteral("64"))
        return QStringLiteral("x86_64");
    if (value == QStringLiteral("x86") || value == QStringLiteral("i386")
        || value == QStringLiteral("i686") || value == QStringLiteral("32"))
        return QStringLiteral("x86");
    return {};
}

ClassifierTag parseClassifier(QString classifier)
{
    static const QHash<QString, QString> platforms{
        {QStringLiteral("linux"), QStringLiteral("linux")},
        {QStringLiteral("windows"), QStringLiteral("windows")},
        {QStringLiteral("macos"), QStringLiteral("osx")},
        {QStringLiteral("osx"), QStringLiteral("osx")},
        {QStringLiteral("mac"), QStringLiteral("osx")}};
    classifier = classifier.toLower();
    if (classifier.startsWith(QStringLiteral("natives-")))
        classifier.remove(0, QStringLiteral("natives-").size());
    ClassifierTag tag;
    if (classifier.isEmpty()) return tag;
    const auto first = classifier.section('-', 0, 0);
    if (platforms.contains(first)) {
        tag.platform = platforms.value(first);
        const auto rest = classifier.section('-', 1);
        if (rest.isEmpty()) {
            // Mojang 的 natives-linux / natives-macos 不带架构，是各平台的 x86_64 产物。
            tag.architecture = QStringLiteral("x86_64");
        } else {
            tag.architecture = normalizedArchToken(rest);
        }
        return tag;
    }
    // 只有架构、没有平台的分类器（例如 x86_64）由左侧的 os 规则限定平台。
    const auto bareArch = normalizedArchToken(classifier);
    if (!bareArch.isEmpty()) {
        tag.architecture = bareArch;
        return tag;
    }
    // 旧格式 ${arch} 展开后可能没有分隔符，例如 natives-linux64。
    for (auto it = platforms.constBegin(); it != platforms.constEnd(); ++it) {
        if (!classifier.startsWith(it.key())) continue;
        const auto arch = normalizedArchToken(classifier.mid(it.key().size()));
        if (arch.isEmpty()) continue;
        tag.platform = it.value();
        tag.architecture = arch;
        return tag;
    }
    return tag;
}

bool ruleAllows(const QJsonObject &library, const QString &platform, const QString &architecture,
                bool ignoreArchitecture)
{
    if (!library.contains(QStringLiteral("rules"))) return true;
    bool allowed = false;
    for (const auto &item : library.value(QStringLiteral("rules")).toArray()) {
        const auto rule = item.toObject();
        const auto os = rule.value(QStringLiteral("os")).toObject();
        if (os.contains(QStringLiteral("name"))
            && normalizedPlatform(os.value(QStringLiteral("name")).toString()) != platform)
            continue;
        if (!ignoreArchitecture && os.contains(QStringLiteral("arch"))
            && normalizedArchitecture(os.value(QStringLiteral("arch")).toString()) != architecture)
            continue;
        // 依赖游戏特性的规则（demo、分辨率等）不在这里请求，按不匹配处理。
        if (rule.contains(QStringLiteral("features"))) continue;
        allowed = rule.value(QStringLiteral("action")).toString() == QStringLiteral("allow");
    }
    return allowed;
}

QString expandedArch(const QString &architecture)
{
    // 旧格式 natives 映射里的 ${arch}：Mojang 只发布过 32/64 位 x86 分类器。
    if (architecture == QStringLiteral("x86_64")) return QStringLiteral("64");
    if (architecture == QStringLiteral("x86")) return QStringLiteral("32");
    return {};
}

struct LibraryFacts {
    QJsonObject json;
    QString name;
    QString family;
    QString classifier;     // name 的第 4 段起；旧格式为空
    QString path;           // 选中文件在 libraries/ 下的相对路径
    QUrl url;
    QString sha1;
    qint64 size = -1;
    // 旧格式的普通依赖库 jar 与它的 classify 原生库分开：classpath 仍需基础 jar。
    QString basePath;
    QString baseSha1;
    qint64 baseSize = -1;
    bool native = false;    // 需要解压的原生库
    bool archTagged = false;// 名称里带架构分类器的 Java 库（例如 netty epoll）
    ClassifierTag tag;
    bool platformApplies = false;      // 规则允许该平台（忽略架构条件）
    bool architectureApplies = false;  // 规则允许该平台与目标架构
};

struct NativeFamily {
    bool required = false;
    bool matched = false;
};

// 从一条库描述提取目标平台下的事实。旧格式的 natives 映射按目标平台展开。
LibraryFacts factsFor(const QJsonObject &library, const QString &platform,
                      const QString &architecture)
{
    LibraryFacts facts;
    facts.json = library;
    facts.name = library.value(QStringLiteral("name")).toString();
    const auto parts = facts.name.split(':');
    if (parts.size() >= 3) facts.family = parts.mid(0, 3).join(':');
    if (parts.size() > 3) facts.classifier = parts.mid(3).join(':');

    const auto downloads = library.value(QStringLiteral("downloads")).toObject();
    QJsonObject file = downloads.value(QStringLiteral("artifact")).toObject();
    const auto natives = library.value(QStringLiteral("natives")).toObject();
    if (!natives.isEmpty()) {
        auto classifier = natives.value(platform).toString();
        facts.platformApplies = ruleAllows(library, platform, architecture, true);
        facts.architectureApplies = ruleAllows(library, platform, architecture, false);
        if (classifier.isEmpty()) return facts;  // 该平台没有声明原生库
        if (classifier.contains(QStringLiteral("${arch}"))) {
            const auto expansion = expandedArch(architecture);
            if (expansion.isEmpty()) {
                // 无法把旧格式分类器映射到目标架构：按缺失处理，不猜。
                facts.native = true;
                facts.tag = {};
                facts.path = QStringLiteral("__missing__");
                return facts;
            }
            classifier.replace(QStringLiteral("${arch}"), expansion);
        }
        facts.native = true;
        facts.tag = parseClassifier(classifier);
        file = downloads.value(QStringLiteral("classifiers")).toObject()
                   .value(classifier).toObject();
    } else if (facts.classifier.startsWith(QStringLiteral("natives-"))) {
        facts.native = true;
        facts.tag = parseClassifier(facts.classifier);
        facts.platformApplies = ruleAllows(library, platform, architecture, true);
        facts.architectureApplies = ruleAllows(library, platform, architecture, false);
    } else if (!facts.classifier.isEmpty()) {
        // 名称里的架构分类器（netty 等）：分类器是否与目标一致由选择阶段决定，
        // 这里只记录它是架构专用的 Java 库。
        facts.tag = parseClassifier(facts.classifier);
        facts.archTagged = !facts.tag.architecture.isEmpty();
        facts.platformApplies = ruleAllows(library, platform, architecture, true)
            && (facts.tag.platform.isEmpty() || facts.tag.platform == normalizedPlatform(platform));
        facts.architectureApplies = ruleAllows(library, platform, architecture, false);
    } else {
        facts.platformApplies = ruleAllows(library, platform, architecture, true);
        facts.architectureApplies = ruleAllows(library, platform, architecture, false);
    }
    facts.path = file.value(QStringLiteral("path")).toString();
    // 加载器层（Fabric/Quilt）只给 Maven 坐标、没有 downloads.artifact：用版本描述
    // 推导出的库路径补足（工单 20 的 libraryPath），与安装/启动保持一致。
    if (facts.path.isEmpty() && !facts.native)
        facts.path = mcmeta::libraryPath(library);
    facts.url = QUrl(file.value(QStringLiteral("url")).toString());
    // Legacy Fabric 的 LWJGL 2 兼容条目用 natives 映射 + 顶层 url 声明原生库，
    // 没有 downloads.classifiers：按 Maven 坐标与目标平台 classifier 推导文件；
    // 原版旧描述没有顶层 url 时仍按 downloads 里的声明处理。
    if (facts.native && facts.path.isEmpty()) {
        const auto baseText = library.value(QStringLiteral("url")).toString();
        const auto derived = baseText.isEmpty()
            ? QString()
            : legacy::nativeArtifactPath(library, platform, architecture);
        if (!derived.isEmpty()) {
            auto base = baseText;
            if (!base.endsWith('/')) base += '/';
            facts.path = derived;
            facts.url = QUrl(base + derived);
        }
    }
    facts.sha1 = file.value(QStringLiteral("sha1")).toString(file.value(QStringLiteral("hash")).toString());
    facts.size = file.value(QStringLiteral("size")).toInteger(-1);
    const auto base = downloads.value(QStringLiteral("artifact")).toObject();
    facts.basePath = base.value(QStringLiteral("path")).toString();
    facts.baseSha1 = base.value(QStringLiteral("sha1")).toString();
    facts.baseSize = base.value(QStringLiteral("size")).toInteger(-1);
    return facts;
}

} // namespace

QString translationSupportName(TranslationSupport support)
{
    switch (support) {
    case TranslationSupport::Supported: return i18n::text("runtime.translation.supported");
    case TranslationSupport::Unsupported: return i18n::text("runtime.translation.unsupported");
    case TranslationSupport::Unknown: break;
    }
    return i18n::text("runtime.translation.unknown");
}

PlatformCapabilities platformCapabilities(const QString &platform, const QString &architecture)
{
    PlatformCapabilities caps;
    caps.platform = normalizedPlatform(platform);
    caps.hostArchitecture = normalizedArchitecture(architecture);
    if (caps.platform.isEmpty()) caps.platform = normalizedPlatform(mcmeta::platformName());
    if (caps.hostArchitecture.isEmpty())
        caps.hostArchitecture = normalizedArchitecture(mcmeta::nativeArchitecture());
    if (!caps.hostIsArm64()) {
        caps.translation = TranslationSupport::Unknown;
        caps.translationDetail = i18n::text("runtime.translation.detail.host_native")
                                     .arg(caps.hostArchitecture);
        return caps;
    }
    if (caps.platform == QStringLiteral("linux")) {
        // Linux 内核不提供 x64 用户态转译；用户自行安装的模拟层不属于系统能力。
        caps.translation = TranslationSupport::Unsupported;
        caps.translationDetail =
            i18n::text("runtime.translation.detail.linux_arm64_unavailable");
    } else if (caps.platform == QStringLiteral("windows")) {
        caps.translation = TranslationSupport::Unknown;
        caps.translationDetail =
            i18n::text("runtime.translation.detail.windows_arm64_probe_required");
    } else if (caps.platform == QStringLiteral("osx")) {
        caps.translation = TranslationSupport::Unknown;
        caps.translationDetail = i18n::text("runtime.translation.detail.macos_arm64_rosetta_probe_required");
    } else {
        caps.translation = TranslationSupport::Unknown;
        caps.translationDetail = i18n::text("runtime.translation.detail.none_detected");
    }
    return caps;
}

PlatformCapabilities probePlatformCapabilities()
{
    auto caps = platformCapabilities(mcmeta::platformName(), mcmeta::nativeArchitecture());
    if (!caps.hostIsArm64()) return caps;
    if (caps.platform == QStringLiteral("windows")) {
        // Windows 11 ARM64 内置 x64 模拟；更早的系统不按支持处理。
        const auto version = QOperatingSystemVersion::current();
        const bool windows11 = version.type() == QOperatingSystemVersion::Windows
            && (version.majorVersion() > 10
                || (version.majorVersion() == 10 && version.microVersion() >= 22000));
        if (windows11) {
            caps.translation = TranslationSupport::Supported;
            caps.translationDetail = i18n::text("runtime.translation.detail.windows11_arm64_emulation");
        } else {
            caps.translation = TranslationSupport::Unknown;
            caps.translationDetail =
                i18n::text("runtime.translation.detail.windows_emulation_unconfirmed");
        }
    } else if (caps.platform == QStringLiteral("osx")) {
        // Rosetta 2 安装后会存在它的运行时目录；只读探测，不触发安装提示。
        const QString rosetta = QStringLiteral("/Library/Apple/usr/libexec/oah");
        if (QFileInfo(rosetta).exists()) {
            caps.translation = TranslationSupport::Supported;
            caps.translationDetail = i18n::text("runtime.translation.detail.rosetta_installed").arg(rosetta);
        } else {
            caps.translation = TranslationSupport::Unsupported;
            caps.translationDetail =
                i18n::text("runtime.translation.detail.rosetta_missing");
        }
    }
    return caps;
}

QString gameRuntimeChoiceName(GameRuntimeChoice choice)
{
    switch (choice) {
    case GameRuntimeChoice::Native: return i18n::text("runtime.choice.native");
    case GameRuntimeChoice::CompatibleNative: return i18n::text("runtime.choice.compatible_native");
    case GameRuntimeChoice::Translated: return i18n::text("runtime.choice.translated");
    case GameRuntimeChoice::Unavailable: break;
    }
    return i18n::text("runtime.choice.unavailable");
}

QString gameRuntimeChoiceSource(GameRuntimeChoice choice)
{
    switch (choice) {
    case GameRuntimeChoice::Native: return i18n::source("runtime.choice.native");
    case GameRuntimeChoice::CompatibleNative: return i18n::source("runtime.choice.compatible_native");
    case GameRuntimeChoice::Translated: return i18n::source("runtime.choice.translated");
    case GameRuntimeChoice::Unavailable: break;
    }
    return i18n::source("runtime.choice.unavailable");
}

bool NativeFallbackArtifact::matches(const QString &platform, const QString &architecture) const
{
    const auto tag = parseClassifier(classifier);
    return !tag.platform.isEmpty() && tag.platform == normalizedPlatform(platform)
        && tag.architecture == normalizedArchitecture(architecture);
}

QVector<NativeFallbackArtifact> verifiedNativeFallbacks(const QString &platform,
                                                        const QString &architecture)
{
    // 只登记核对过的上游产物：LWJGL 3.3.1 在 Maven Central 发布了 Linux ARM64 原生库
    // （URL、SHA1 与大小均按该仓库的实际文件核对）。没有核对依据的版本与架构不登记。
    const QVector<NativeFallbackArtifact> table = {
        {QStringLiteral("org.lwjgl:lwjgl:3.3.1"),
         QStringLiteral("natives-linux-arm64"),
         QStringLiteral("org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1-natives-linux-arm64.jar"),
         QUrl(QStringLiteral("https://repo1.maven.org/maven2/org/lwjgl/lwjgl/3.3.1/"
                             "lwjgl-3.3.1-natives-linux-arm64.jar")),
         QStringLiteral("b597401014acb7196c76d97e15a6288f54f1f692"), 86308,
         i18n::text("runtime.fallback.source.maven_central")},
        {QStringLiteral("org.lwjgl:lwjgl-glfw:3.3.1"),
         QStringLiteral("natives-linux-arm64"),
         QStringLiteral("org/lwjgl/lwjgl-glfw/3.3.1/lwjgl-glfw-3.3.1-natives-linux-arm64.jar"),
         QUrl(QStringLiteral("https://repo1.maven.org/maven2/org/lwjgl/lwjgl-glfw/3.3.1/"
                             "lwjgl-glfw-3.3.1-natives-linux-arm64.jar")),
         QStringLiteral("513eb39b866d0fe131a18d5c517087805433b029"), 112350,
         i18n::text("runtime.fallback.source.maven_central")},
        {QStringLiteral("org.lwjgl:lwjgl-jemalloc:3.3.1"),
         QStringLiteral("natives-linux-arm64"),
         QStringLiteral("org/lwjgl/lwjgl-jemalloc/3.3.1/"
                        "lwjgl-jemalloc-3.3.1-natives-linux-arm64.jar"),
         QUrl(QStringLiteral("https://repo1.maven.org/maven2/org/lwjgl/lwjgl-jemalloc/3.3.1/"
                             "lwjgl-jemalloc-3.3.1-natives-linux-arm64.jar")),
         QStringLiteral("c6606e57db075ad218a2e78d2416c159a53b6a0c"), 157996,
         i18n::text("runtime.fallback.source.maven_central")},
        {QStringLiteral("org.lwjgl:lwjgl-openal:3.3.1"),
         QStringLiteral("natives-linux-arm64"),
         QStringLiteral("org/lwjgl/lwjgl-openal/3.3.1/lwjgl-openal-3.3.1-natives-linux-arm64.jar"),
         QUrl(QStringLiteral("https://repo1.maven.org/maven2/org/lwjgl/lwjgl-openal/3.3.1/"
                             "lwjgl-openal-3.3.1-natives-linux-arm64.jar")),
         QStringLiteral("cf4e303257e82981b8b2e31bba3d7f8f7b8f42b2"), 470743,
         i18n::text("runtime.fallback.source.maven_central")},
        {QStringLiteral("org.lwjgl:lwjgl-opengl:3.3.1"),
         QStringLiteral("natives-linux-arm64"),
         QStringLiteral("org/lwjgl/lwjgl-opengl/3.3.1/lwjgl-opengl-3.3.1-natives-linux-arm64.jar"),
         QUrl(QStringLiteral("https://repo1.maven.org/maven2/org/lwjgl/lwjgl-opengl/3.3.1/"
                             "lwjgl-opengl-3.3.1-natives-linux-arm64.jar")),
         QStringLiteral("1c528fb258a6e63e8fceb4482d8db0f3af10a634"), 57908,
         i18n::text("runtime.fallback.source.maven_central")},
        {QStringLiteral("org.lwjgl:lwjgl-stb:3.3.1"),
         QStringLiteral("natives-linux-arm64"),
         QStringLiteral("org/lwjgl/lwjgl-stb/3.3.1/lwjgl-stb-3.3.1-natives-linux-arm64.jar"),
         QUrl(QStringLiteral("https://repo1.maven.org/maven2/org/lwjgl/lwjgl-stb/3.3.1/"
                             "lwjgl-stb-3.3.1-natives-linux-arm64.jar")),
         QStringLiteral("8e8348a1813aad7f30aaf75ea197151ebb7beba9"), 205491,
         i18n::text("runtime.fallback.source.maven_central")},
        {QStringLiteral("org.lwjgl:lwjgl-tinyfd:3.3.1"),
         QStringLiteral("natives-linux-arm64"),
         QStringLiteral("org/lwjgl/lwjgl-tinyfd/3.3.1/lwjgl-tinyfd-3.3.1-natives-linux-arm64.jar"),
         QUrl(QStringLiteral("https://repo1.maven.org/maven2/org/lwjgl/lwjgl-tinyfd/3.3.1/"
                             "lwjgl-tinyfd-3.3.1-natives-linux-arm64.jar")),
         QStringLiteral("964f628b7a82fd909def086c0dd9a4b84bb259ae"), 42654,
         i18n::text("runtime.fallback.source.maven_central")},
    };
    QVector<NativeFallbackArtifact> matches;
    for (const auto &entry : table) {
        if (entry.matches(platform, architecture)) matches.append(entry);
    }
    return matches;
}

bool LibrarySelection::usesFallbacks() const
{
    for (const auto &entry : libraries) {
        if (entry.fallback) return true;
    }
    return false;
}

LibrarySelection selectLibraries(const QJsonObject &versionData, const QString &platform,
                                 const QString &architecture,
                                 const QVector<NativeFallbackArtifact> &fallbacks)
{
    LibrarySelection selection;
    const auto targetPlatform = normalizedPlatform(platform);
    const auto targetArch = normalizedArchitecture(architecture);

    QHash<QString, NativeFamily> families;
    QHash<QString, bool> hasNativeVariants;
    QHash<QString, QSet<QString>> nativePlatforms;
    QHash<QString, bool> baseApplies;
    QVector<LibraryFacts> facts;
    for (const auto &value : versionData.value(QStringLiteral("libraries")).toArray()) {
        const auto library = value.toObject();
        auto entry = factsFor(library, targetPlatform, targetArch);
        facts.append(entry);
        // 没有三元组 name 的条目（旧版或本地导入的描述）只按文件参与选择，不参与缺项统计。
        if (entry.family.isEmpty()) continue;
        auto &family = families[entry.family];
        if (entry.native) {
            // 旧格式可能声明了本平台 natives 映射却没有对应 classifier 文件
            // （例如 macOS 专用的 lwjgl-platform 条目）；官方启动器会跳过它，
            // 不能因此把整个库族判成缺项。
            if (entry.path.isEmpty()) continue;
            hasNativeVariants[entry.family] = true;
            if (!entry.tag.platform.isEmpty())
                nativePlatforms[entry.family].insert(entry.tag.platform);
            // 只有规则允许目标平台的库才真正被游戏使用；旧描述可能给 macOS 专用
            // 条目也写了 linux 的 natives 映射，不能仅凭映射就判成本平台缺项。
            if (entry.platformApplies) family.required = true;
        } else if (entry.archTagged) {
            hasNativeVariants[entry.family] = true;
            if (!entry.tag.platform.isEmpty())
                nativePlatforms[entry.family].insert(entry.tag.platform);
            if (entry.platformApplies) family.required = true;
        } else if (entry.platformApplies) {
            baseApplies[entry.family] = true;
        }
    }
    // 官方漏列本平台分类器时，只要同一库族确实需要原生库且基础 jar 在本平台可用，
    // 缺失的本平台原生库仍在缺项里列出（这正是可以采用经验证兼容库的情形）。
    // 「确实需要」以同一库族在多个平台提供原生库为准；只在 macOS 提供原生库的库族
    // （例如 26.x 的 lwjgl-vulkan 只带 MoltenVK 原生库，Linux/Windows 使用系统 Vulkan
    // 驱动）在其他平台本来就不加载原生 jar，不能判成缺项。
    for (auto it = hasNativeVariants.constBegin(); it != hasNativeVariants.constEnd(); ++it) {
        if (it.value() && baseApplies.value(it.key())
            && nativePlatforms.value(it.key()).size() >= 2)
            families[it.key()].required = true;
    }

    for (const auto &entry : facts) {
        if (entry.native) {
            if (!entry.platformApplies) continue;
            const bool targetMatches = !entry.tag.platform.isEmpty()
                && entry.tag.platform == targetPlatform && entry.tag.architecture == targetArch;
            if (!targetMatches) continue;
            // 描述声明了平台映射但没有对应 classifier 文件：官方启动器同样忽略。
            if (entry.path.isEmpty()) continue;
            if (!mcmeta::safeRelative(entry.path)) {
                selection.problems << i18n::text("runtime.error.invalid_native_library_path").arg(entry.path);
                continue;
            }
            SelectedLibrary selected;
            selected.name = entry.name;
            selected.family = entry.family;
            selected.path = entry.path;
            selected.url = entry.url;
            selected.sha1 = entry.sha1;
            selected.size = entry.size;
            selected.native = true;
            selection.libraries.append(selected);
            families[entry.family].matched = true;
            // 旧格式把基础 jar 与 classifiers 原生库放在同一条描述里：两者都要保留。
            if (entry.json.contains(QStringLiteral("natives")) && !entry.basePath.isEmpty()
                && mcmeta::safeRelative(entry.basePath)) {
                SelectedLibrary base;
                base.name = entry.name;
                base.family = entry.family;
                base.path = entry.basePath;
                base.url = QUrl(entry.json.value(QStringLiteral("downloads")).toObject()
                                    .value(QStringLiteral("artifact")).toObject()
                                    .value(QStringLiteral("url")).toString());
                base.sha1 = entry.baseSha1;
                base.size = entry.baseSize;
                selection.libraries.append(base);
            }
        } else if (entry.archTagged) {
            if (!entry.architectureApplies) continue;
            if (entry.tag.architecture != targetArch) continue;
            if (!entry.tag.platform.isEmpty() && entry.tag.platform != targetPlatform) continue;
            if (entry.path.isEmpty()) {
                selection.problems << i18n::text("runtime.error.library_missing_file").arg(entry.name);
                continue;
            }
            if (!mcmeta::safeRelative(entry.path)) {
                selection.problems << i18n::text("runtime.error.invalid_library_path").arg(entry.path);
                continue;
            }
            SelectedLibrary selected;
            selected.name = entry.name;
            selected.family = entry.family;
            selected.path = entry.path;
            selected.url = entry.url;
            selected.sha1 = entry.sha1;
            selected.size = entry.size;
            selection.libraries.append(selected);
            families[entry.family].matched = true;
        } else {
            if (!entry.architectureApplies) continue;
            if (entry.path.isEmpty()) continue;  // 例如只有 classifiers 的旧格式基础库
            if (!mcmeta::safeRelative(entry.path)) {
                selection.problems << i18n::text("runtime.error.invalid_library_path").arg(entry.path);
                continue;
            }
            SelectedLibrary selected;
            selected.name = entry.name;
            selected.family = entry.family;
            selected.path = entry.path;
            selected.url = entry.url;
            selected.sha1 = entry.sha1;
            selected.size = entry.size;
            selection.libraries.append(selected);
        }
    }

    for (auto it = families.constBegin(); it != families.constEnd(); ++it) {
        if (!it.value().required || it.value().matched) continue;
        // 已核实的原生兼容库可以补齐缺包，但不猜分类器：必须明确匹配目标架构。
        bool covered = false;
        for (const auto &fallback : fallbacks) {
            if (fallback.family != it.key()) continue;
            if (!fallback.matches(targetPlatform, targetArch)) continue;
            if (!mcmeta::safeRelative(fallback.relativePath)) {
                selection.problems << i18n::text("runtime.error.fallback_invalid_path").arg(fallback.family);
                continue;
            }
            SelectedLibrary selected;
            selected.name = fallback.family + ':' + fallback.classifier;
            selected.family = fallback.family;
            selected.path = fallback.relativePath;
            selected.url = fallback.url;
            selected.sha1 = fallback.sha1;
            selected.size = fallback.size;
            selected.native = true;
            selected.fallback = true;
            selection.libraries.append(selected);
            covered = true;
            break;
        }
        if (!covered) selection.missingFamilies << it.key();
    }
    selection.missingFamilies.sort();
    return selection;
}

RuntimeEnvironment RuntimeEnvironment::detected()
{
    RuntimeEnvironment environment;
    environment.capabilities = probePlatformCapabilities();
    environment.fallbacks =
        verifiedNativeFallbacks(environment.capabilities.platform,
                                environment.capabilities.hostArchitecture);
    return environment;
}

GameRuntimePlan planGameRuntime(const QJsonObject &versionData,
                                const PlatformCapabilities &capabilities,
                                const QVector<NativeFallbackArtifact> &fallbacks)
{
    GameRuntimePlan plan;
    plan.platform = normalizedPlatform(capabilities.platform);
    const auto host = normalizedArchitecture(capabilities.hostArchitecture);
    const auto native = selectLibraries(versionData, plan.platform, host, fallbacks);
    plan.libraries = native;
    if (native.nativesComplete()) {
        plan.choice = native.usesFallbacks() ? GameRuntimeChoice::CompatibleNative
                                             : GameRuntimeChoice::Native;
        plan.gameArchitecture = host;
        if (plan.choice == GameRuntimeChoice::CompatibleNative) {
            QStringList families;
            for (const auto &entry : native.libraries) {
                if (entry.fallback) families << entry.family;
            }
            families.removeDuplicates();
            plan.notes << i18n::text("runtime.note.game_arch_compatible_native")
                              .arg(host, families.join(i18n::text("runtime.separator.list")));
        } else {
            plan.notes << i18n::text("runtime.note.game_arch_native")
                              .arg(host);
        }
        return plan;
    }

    // 本机原生不完整：系统确实支持转译时，整套换成 x86_64，绝不混用两种架构。
    if (host == QStringLiteral("arm64")
        && capabilities.translation == TranslationSupport::Supported) {
        const auto translated = selectLibraries(versionData, plan.platform,
                                                QStringLiteral("x86_64"));
        if (translated.nativesComplete()) {
            plan.choice = GameRuntimeChoice::Translated;
            plan.gameArchitecture = QStringLiteral("x86_64");
            plan.translated = true;
            plan.libraries = translated;
            plan.notes << i18n::text("runtime.note.game_arch_translated")
                              .arg(native.missingFamilies.join(i18n::text("runtime.separator.list")),
                                   capabilities.translationDetail);
            plan.notes << i18n::text("runtime.note.launcher_stays_arm64");
            return plan;
        }
        for (const auto &family : translated.missingFamilies) {
            plan.missing << i18n::text("runtime.error.missing_native_x86_64")
                                .arg(plan.platform, family);
        }
    }

    plan.choice = GameRuntimeChoice::Unavailable;
    plan.gameArchitecture.clear();
    for (const auto &family : native.missingFamilies) {
        plan.missing << i18n::text("runtime.error.missing_native")
                            .arg(plan.platform, host, family);
    }
    if (host == QStringLiteral("arm64")) {
        if (capabilities.translation == TranslationSupport::Unsupported) {
            plan.missing << i18n::text("runtime.error.system_translation_unavailable")
                                .arg(capabilities.translationDetail);
        } else if (capabilities.translation == TranslationSupport::Unknown) {
            plan.missing << i18n::text("runtime.error.system_translation_unknown")
                                .arg(capabilities.translationDetail);
        }
    }
    plan.notes << i18n::text("runtime.note.no_usable_architecture");
    return plan;
}

GameRuntimePlan planGameRuntime(const QJsonObject &versionData,
                                const RuntimeEnvironment &environment)
{
    return planGameRuntime(versionData, environment.capabilities, environment.fallbacks);
}

QString javaRuntimeArchitecture(const QString &executable)
{
    if (executable.isEmpty()) return {};
    QFileInfo target(executable);
    if (target.isDir()) {
#ifdef Q_OS_WIN
        const QStringList names{QStringLiteral("java.exe"), QStringLiteral("javaw.exe")};
#else
        const QStringList names{QStringLiteral("java")};
#endif
        for (const auto &name : names) {
            const auto candidate = QDir(target.absoluteFilePath()).filePath(QStringLiteral("bin/") + name);
            if (QFileInfo(candidate).isFile()) {
                target = QFileInfo(candidate);
                break;
            }
        }
    }
    if (!target.isFile()) return {};
    const auto canonical = target.canonicalFilePath();
    const QFileInfo resolved(canonical.isEmpty() ? target.absoluteFilePath() : canonical);

    // 先读 release 里声明的架构；Mojang 的部分运行时没有 OS_ARCH。
    QFile release(resolved.absoluteDir().filePath(QStringLiteral("../release")));
    if (release.open(QIODevice::ReadOnly) && release.size() <= 1024 * 1024) {
        while (!release.atEnd()) {
            const auto line = release.readLine().trimmed();
            if (line.startsWith("OS_ARCH=")) {
                const auto value = QString::fromUtf8(line.mid(9).replace("\"", "")).trimmed();
                const auto architecture = mcmeta::architecture(value);
                if (!architecture.isEmpty()) return architecture;
            }
        }
    }

    QFile binary(resolved.absoluteFilePath());
    if (!binary.open(QIODevice::ReadOnly)) return {};
    const auto header = binary.read(4096);
    if (header.size() < 20) return {};
    auto le16 = [&header](int offset) -> quint16 {
        return quint16(quint8(header.at(offset)) | (quint16(quint8(header.at(offset + 1))) << 8));
    };
    auto le32 = [&header](int offset) -> quint32 {
        return quint32(quint8(header.at(offset)))
            | (quint32(quint8(header.at(offset + 1))) << 8)
            | (quint32(quint8(header.at(offset + 2))) << 16)
            | (quint32(quint8(header.at(offset + 3))) << 24);
    };
    const auto machine = [](quint16 value) -> QString {
        if (value == 0x3e || value == 0x8664) return QStringLiteral("x86_64");
        if (value == 0xb7 || value == 0xaa64) return QStringLiteral("arm64");
        if (value == 0x03 || value == 0x14c) return QStringLiteral("x86");
        return {};
    };
    if (quint8(header.at(0)) == 0x7f && header.at(1) == 'E' && header.at(2) == 'L'
        && header.at(3) == 'F')
        return machine(le16(18));
    if (header.at(0) == 'M' && header.at(1) == 'Z') {
        const auto offset = int(le32(0x3c));
        if (offset > 0 && offset + 6 < header.size() && header.at(offset) == 'P'
            && header.at(offset + 1) == 'E')
            return machine(le16(offset + 4));
        return {};
    }
    const auto magic = le32(0);
    if (magic == 0xfeedfacf || magic == 0xfeedface) {
        const auto cpu = le32(4);
        if (cpu == 0x01000007 || cpu == 7) return QStringLiteral("x86_64");
        if (cpu == 0x0100000c) return QStringLiteral("arm64");
    }
    if (magic == 0xcffaedfe || magic == 0xcefaedfe) {
        const auto cpu = le32(4);
        if (cpu == 0x01000007 || cpu == 7) return QStringLiteral("x86_64");
        if (cpu == 0x0100000c) return QStringLiteral("arm64");
    }
    return {};
}
