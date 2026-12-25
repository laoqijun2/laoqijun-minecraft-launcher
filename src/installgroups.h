#pragma once

#include "catalog.h"

#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

// 安装清单分组：把 VersionPreview::categories 映射为玩家可读的「必需项 / 附加组件 /
// 已可复用」视图，QML 只负责展示，不重复计算。纯函数，无界面与网络依赖。
//
// 分组与说明句：
//   必需项·游戏本体：客户端、依赖库（含原生库）
//   必需项·游戏资源：资源索引、资源对象
//   必需项·运行环境：Java 运行时、日志配置
//   附加组件（可选）：模组加载器及其依赖库、加载器版本配置、OptiFine 安装包等
//   已可复用：按类别列出可复用条目数与字节（来源为现有游戏目录或任务缓存）
// 每个条目保留原始 PreviewCategory 名称（categories），并带名称、说明句、条目数、
// 大小、可复用数/字节与未知数。

// 字节数文本：未知（<0）显示「未知」；否则按 1024 进制显示 1 位小数。
QString formatInstallSize(qint64 bytes);

struct InstallGroupItem {
    QString key;                 // client / libraries / asset-index / assets / logging / java / ...
    QString name;                // 玩家可读名称，例如「客户端」
    QString description;         // 一句说明
    QStringList categories;      // 原始 PreviewCategory 名称，例如「客户端」「Fabric 依赖库」
    int count = 0;               // 条目数
    qint64 bytes = -1;           // 大小合计；-1 表示未知
    int reusable = 0;            // 可复用条目数
    qint64 reusableBytes = 0;    // 可复用字节数
    int unknown = 0;             // 大小或地址未知的条目数
    bool optional = false;       // 是否属于附加组件（玩家可选）

    // 预计下载字节：已知大小时为 max(0, bytes - reusableBytes)；未知大小为 0（计入 unknown）。
    qint64 downloadBytes() const;
    // 例如「2 项 · 30.0 MB（可复用 1 项，10.0 MB）」「1 项 · 大小未知」。
    QString summaryText() const;
    QVariantMap toVariantMap() const;
};

struct InstallGroup {
    QString key;        // game / assets / runtime / addons / reusable
    QString title;      // 必需项·游戏本体 / 必需项·游戏资源 / 必需项·运行环境 / 附加组件（可选）/ 已可复用
    QString description;
    bool optional = false;
    QVector<InstallGroupItem> items;

    // 分组汇总（由条目累加）。
    int count = 0;
    qint64 bytes = 0;           // 已知大小合计
    int reusable = 0;
    qint64 reusableBytes = 0;
    int unknown = 0;
    qint64 downloadBytes = 0;

    QString summaryText() const;
    QVariantMap toVariantMap() const;
};

struct InstallGroups {
    QVector<InstallGroup> groups;  // 顺序：游戏本体、游戏资源、运行环境、附加组件、已可复用
    // 汇总：预计下载 / 已可复用 / 未知。
    qint64 totalBytes = 0;           // 已知大小合计
    qint64 expectedDownloadBytes = 0;
    qint64 reusableBytes = 0;
    int reusableFiles = 0;
    int unknownItems = 0;
    int fileCount = 0;
    QVariantMap categoryMap;         // 原始类别名 -> { group, groupTitle, item, itemName }

    bool hasUnknown() const { return unknownItems > 0; }
    const InstallGroup *group(const QString &key) const;
    const InstallGroupItem *item(const QString &key) const;
    QString summaryText() const;  // 例如「预计下载 960 B · 已可复用 100 B」
    QVariantMap toVariantMap() const;
    QVariantList toGroupList() const;  // 与 toVariantMap().value("groups") 相同
};

// 生成安装分组的输入：版本预览（必填）+ 加载器 / OptiFine / Java 的选择信息。
struct InstallGroupInput {
    VersionPreview preview;
    QString loaderFamily;       // 例如「Fabric Loader」；空表示原版或未知
    QString loaderBuild;
    // OptiFine：启用时若预览中没有 OptiFine 类别，会合成一个「OptiFine 安装包」条目。
    bool optiFineEnabled = false;
    QString optiFineDisplay;    // 例如「HD U I6」
    QString optiFineFileName;   // 例如「OptiFine_1.20.1_HD_U_I6.jar」
    qint64 optiFinePackageBytes = -1;  // -1 表示尚未取得本地包，大小未知
    bool optiFinePackageCached = false; // 任务管理缓存中已核对，可复用
    bool optiFinePackageLocal = false;  // 玩家选择了本地安装包（不计下载）
    // Java：预览未声明 Java 类别时，按 Java 要求合成一个「Java 运行时」条目。
    bool javaRequired = false;  // 通常取 preview.javaDeclared
    int javaMajor = 0;
    QString javaComponent;
    bool javaReusable = false;  // 本机已有满足要求的 Java，可复用
    QString javaReuseText;      // 例如「Java 17.0.21.1」
};

// 构建安装清单分组。
InstallGroups buildInstallGroups(const InstallGroupInput &input);
