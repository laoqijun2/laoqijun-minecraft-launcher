#pragma once

#include "catalog.h"
#include "download.h"
#include "forgemeta.h"

#include <QByteArray>
#include <QString>
#include <QUrl>

// NeoForge 官方 Maven 与版本配对（https://maven.neoforged.net/releases/）。
// 1.20.1 是早期 forge 制品：net.neoforged:forge，Maven 版本 1.20.1-47.1.106，
// 安装器写出的配置为 1.20.1-forge-47.1.106。
// 1.20.2 及以后是 net.neoforged:neoforge：版本号前两段对应 Minecraft 次版本与
// 补丁版本（21.1.209 -> 1.21.1，26.1.2.88 -> 26.1.2），配置为 neoforge-<版本>。
// 只接受官方 Maven 主机与逐段核对的安装器路径；不把 Forge 的构建或安装器当成 NeoForge。

// 游戏版本对应的 Maven 制品名：1.20.1 为 "forge"，可配对的其他版本为 "neoforge"；
// 没有对应 NeoForge 版本的（例如 1.19.4、快照）返回空字符串。
QString neoforgeArtifact(const QString &gameVersion);

// 该游戏版本对应的 NeoForge 版本前缀：1.20.1 为 "1.20.1"（配合 forge 制品），
// 1.21.1 为 "21.1"，1.21.10 为 "21.10"，26.1 为 "26.1"。没有对应版本时返回空。
QString neoforgeGameVersionPrefix(const QString &gameVersion);

// 是否有可配对的 NeoForge 发布线（不代表官方 Maven 上一定存在构建）。
bool neoforgeSupportsGameVersion(const QString &gameVersion);

// 官方 Maven 地址：元数据、安装器与校验值/签名附件。
QUrl neoforgeMavenMetadataUrl(const QString &gameVersion);
QUrl neoforgeInstallerUrl(const QString &gameVersion, const QString &mavenVersion);
QUrl neoforgeInstallerSha1Url(const QString &gameVersion, const QString &mavenVersion);
QUrl neoforgeInstallerSignatureUrl(const QUrl &installerUrl);

// 只接受 maven.neoforged.net 上的官方安装器，且制品与游戏版本必须配对。
bool neoforgeInstallerUrlTrusted(const QUrl &url, const QString &gameVersion = {});

// 把玩家选的构建号规范化为 NeoForge Maven 版本；与游戏版本不配对、Forge 风格的
// 构建号或包含路径字符时返回空并说明原因。
QString neoforgeMavenVersion(const QString &gameVersion, const QString &build,
                             QString *error = nullptr);

// 已知的 Java 主版本提示（安装计划会用版本描述的 javaVersion 覆盖）。
// 26.x 的新要求不凭猜测给出；0 表示以版本描述为准。
int neoforgeJavaMajorHint(const QString &gameVersion);

// 解析官方 maven-metadata.xml，只保留与 gameVersion 配对的发行版，按版本从新到旧排列，
// 标出推荐稳定版与最新版（含 -alpha/-beta 或 +snapshot 的视为测试版）。
bool parseNeoForgeMavenMetadata(const QByteArray &xml, const QString &gameVersion,
                                ForgeCatalog *catalog, QString *error = nullptr);

// 读取官方 NeoForge Maven 元数据。按配置的下载源（LAUNCHER_SOURCE）优先选择官方源或
// BMCLAPI 镜像（BMCLAPI 文档给出 NeoForge Maven 映射），失败时回落到另一来源，
// 两者都不可用时回落到 cacheDirectory 里的元数据并如实标注。
bool loadNeoForgeCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                         const QString &cacheDirectory, ForgeCatalog *catalog,
                         QString *error = nullptr);

// 取官方 .sha1（只向官方源请求：BMCLAPI 没有同步 NeoForge 校验值）。
// 成功写入 40 位 SHA1；不可用时返回 false 并说明原因。
bool fetchNeoForgeInstallerSha1(const QUrl &installerUrl, const CatalogFetch &fetch,
                                QString *sha1, QString *error = nullptr);

// 取官方 .asc 分离签名（官方源或 BMCLAPI 镜像都提供），用于官方 SHA1 不可得时
// 以 NeoForged 官方签名核对安装器。只在内存中返回签名文本，不落盘执行任何东西。
bool fetchNeoForgeInstallerSignature(const QUrl &installerUrl, const CatalogFetch &fetch,
                                     QByteArray *armored, QString *error = nullptr);

// 内置的 NeoForged 官方签名公钥（ed25519，2023-10-28 创建，2024-05-29 签署过
// 官方安装器）。只用于核对官方 .asc 签名；不是私钥，也不参与任何加密。
QString neoforgedPublicKeyArmored();
QString neoforgedKeyFingerprint();
