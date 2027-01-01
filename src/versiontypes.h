#pragma once

#include "catalog.h"

#include <QString>
#include <QStringList>
#include <QVector>

// 版本分区（下载页左侧版本列表的分组）与行内类型标签。
// 分区顺序固定为：正式版、快照版、远古版本、愚人节版本、其他。
enum class VersionPartition {
    Release,      // 正式版
    Snapshot,     // 快照版（含预发布、候选、普通快照）
    OldVersion,   // 远古版本（Alpha / Beta）
    AprilFools,   // 愚人节版本
    Other,        // 未知类型
};

// 一个版本的分区与行内标签。不修改原始 CatalogVersion 的 type 字段。
struct VersionClassification {
    VersionPartition partition = VersionPartition::Other;
    QString partitionKey;    // release / snapshot / old / aprilfools / other
    QString partitionLabel;  // 正式版 / 快照版 / 远古版本 / 愚人节版本 / 其他
    QString tagKey;          // release / snapshot / prerelease / rc / alpha / beta / aprilfools / other
    QString tagLabel;        // 正式版 / 快照 / 预发布 / 候选 / Alpha / Beta / 愚人节版本 / 其他
    bool aprilFools = false;
    QString rawType;         // 清单里的原始 type 值
};

// 版本分类器：纯函数，无界面与网络依赖。
// 分类规则（按顺序）：
// 1. 愚人节静态名单命中者归入愚人节版本，并从正式/快照/远古中剥离；
// 2. type=release -> 正式版；
// 3. type=snapshot -> 快照版：id 含 -preN/-pre-N 标「预发布」，含 -rcN/-rc-N 标「候选」，
//    其余标「快照」；
// 4. type=old_alpha -> 远古版本，标 Alpha；type=old_beta -> 远古版本，标 Beta；
// 5. 其余未知类型归「其他」，标签也显示「其他」，原始 type 保留在 rawType。
class VersionClassifier {
public:
    // 愚人节版本静态名单（精确字符串匹配，区分大小写与空格）。
    // 来源：Mojang 官方版本清单 https://piston-meta.mojang.com/mc/game/version_manifest_v2.json
    // （2026-12-25 取数核对，共 936 个版本）。核对方法：在清单中筛选 releaseTime 落在
    // 4 月 1 日附近（前后一两天）的 snapshot/release 条目，逐个人工确认是否为愚人节版本；
    // 例如 24w14a 为 2024-04-03 的普通快照，不算愚人节版本。
    // 更新方法：清单新增 4 月 1 日附近的版本时，核对官方公告/社区记录后加入本表；
    // 26w14a（2026-04-01，清单 type=snapshot）尚未人工复核，复核后如需调整请改这里。
    static const QStringList &aprilFoolsIds();
    static bool isAprilFools(const QString &id);

    static VersionClassification classify(const CatalogVersion &version);
    static VersionClassification classify(const QString &id, const QString &type);

    // 固定分区顺序：正式版、快照版、远古版本、愚人节版本、其他。
    static QVector<VersionPartition> partitionOrder();
    static QString partitionKey(VersionPartition partition);
    static QString partitionLabel(VersionPartition partition);
    static bool parsePartition(const QString &key, VersionPartition *partition);
};

// 便捷函数，等价于 VersionClassifier 的静态方法。
QString versionPartitionKey(VersionPartition partition);
QString versionPartitionLabel(VersionPartition partition);

// 行内类型标签（稳定 tagKey -> 当前界面语言文案）；Alpha/Beta 为固定名称，不翻译。
// 读取时按当前语言求值，供已加载的版本列表在语言热切换后重新渲染。
QString versionTagLabel(const QString &tagKey);

// 清单 releaseTime（ISO 8601，带时区）转本地日期 yyyy-MM-dd；无法解析时回落到日期前缀或空字符串。
QString versionReleaseDate(const QString &releaseTime);
