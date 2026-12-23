#pragma once

#include "catalog.h"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

// 官方 OptiFine 下载页里与某个游戏版本匹配的一条发行版。只描述官方下载页公开的
// 事实，不包含安装包内容，也不把任何安装包打进仓库。
struct OptiFineBuild {
    QString gameVersion;    // 对应游戏版本，例如 1.20.1
    QString build;          // 构建标识，例如 HD_U_I6；预览版带 _preN
    QString fileName;       // 官方文件名，例如 OptiFine_1.20.1_HD_U_I6.jar
    QString displayName;    // 下载页上的名称，例如 OptiFine HD U I6
    bool preview = false;   // 预览版：文件名以 preview_ 开头
    QString forgeVersion;   // 下载页列出的 Forge 配套版本；N/A 或未列出时为空
    QString releaseDate;    // 下载页列出的日期原文，例如 21.12.2023
    QStringList notes;

    bool isValid() const;
    QString optiFineVersion() const;  // 安装包内嵌的版本标识，例如 OptiFine_1.20.1_HD_U_I6
    QString fullId() const;           // 版本目录标识，例如 1.20.1-OptiFine_HD_U_I6
};

struct OptiFineCatalog {
    QString gameVersion;
    bool loaded = false;
    bool fromCache = false;
    QString error;
    QStringList notes;
    QVector<OptiFineBuild> builds;  // 保持官方下载页顺序：当前发行版在前

    const OptiFineBuild *build(const QString &build) const;
    const OptiFineBuild *recommended() const;
};

// 官方下载页。这是无法自动取得安装包时引导玩家访问的精确地址，也是目录数据的来源。
QUrl optiFineDownloadsUrl();

// 由游戏版本与构建标识构造发行版信息；标识不能安全地用作文件路径时返回无效对象。
OptiFineBuild optiFineBuild(const QString &gameVersion, const QString &build, bool preview = false);

// 解析官方下载页 HTML，只保留与 gameVersion 精确匹配的行。下载页把旧版与预览版
// 放在折叠区里，但原始 HTML 已包含全部行，因此不需要浏览器脚本。
bool parseOptiFineDownloadsHtml(const QByteArray &html, const QString &gameVersion,
                                OptiFineCatalog *catalog, QString *error = nullptr);

// 从官方下载页读取目录。取数失败时回落到 cacheDirectory 里上次保存的页面，并如实
// 说明；两者都不可用时返回 false，玩家仍可按官网指引选择本地安装包。
bool loadOptiFineCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                         const QString &cacheDirectory, OptiFineCatalog *catalog,
                         QString *error = nullptr);

// 已知的 Java 主版本要求；0 表示无法从版本标识判断，需以原版版本描述为准。
int optiFineJavaMajorHint(const QString &gameVersion);
