#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

// 游戏运行架构（见 GLOSSARY）：游戏实例运行时使用的处理器架构，由 Java 运行时
// 及其加载的原生库共同决定。启动器本身始终原生运行（ADR 0002）；本模块只决定
// 游戏进程使用哪一套 Java 与原生库，并在没有可行组合时给出精确缺项。
//
// 选择顺序：本机架构的原生库齐备时优先原生；官方缺包但有已核实的原生兼容库时
// 仍保持原生；仍有缺口且系统支持转译时整套切换到 x86_64；否则说明缺少的库、
// 运行时或转译能力。同一游戏进程内不混用两种架构。

// 系统是否提供 x64 转译（例如 macOS 的 Rosetta 2、Windows 11 ARM64 的 x64 模拟）。
// Linux ARM64 没有系统级 x64 转译：用户态模拟层不属于系统能力，不能当默认能力。
enum class TranslationSupport { Unknown, Unsupported, Supported };

QString translationSupportName(TranslationSupport support);

struct PlatformCapabilities {
    QString platform;          // windows / osx / linux（与版本描述一致）
    QString hostArchitecture;  // x86_64 / arm64
    TranslationSupport translation = TranslationSupport::Unknown;
    QString translationDetail;

    bool hostIsArm64() const { return hostArchitecture == QStringLiteral("arm64"); }
};

// 只根据平台与架构给出保守基线，不访问系统、不安装任何东西。
PlatformCapabilities platformCapabilities(const QString &platform, const QString &architecture);
// 探测本机：只读取系统信息与已经存在的转译运行时，不安装依赖、不改变系统状态。
// 无法确认的能力保持 Unknown，绝不按「支持」处理。
PlatformCapabilities probePlatformCapabilities();

enum class GameRuntimeChoice {
    Native,            // 本机架构的 Java 与原生库齐备
    CompatibleNative,  // 本机架构 Java + 已核实的原生兼容库
    Translated,        // 整套 x86_64（系统支持转译）
    Unavailable,       // 没有可行组合
};

QString gameRuntimeChoiceName(GameRuntimeChoice choice);

// 机器与证据用固定简中原值（不受当前语言影响）；展示用 gameRuntimeChoiceName。
QString gameRuntimeChoiceSource(GameRuntimeChoice choice);

// 已经核实的原生兼容库：family 为 group:artifact:version，classifier 明确写出。
// url/sha1/size 来自允许来源的产物元数据；没有核实依据的库不会登记，也不猜分类器。
struct NativeFallbackArtifact {
    QString family;
    QString classifier;
    QString relativePath;  // libraries/ 下的相对路径
    QUrl url;
    QString sha1;
    qint64 size = -1;
    QString source;  // 例如 maven-central

    // classifier 必须明确解析为目标平台与架构，否则不能用于该组合。
    bool matches(const QString &platform, const QString &architecture) const;
};

// 只返回已核实、可从允许来源取得的原生兼容库条目；没有时返回空列表。
QVector<NativeFallbackArtifact> verifiedNativeFallbacks(const QString &platform,
                                                        const QString &architecture);

// 一个在目标平台架构下选中的依赖库文件。
struct SelectedLibrary {
    QString name;    // 版本描述中的 name；兼容库为 family:classifier
    QString family;  // group:artifact:version
    QString path;    // libraries/ 下的相对路径
    QUrl url;        // 下载地址（兼容库来自它自己的来源）
    QString sha1;
    qint64 size = -1;
    bool native = false;    // 需要解压到 natives 目录
    bool fallback = false;  // 来自原生兼容库，而不是版本描述
};

struct LibrarySelection {
    QVector<SelectedLibrary> libraries;
    QStringList missingFamilies;  // 目标平台架构缺少的原生库族
    QStringList problems;         // 声明或路径问题
    bool nativesComplete() const { return missingFamilies.isEmpty(); }
    bool usesFallbacks() const;
};

// 按目标平台与架构筛选依赖库：classpath 只保留架构相符的条目，原生库必须是
// 明确匹配该架构的分类器；缺少的原生库族列在 missingFamilies，可由 fallbacks
// 中已核实的兼容库补齐。绝不按本机架构猜测分类器。
LibrarySelection selectLibraries(const QJsonObject &versionData, const QString &platform,
                                 const QString &architecture,
                                 const QVector<NativeFallbackArtifact> &fallbacks = {});

// 一次启动/检查所使用的运行环境：平台能力 + 已核实的兼容库。
struct RuntimeEnvironment {
    PlatformCapabilities capabilities;
    QVector<NativeFallbackArtifact> fallbacks;

    // 探测本机能力，并带上本机平台架构已核实的兼容库。
    static RuntimeEnvironment detected();
};

struct GameRuntimePlan {
    GameRuntimeChoice choice = GameRuntimeChoice::Unavailable;
    QString platform;
    QString gameArchitecture;  // 游戏进程最终使用的架构；不可用时为空
    bool translated = false;
    LibrarySelection libraries;
    QStringList notes;
    QStringList missing;  // 精确缺项：原生库族与转译能力

    bool usable() const { return choice != GameRuntimeChoice::Unavailable; }
};

GameRuntimePlan planGameRuntime(const QJsonObject &versionData,
                                const PlatformCapabilities &capabilities,
                                const QVector<NativeFallbackArtifact> &fallbacks = {});
GameRuntimePlan planGameRuntime(const QJsonObject &versionData,
                                const RuntimeEnvironment &environment);

// Java 运行时可执行文件的生效架构：先读 release 的 OS_ARCH，缺失时从可执行文件头
// （ELF/PE/Mach-O）识别；无法识别时返回空字符串。空字符串表示架构未核验，
// 不能当作与目标架构匹配。
QString javaRuntimeArchitecture(const QString &executable);
