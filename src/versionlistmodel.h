#pragma once

#include "catalog.h"
#include "versiontypes.h"

#include <QAbstractListModel>
#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

// 下载页版本列表模型：把官方版本清单变成「分区头 + 版本行」的扁平列表，
// 供 QML ListView 直接虚拟化展示。
//
// 行类型由 TypeRole 区分：
// - header：每个非空分区一个头，带分区名、数量、展开状态；
// - version：版本行，带版本号、类型标签、发布日期、最新正式版/最新快照标记、已安装标记。
//
// 折叠：默认仅正式版展开；toggleSection() 改变用户折叠状态并记住（本次会话）。
// 搜索：setSearch() 不区分大小写匹配版本号，也可匹配类型词（如「快照」「预发布」「候选」
// 「Alpha」「Beta」「愚人节」「正式版」以及 release/snapshot 等英文词）；多个词以空格分隔
// 时全部命中才算匹配。搜索时命中分区自动展开、空分区隐藏；搜索期间对分区头的折叠操作
// 只影响本次搜索，不改写用户原来的折叠状态；清空搜索后恢复用户折叠状态。
// 分区内保持清单顺序（新 -> 旧），分区按固定顺序：正式版、快照版、远古版本、愚人节版本、其他。
// 类型过滤（供新建实例窗口等按类型筛选；缺省为空 = 全部，不改变下载页原有行为）：
// 过滤键 release（正式版）、snapshot（快照，含预发布/候选）、beta、alpha、old（全部远古）、
// aprilfools（愚人节）、experimental（实验/未知类型，含 other 别名）。
// 过滤生效时命中的分区默认自动展开，折叠操作只影响本次过滤，不改写用户折叠记忆；
// 搜索期间过滤不生效（搜索覆盖全部类型），清空搜索后恢复所选过滤。
class VersionListModel : public QAbstractListModel {
    Q_OBJECT
    // 清单中的版本总数（不受搜索影响）。
    Q_PROPERTY(int versionCount READ versionCount NOTIFY changed)
    // 当前可见的版本行数（搜索命中数）。
    Q_PROPERTY(int visibleVersionCount READ visibleVersionCount NOTIFY changed)
    // 当前搜索词（已去除首尾空白）。
    Q_PROPERTY(QString search READ search NOTIFY changed)
    // 当前列表是否没有任何版本行（搜索无结果或清单为空）。
    Q_PROPERTY(bool empty READ isEmpty NOTIFY changed)
    // 清单本身是否为空（未加载或空清单）。
    Q_PROPERTY(bool catalogEmpty READ catalogEmpty NOTIFY changed)
    // 是否正在搜索（搜索词非空）。
    Q_PROPERTY(bool searchActive READ searchActive NOTIFY changed)
    // 当前类型过滤键（空 = 全部）。搜索期间仍保留所选过滤，清空搜索后恢复生效。
    Q_PROPERTY(QStringList typeFilter READ typeFilter NOTIFY changed)

public:
    enum Roles {
        TypeRole = Qt::UserRole + 1,  // "header" 或 "version"
        PartitionRole,                // 分区键：release / snapshot / old / aprilfools / other
        PartitionLabelRole,           // 分区名：正式版 / 快照版 / 远古版本 / 愚人节版本 / 其他
        LabelRole,                    // 分区头：分区名；版本行：类型标签（正式版/快照/预发布/...）
        CountRole,                    // 分区头：当前可见版本数；版本行：0
        ExpandedRole,                 // 分区头：是否展开；版本行：false
        VersionIdRole,                // 版本行：版本号；分区头：空
        TagRole,                      // 版本行：类型标签；分区头：空
        TagKeyRole,                   // 版本行：类型标签键；分区头：空
        ReleaseDateRole,              // 版本行：yyyy-MM-dd 本地日期；分区头：空
        LatestReleaseRole,            // 版本行：是否最新正式版
        LatestSnapshotRole,           // 版本行：是否最新快照
        InstalledRole,                // 版本行：是否已安装（预留，默认 false）
        RawTypeRole,                  // 版本行：清单原始 type；分区头：空
    };
    Q_ENUM(Roles)

