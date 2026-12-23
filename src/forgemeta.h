#pragma once

#include "catalog.h"
#include "loaderkind.h"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

// 官方 Forge Maven 元数据里的一条构建：只描述事实，不写入任何游戏文件。
// 构建号与游戏版本是一一配对的，错误配对在写入前就能发现。
struct ForgeBuild {
    LoaderKind kind = LoaderKind::Forge; // Forge 或 NeoForge；安装器地址与 Maven 主机随之区分
    QString gameVersion;      // 目标游戏版本，例如 1.20.1
    QString build;            // Maven 版本里游戏版本之后的部分，例如 47.4.32
    QString mavenVersion;     // 1.20.1-47.4.32；NeoForge 1.20.2+ 为 21.1.209
    QString fullId;           // 安装器写出的版本目录名，例如 1.20.1-forge-47.4.32
    QUrl installerUrl;        // 官方 Maven 上的安装器 jar
    QString installerSha1;    // 官方 .sha1 声明的校验值
    int requiredJavaMajor = 0;
    bool recommended = false; // 官方推荐的稳定构建
    bool latest = false;      // 官方发布的最新构建
    bool modernInstaller = true; // 1.13 及以后使用带处理器的安装器
    QStringList notes;

    bool isValid() const;
};

struct ForgeCatalog {
    LoaderKind kind = LoaderKind::Forge;
    QString gameVersion;
    QVector<ForgeBuild> builds;  // 保持官方元数据里的顺序（新构建在前）
    QString recommendedBuild;
    QString latestBuild;
    QStringList notes;
    QString error;
    bool fromCache = false;

    bool ok() const { return error.isEmpty(); }
    const ForgeBuild *build(const QString &build) const;
};

// 官方地址。读取元数据、安装器与推荐构建号都只使用 Forge 官方服务。
QUrl forgeMavenMetadataUrl();
QUrl forgePromotionsUrl();
QUrl forgeInstallerUrl(const QString &mavenVersion);
QUrl forgeInstallerSha1Url(const QString &mavenVersion);

// 只接受对应发布方官方 Maven 上的安装器地址：Forge 只接受 maven.minecraftforge.net，
// NeoForge 只接受 maven.neoforged.net/releases/net/neoforged/{forge,neoforge}。
// 其他主机、非 HTTPS、越界路径或错误的产物名都不能作为可执行安装器。
// 传入 gameVersion 时还会核对制品与游戏版本的配对（1.20.1 用 forge 制品，
// 其他版本用 neoforge 制品）。
bool forgeInstallerUrlTrusted(const QUrl &url, LoaderKind kind = LoaderKind::Forge,
                              const QString &gameVersion = {});

// 把玩家选的构建号规范化为 Maven 版本；与游戏版本不匹配、包含路径字符时返回空并说明原因。
QString forgeMavenVersion(const QString &gameVersion, const QString &build,
                          QString *error = nullptr);

// 已知的 Java 主版本要求（官方启动器对游戏版本的要求）。0 表示未知，需要以版本描述为准。
int forgeJavaMajorHint(const QString &gameVersion);

// 1.13 及以后是带处理器的官方安装器；更早的旧版安装流程尚未验证。
bool forgeUsesModernInstaller(const QString &gameVersion);

// 解析官方 maven-metadata.xml，只保留与 gameVersion 精确配对的构建。
bool parseForgeMavenMetadata(const QByteArray &xml, const QString &gameVersion,
                             ForgeCatalog *catalog, QString *error = nullptr);

// 用官方 promotions_slim.json 标记推荐与最新构建；读取失败不伪造标记。
bool markForgePromotions(const QByteArray &json, ForgeCatalog *catalog,
                         QString *error = nullptr);

// 解析官方 .sha1 文件内容（40 位十六进制）；格式不可识别时返回空并说明原因。
QString parseForgeInstallerSha1(const QByteArray &body, QString *error = nullptr);

// 取官方安装器旁边的 .sha1（只允许官方 Maven 地址），安装前用它核对下载内容。
bool fetchForgeInstallerSha1(const QUrl &installerUrl, const CatalogFetch &fetch, QString *sha1,
                             QString *error = nullptr);

// 读取官方 Maven 元数据与推荐构建号。取数失败时回落到 cacheDirectory 里的元数据，
// 并在 notes 与 fromCache 中如实说明；两者都不可用时返回 false 并说明缺少什么。
bool loadForgeCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                      const QString &cacheDirectory, ForgeCatalog *catalog,
                      QString *error = nullptr);
