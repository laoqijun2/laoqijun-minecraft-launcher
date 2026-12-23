#include "legacy.h"

#include "versionmeta.h"

#include <QJsonValue>

namespace legacy {

bool usesLegacyArguments(const QJsonObject &description)
{
    if (description.value(QStringLiteral("minecraftArguments")).toString().trimmed().isEmpty())
        return false;
    // 现代描述可能同时保留旧字段作兼容，以条件参数为准。
    const auto arguments = description.value(QStringLiteral("arguments")).toObject();
    return !arguments.value(QStringLiteral("game")).isArray();
}

QStringList splitArguments(const QString &line)
{
    QStringList result;
    QString current;
    bool quoted = false;
    for (const auto &character : line) {
        if (character == QLatin1Char('"')) {
            quoted = !quoted;
            continue;
        }
        if (!quoted && character.isSpace()) {
            if (!current.isEmpty()) {
                result << current;
                current.clear();
            }
            continue;
        }
        current += character;
    }
    if (!current.isEmpty()) result << current;
    return result;
}

QString nativeClassifier(const QJsonObject &library, const QString &platform,
                         const QString &architecture)
{
    auto classifier = library.value(QStringLiteral("natives")).toObject()
                          .value(platform).toString();
    if (classifier.isEmpty()) return {};
    if (classifier.contains(QStringLiteral("${arch}"))) {
        QString bits;
        if (architecture == QStringLiteral("x86_64")) bits = QStringLiteral("64");
        else if (architecture == QStringLiteral("x86")) bits = QStringLiteral("32");
        // 其他架构官方没有对应值：不猜，按缺少本平台原生库处理。
        if (bits.isEmpty()) return {};
        classifier.replace(QStringLiteral("${arch}"), bits);
    }
    return classifier;
}

QJsonObject nativeDownload(const QJsonObject &library, const QString &platform,
                           const QString &architecture)
{
    const auto classifier = nativeClassifier(library, platform, architecture);
    if (classifier.isEmpty()) return {};
    return library.value(QStringLiteral("downloads")).toObject()
        .value(QStringLiteral("classifiers")).toObject()
        .value(classifier).toObject();
}

QString nativeArtifactPath(const QJsonObject &library, const QString &platform,
                           const QString &architecture)
{
    const auto classifier = nativeClassifier(library, platform, architecture);
    if (classifier.isEmpty()) return {};
    const auto declared = nativeDownload(library, platform, architecture)
                              .value(QStringLiteral("path")).toString();
    if (!declared.isEmpty()) return declared;
    // 加载器层没有 downloads：只有给出 Maven 坐标与仓库地址时才按坐标推导，
    // 原版旧描述（没有顶层 url）缺少 classifier 时仍按未知处理。
    if (library.value(QStringLiteral("url")).toString().isEmpty()) return {};
    const auto parts = library.value(QStringLiteral("name")).toString().split(':');
    if (parts.size() < 3 || parts.size() > 4) return {};
    const auto group = parts.at(0);
    const auto artifact = parts.at(1);
    const auto version = parts.at(2);
    if (group.isEmpty() || artifact.isEmpty() || version.isEmpty()) return {};
    auto relative = group;
    relative.replace('.', '/');
    relative += '/' + artifact + '/' + version + '/' + artifact + '-' + version;
    if (parts.size() == 4 && !parts.at(3).isEmpty()) relative += '-' + parts.at(3);
    relative += '-' + classifier + QStringLiteral(".jar");
    return mcmeta::safeRelative(relative) ? relative : QString();
}

QString libraryArtifactPath(const QJsonObject &library)
{
    const auto artifact = library.value(QStringLiteral("downloads")).toObject()
                              .value(QStringLiteral("artifact")).toObject();
    if (!artifact.isEmpty()) return artifact.value(QStringLiteral("path")).toString();
    // 旧的 classifiers 原生库只有 Maven 名字和 natives 映射，没有可启动的 artifact。
    if (library.contains(QStringLiteral("natives"))) return {};
    // 加载器层（Fabric/Quilt）只给 Maven 坐标与校验值，路径按坐标推导。
    return mcmeta::libraryPath(library);
}

JavaFallback javaFallback(const QJsonObject &description)
{
    JavaFallback result;
    const auto declared = description.value(QStringLiteral("javaVersion")).toObject();
    if (declared.value(QStringLiteral("majorVersion")).toInt() > 0) return result;
    // 只对旧格式描述兜底：官方清单里缺少该声明的版本全部落在 2013 年。
    if (!usesLegacyArguments(description)) return result;
    result.applicable = true;
    result.major = 8;
    result.component = QStringLiteral("jre-legacy");
    result.basis = QStringLiteral(
        "版本描述未声明 Java 要求；官方清单中缺少该声明的版本只有 2013 年的 "
        "1.6–1.6.4 与 13w24a–13w38c，按当时官方启动器默认的 Java 8（jre-legacy）"
        "处理。这是兼容兜底，不是版本描述声明的硬性要求；具体版本是否可用按"
        "实机兼容记录判定。");
    return result;
}

bool virtualAssets(const QJsonObject &index)
{
    return index.value(QStringLiteral("virtual")).toBool();
}

bool mappedResources(const QJsonObject &index)
{
    return index.value(QStringLiteral("map_to_resources")).toBool();
}

bool usesPre16Assets(const QJsonObject &description)
{
    if (description.value(QStringLiteral("assets")).toString() == QStringLiteral("pre-1.6"))
        return true;
    return description.value(QStringLiteral("assetIndex")).toObject()
               .value(QStringLiteral("id")).toString()
        == QStringLiteral("pre-1.6");
}

} // namespace legacy
