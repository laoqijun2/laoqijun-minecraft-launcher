#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

// Facts about the machine and about Mojang's version metadata that more than one
// module needs: platform name, CPU architecture, library rules and JSON loading.
namespace mcmeta {

QString platformName();
QString architecture(QString value);
QString nativeArchitecture();

// 从可执行文件的平台元数据识别处理器架构：ELF（Linux）、PE（Windows）、Mach-O
// （macOS）。release 文件没有 OS_ARCH 时使用（Mojang 的官方 Java 17 Linux
// 运行时就没有该行）。无法识别时返回空字符串，表示架构未核验。
QString executableArchitecture(const QString &executable);

bool appliesToThisPlatform(const QJsonObject &library);
bool matchesThisArchitecture(const QString &libraryName, const QString &artifactPath);
bool safeRelative(const QString &path);
bool readObject(const QString &path, QJsonObject *object, QString *error);

// 依赖库在 libraries/ 下的相对路径。Mojang 版本描述带 downloads.artifact.path；
// 加载器层（Fabric/Quilt）通常只给出 Maven 坐标，这里按 group:artifact:version
// [:classifier] 推导同一条路径，启动与检查共用。
QString libraryPath(const QJsonObject &library);

// 版本目录的父目录为 versions 时，它的上一级就是游戏根目录（assets 与 libraries
// 位于其下）。其他布局无法确定游戏根，返回空字符串。
QString gameRootFor(const QString &versionDirectory);

// 分层后的版本元数据：加载器（Fabric/Quilt 等）的版本描述通过 inheritsFrom 指向
// 原版版本。resolveVersion 依次合并主类、依赖库、启动参数、资源索引与日志配置，
// 供就绪检查和启动共用，避免各模块各自解释继承关系。
struct LayeredVersion {
    QJsonObject data;           // 合并后的启动元数据（id 为最外层的版本标识）
    QString profileDirectory;   // 玩家选择的版本目录（可能是加载器层）
    QString baseDirectory;      // 提供客户端 jar 的原版版本目录
    QString baseId;             // 原版版本标识
    QStringList chain;          // 从最外层到原版的版本标识
    QString loaderName;         // 识别出的加载器名称，例如 Fabric Loader
    QString loaderVersion;      // 识别出的加载器版本
    bool layered = false;       // 是否包含继承层

    bool valid() const
    {
        return !profileDirectory.isEmpty() && !baseDirectory.isEmpty() && !data.isEmpty();
    }
};

// 读取版本描述并沿 inheritsFrom 合并；缺失父版本、路径越界或循环时返回 false 并说明原因。
bool resolveVersion(const QString &versionDirectory, LayeredVersion *version,
                    QString *error = nullptr);

}