    explicit VersionListModel(QObject *parent = nullptr);

    // 设置清单内容。latestRelease / latestSnapshot 是清单的 latest 标记对应的版本号。
    void setVersions(const QVector<CatalogVersion> &versions, const QString &latestRelease,
                     const QString &latestSnapshot);
    void setCatalog(const Catalog &catalog);
    void clear();

    // 切换分区折叠状态。搜索期间切换的是本次搜索的临时状态，搜索清空后恢复用户状态。
    Q_INVOKABLE void toggleSection(const QString &partitionKey);
    void toggleSection(VersionPartition partition);
    // 设置搜索词；空字符串恢复完整列表与用户折叠状态。
    Q_INVOKABLE void setSearch(const QString &text);
    // 预留扩展：标记已安装版本；不改变排序与分区。
    Q_INVOKABLE void setInstalledVersions(const QStringList &ids);
    Q_INVOKABLE void setInstalledVersion(const QString &id, bool installed);

    // 设置类型过滤键（见类注释）；空列表或含 all 表示全部。未知键忽略；重复键去重。
    Q_INVOKABLE void setTypeFilter(const QStringList &keys);
    // 过滤是否正在生效（非空且当前不在搜索中）。
    Q_INVOKABLE bool filterActive() const { return m_typeFilter.size() > 0 && m_search.size() == 0; }
    QStringList typeFilter() const { return m_typeFilter; }

    int versionCount() const { return m_entries.size(); }
    int visibleVersionCount() const { return m_visibleVersions; }
    QString search() const { return m_search; }
    bool isEmpty() const { return m_rows.isEmpty(); }
    bool catalogEmpty() const { return m_entries.isEmpty(); }
    bool searchActive() const { return !m_search.isEmpty(); }

    // 语言热切换后按稳定状态重算分区/类型标签与检索词，保留搜索词、类型过滤与折叠状态；
    // 已加载的清单不重新取数。
    void retranslate();

    // 当前展开的分区键（含搜索时的临时展开状态）。
    Q_INVOKABLE QStringList expandedPartitions() const;
    // 读取某一行的全部角色，供 QML 做详情或选中判断。
    Q_INVOKABLE QVariantMap get(int row) const;
    // 版本行所在的行号；不在当前可见列表时返回 -1。
    Q_INVOKABLE int rowOfVersion(const QString &id) const;

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

signals:
    void changed();

private:
    struct Entry {
        CatalogVersion version;
        VersionClassification classification;
        QString releaseDate;
        QString searchText;  // 小写的搜索匹配文本（版本号 + 类型词 + 别名）
        QStringList typeKeys;  // 类型过滤键：release / snapshot / alpha / beta / aprilfools / experimental
    };
    struct Row {
        bool header = false;
        VersionPartition partition = VersionPartition::Other;
        int entry = -1;  // 版本行在 m_entries 中的下标
        int count = 0;   // 分区头：当前可见版本数
        bool expanded = false;
    };

    bool matches(const Entry &entry, const QStringList &tokens) const;
    bool matchesType(const Entry &entry) const;
    bool partitionExpanded(VersionPartition partition) const;
    void refreshSearchText();
    QVector<Row> computedRows(int *visibleVersions) const;
    void rebuild();
    QString formatReleaseDate(const QString &releaseTime) const;

    QVector<Entry> m_entries;
    QVector<Row> m_rows;
    QSet<int> m_userExpanded;    // 用户在无搜索状态下的展开分区
    QHash<int, bool> m_searchExpanded;  // 搜索期间的临时展开状态（未记录时默认展开）
    QSet<QString> m_installed;
    QStringList m_typeFilter;  // 空 = 全部；按过滤键筛选版本
    QString m_latestRelease;
    QString m_latestSnapshot;
    QString m_search;
    int m_visibleVersions = 0;
};
