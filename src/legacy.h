#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

// 1.13 之前的版本描述事实。旧版本用 minecraftArguments 字符串代替条件参数，
// 把本平台原生库放在 downloads.classifiers 里由 natives 映射选出，并使用
// virtual / map_to_resources 资源布局；其中 2013 年的少数版本还没有 javaVersion。
// 这些只读事实供安装、检查与启动共用，不改变现代版本描述的读取方式。
namespace legacy {

// 版本描述使用旧启动参数：有非空 minecraftArguments，且没有 arguments.game 条件参数。
bool usesLegacyArguments(const QJsonObject &description);

// 拆分旧启动参数字符串：按空白分隔，双引号括起的内容保留在同一片段里。
// 返回的片段尚未展开 ${...} 占位符。
QStringList splitArguments(const QString &line);

// 旧式原生库的 classifier：读取 natives[platform]，展开 ${arch}。
// architecture 是游戏运行架构（x86_64 / arm64 ...）；x86_64 -> 64、x86 -> 32，
// 其他架构没有官方对应值时不猜测，返回空字符串（由调用方决定缺少原生库）。
QString nativeClassifier(const QJsonObject &library, const QString &platform,
                         const QString &architecture);

// 该 classifier 在 downloads.classifiers 里的条目；没有声明时返回空对象。
QJsonObject nativeDownload(const QJsonObject &library, const QString &platform,
                           const QString &architecture);

// 旧式 natives 条目要解压的原生库文件路径：优先 downloads.classifiers 里声明的路径；
// 加载器层（Legacy Fabric 的 LWJGL 2 兼容条目）只给 Maven 坐标、url 与 natives 映射，
// 没有 downloads，此时按 group/artifact/version/artifact-version-classifier.jar
// 推导。两条来源都没有时返回空字符串，不猜测。
QString nativeArtifactPath(const QJsonObject &library, const QString &platform,
                           const QString &architecture);

// 依赖库在 libraries/ 下的路径：优先 downloads.artifact.path；加载器层（没有
// artifact、只在条目上带校验值）按 Maven 坐标推导；旧式 classifiers 原生库
// （有 natives 映射但没有 artifact）没有独立 artifact，返回空字符串。
QString libraryArtifactPath(const QJsonObject &library);

// 缺少 javaVersion 的旧版本描述：官方清单里只有 2013-06-13 至 2013-09-20 的
// 1.6–1.6.4 与 13w24a–13w38c 共 18 个版本这样，它们都使用旧启动参数。
// 当时官方启动器按默认的 Java 8（jre-legacy）运行；这是兼容依据而不是已实测结论。
struct JavaFallback {
    bool applicable = false;
    int major = 0;
    QString component; // jre-legacy
    QString basis;     // 给玩家看的依据说明（明确标注未在本机实测）
};
JavaFallback javaFallback(const QJsonObject &description);

// 资源索引声明了旧布局：virtual（<assets>/virtual/<id>）或 map_to_resources
// （实例目录下的 resources/）。现代索引两项都不含。
bool virtualAssets(const QJsonObject &index);
bool mappedResources(const QJsonObject &index);

// 1.6 之前的版本描述把 assets 声明为 pre-1.6（包括全部远古 Alpha/Beta 与
// 1.5.2 等旧正式版）。这些版本忽略 --gameDir，把存档与配置写到默认 home
// 下的 .minecraft/（Mojira MCL-1394 / MCL-3577）；启动器据此把 home 重定向
// 到实例内部，避免改写玩家的默认目录或与其他实例混用。
bool usesPre16Assets(const QJsonObject &description);

} // namespace legacy
