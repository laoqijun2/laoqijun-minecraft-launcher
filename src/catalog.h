#pragma once

#include "download.h"

#include <QByteArray>
#include <QFuture>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>
#include <functional>

// 官方版本清单（Mojang 的 version_manifest_v2.json）中的一个游戏版本。
// id 保留原始版本标识，不重写大小写、空格或标点，例如 "3D Shareware v1.34"。
struct CatalogVersion {
    QString id;
    QString type;  // release / snapshot / old_alpha / old_beta，未知类型保留原始值
    QUrl url;
    QString releaseTime;
    QString sha1;
};

struct Catalog {
    QString latestRelease;
    QString latestSnapshot;
    QVector<CatalogVersion> versions;
    bool fromCache = false;
    QStringList notes;
    QString error;
    // 稳定键消息：error/notes 为创建时的译文，已保存的清单在语言切换后按消息重译。
    i18n::Message errorMessage;
    QVector<i18n::Message> noteMessages;

    bool ok() const { return error.isEmpty(); }
};

// 取数接缝：启动器与自动化测试通过同一个接口取数。
// 成功时写入响应体并返回 true；失败时返回 false 并写入可展示的错误说明。
// 测试注入录制好的响应，不联网；真实启动器使用 httpFetch()。
using CatalogFetch = DownloadJsonFetch;

// 默认取数实现：用 Qt Network 做一次 HTTP(S) GET。
// 实现单独放在 catalogfetch.cpp，只有真实启动器链接它，自动化测试不链接。
CatalogFetch httpFetch();

// 版本清单与版本描述落盘到应用数据目录，测试通过 qputenv("XDG_DATA_HOME", ...) 隔离。
struct CatalogCache {
    QString directory;

    static CatalogCache defaults();
    QString manifestFile() const;
    QString versionFile(const CatalogVersion &version) const;
};

// 安装预览中的一类内容，例如客户端、依赖库或资源。
struct PreviewCategory {
    QString name;
    int count = 0;             // 声明的条目数，0 表示版本没有这项内容
    qint64 bytes = -1;         // 声明大小合计，-1 表示版本描述未声明
    int reusable = 0;          // 现有游戏目录中已存在且大小相符的条目数
    qint64 reusableBytes = 0;
    int unknown = 0;           // 大小或地址未确定的条目数
};

// 选择版本后可以核对、但不会安装任何内容的预览。
struct VersionPreview {
    QString id;
    QString type;
    bool loaded = false;       // 版本描述已成功读取并解析
    QString error;             // 读取失败时说明原因，界面据此提供重试
    i18n::Message errorMessage;  // 稳定键消息；外部取数错误用 Message::raw 原样直通
    bool fromCache = false;

    // 锁定来源无法提供版本描述时，预览在此暂停：列出锁定来源、失败原因与
    // 可执行的恢复动作（重试或仅为该元数据临时改用另一来源）。
    bool gated = false;
    QString gateCategory;      // 机器值（内置简中原值），展示时用 installCategoryDisplayName()
    QString gateError;
    i18n::Message gateErrorMessage;  // 稳定键消息；外部取数错误用 Message::raw 原样直通
    QStringList recovery;
    QVector<i18n::Message> recoveryMessages;

    bool javaDeclared = false;
    int javaMajor = 0;
    QString javaComponent;

    QVector<PreviewCategory> categories;  // 客户端、依赖库、资源索引、资源对象、日志配置
    QString clientPath;
    qint64 clientBytes = -1;
    QString assetIndexId;
    qint64 assetIndexBytes = -1;
    qint64 assetsBytes = -1;
    QString loggingPath;
    qint64 loggingBytes = -1;

    qint64 totalBytes = -1;    // 已声明大小的合计，未声明项不计入
    qint64 reusableBytes = 0;
    qint64 downloadBytes = -1; // 预计下载量 = totalBytes - reusableBytes
    int unknownItems = 0;
    QStringList unknown;       // 明确标出的未知项
    QStringList notes;
    // 未知项与说明的稳定键消息；来自加载器/历史兜底等外部模块的说明用 Message::raw 直通。
    QVector<i18n::Message> unknownMessages;
    QVector<i18n::Message> noteMessages;

    // 选定加载器时的分层信息。loaderError 非空表示所选加载器不可用，界面不得开始安装。
    QString loaderFamily;          // 例如 Fabric Loader；空表示原版预览
    QString loaderBuild;
    QString loaderFullId;
    QString loaderVersionDirectory;
    QString loaderError;
    i18n::Message loaderErrorMessage;  // 稳定键消息；加载器模块返回的文本用 Message::raw 直通

    const PreviewCategory *category(const QString &name) const;
};

// 界面与测试共用的取数配置。
struct CatalogSetup {
    CatalogFetch fetch;
    CatalogCache cache;
    QString reuseRoot;  // 现有游戏目录；为空时不做复用判断
    DownloadSourcePolicy source;  // 版本清单与版本描述使用的来源策略
    bool allowMetadataSourceSwitch = false;  // 玩家已授权仅为元数据临时换源
};

// 后台读取官方版本清单。取数成功时更新缓存；取数失败而缓存可用时回落到缓存，
// 两者都不可用时返回带 error 的结果，界面可重试。
QFuture<Catalog> loadCatalog(CatalogFetch fetch, const CatalogCache &cache,
                             DownloadSourcePolicy source = {});

// 后台读取并解析所选版本描述，生成安装预览。只读取版本描述与现有文件，
// 不下载、不安装、不修改任何游戏文件。
QFuture<VersionPreview> previewVersion(const CatalogVersion &version, CatalogFetch fetch,
                                       const CatalogCache &cache, const QString &reuseRoot,
                                       const QString &loaderFamily = {},
                                       const QString &loaderBuild = {},
                                       const QString &gameRoot = {},
                                       DownloadSourcePolicy source = {},
                                       bool allowMetadataSourceSwitch = false);
