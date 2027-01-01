#include "versionlistmodel.h"

#include "i18n.h"

#include <QDate>
#include <QDateTime>
#include <QDebug>

namespace {

// 检索词：分区/行内标签的当前译文与内置原值、稳定英文别名与原始类型。
// 语言切换后由 refreshSearchText() 按当前语言重建，搜索词本身是玩家输入，不翻译。
QString searchAliases(VersionPartition partition, const QString &tagKey)
{
    QStringList words;
    auto addKey = [&words](const char *key) {
        words << i18n::source(key) << i18n::text(key);
    };
    switch (partition) {
    case VersionPartition::Release:
        addKey("install.version.partition.release");
        addKey("install.version.tag.release");
        addKey("install.version.search.releaseAlias");
        words << QStringLiteral("release");
        break;
    case VersionPartition::Snapshot:
        // 「快照」命中整个快照版分区（含预发布与候选）；细分标签由下面的 tag 别名命中。
        addKey("install.version.partition.snapshot");
        addKey("install.version.tag.snapshot");
        words << QStringLiteral("snapshot");
        if (tagKey == QStringLiteral("prerelease")) {
            addKey("install.version.tag.prerelease");
            words << QStringLiteral("prerelease");
        } else if (tagKey == QStringLiteral("rc")) {
            addKey("install.version.tag.candidate");
            words << QStringLiteral("rc");
        }
        break;
    case VersionPartition::OldVersion:
        // 「远古」命中整个远古分区；Alpha/Beta 只命中各自标签（与 rawType old_alpha/old_beta）。
        addKey("install.version.partition.old");
        addKey("install.version.search.oldAlias");
        words << QStringLiteral("old");
        if (tagKey == QStringLiteral("alpha")) words << QStringLiteral("alpha");
        if (tagKey == QStringLiteral("beta")) words << QStringLiteral("beta");
        break;
    case VersionPartition::AprilFools:
        addKey("install.version.partition.aprilfools");
        addKey("install.version.tag.aprilfools");
        addKey("install.version.search.aprilFoolsAlias");
        words << QStringLiteral("april") << QStringLiteral("aprilfools") << QStringLiteral("april fools");
        break;
    case VersionPartition::Other:
        addKey("install.version.partition.other");
        addKey("install.version.tag.other");
        words << QStringLiteral("other") << QStringLiteral("experimental");
        break;
    }
    // 当前行内标签（预发布/候选/愚人节版本等）与分区标签都参与检索。
    words << versionTagLabel(tagKey);
    return words.join(QLatin1Char(' '));
}

} // namespace

VersionListModel::VersionListModel(QObject *parent)
    : QAbstractListModel(parent)
{
    // 默认仅正式版展开；快照、远古、愚人节与其他默认折叠。
    m_userExpanded.insert(static_cast<int>(VersionPartition::Release));
    // 语言热切换：已加载清单的分区/类型标签与检索词随当前语言重算，不重新取数。
    if (I18n *context = I18n::instance())
        connect(context, &I18n::languageChanged, this, &VersionListModel::retranslate);
}

QString VersionListModel::formatReleaseDate(const QString &releaseTime) const
{
    return versionReleaseDate(releaseTime);
}

void VersionListModel::setVersions(const QVector<CatalogVersion> &versions,
                                   const QString &latestRelease,
                                   const QString &latestSnapshot)
{
    m_latestRelease = latestRelease;
    m_latestSnapshot = latestSnapshot;
    m_entries.clear();
    m_entries.reserve(versions.size());
    for (const auto &version : versions) {
        Entry entry;
        entry.version = version;
        entry.classification = VersionClassifier::classify(version);
        entry.releaseDate = formatReleaseDate(version.releaseTime);
        const auto &cls = entry.classification;
        // 类型过滤键：与分区/标签对应，供新建实例窗口按类型筛选。
        switch (cls.partition) {
        case VersionPartition::Release:
            entry.typeKeys << QStringLiteral("release");
            break;
        case VersionPartition::Snapshot:
            entry.typeKeys << QStringLiteral("snapshot");
            break;
        case VersionPartition::OldVersion:
            entry.typeKeys << QStringLiteral("old");
            if (cls.tagKey == QStringLiteral("alpha") || cls.tagKey == QStringLiteral("beta"))
                entry.typeKeys << cls.tagKey;
            break;
        case VersionPartition::AprilFools:
            entry.typeKeys << QStringLiteral("aprilfools");
            break;
        case VersionPartition::Other:
            entry.typeKeys << QStringLiteral("experimental") << QStringLiteral("other");
            break;
        }
        m_entries.append(entry);
    }
    refreshSearchText();
    // 重新载入清单时清空搜索，完整列表按清单顺序展示；用户折叠状态保留。
    m_search.clear();
    m_searchExpanded.clear();
    rebuild();
    emit changed();
}

void VersionListModel::setCatalog(const Catalog &catalog)
{
    setVersions(catalog.versions, catalog.latestRelease, catalog.latestSnapshot);
}

void VersionListModel::clear()
{
    m_entries.clear();
    m_rows.clear();
    m_latestRelease.clear();
    m_latestSnapshot.clear();
    m_search.clear();
    m_searchExpanded.clear();
    m_typeFilter.clear();
    m_visibleVersions = 0;
    m_userExpanded.clear();
    m_userExpanded.insert(static_cast<int>(VersionPartition::Release));
    beginResetModel();
    endResetModel();
    emit changed();
}

void VersionListModel::refreshSearchText()
{
    // 版本号与原始 type 是原始数据；类型词包含内置原值、当前译文与稳定英文别名。
    for (auto &entry : m_entries) {
        const auto &cls = entry.classification;
        QStringList parts;
        parts << entry.version.id << entry.version.type << cls.partitionKey << cls.tagKey
              << searchAliases(cls.partition, cls.tagKey);
        entry.searchText = parts.join(QLatin1Char(' ')).toLower();
    }
}

bool VersionListModel::matches(const Entry &entry, const QStringList &tokens) const
{
    for (const auto &token : tokens) {
        if (!entry.searchText.contains(token)) return false;
    }
    return true;
}

bool VersionListModel::matchesType(const Entry &entry) const
{
    if (!filterActive()) return true;
    for (const auto &key : m_typeFilter) {
        if (entry.typeKeys.contains(key)) return true;
    }
    return false;
}

bool VersionListModel::partitionExpanded(VersionPartition partition) const
{
    const int key = static_cast<int>(partition);
    // 搜索或类型过滤期间，命中的分区默认全部展开；折叠只作本次临时状态。
    if (searchActive() || !m_typeFilter.isEmpty()) return m_searchExpanded.value(key, true);
    return m_userExpanded.contains(key);
}

QVector<VersionListModel::Row> VersionListModel::computedRows(int *visibleVersions) const
{
    QVector<Row> rows;
    int visible = 0;
    const bool searching = searchActive();
    const bool filtering = filterActive();
    QStringList tokens;
    if (searching) {
        // 搜索不区分大小写：匹配文本与查询词都转小写后比较。
        for (const auto &token : m_search.split(QLatin1Char(' '), Qt::SkipEmptyParts))
            tokens << token.toLower();
    }
    for (const auto partition : VersionClassifier::partitionOrder()) {
        QVector<int> matched;
        for (int index = 0; index < m_entries.size(); ++index) {
            const auto &entry = m_entries.at(index);
            if (entry.classification.partition != partition) continue;
            if (filtering && !matchesType(entry)) continue;
            if (searching && !matches(entry, tokens)) continue;
            matched.append(index);
        }
        if (matched.isEmpty()) continue;
        // 空分区（搜索后无命中或清单本就没有）不显示分区头。
        Row header;
        header.header = true;
        header.partition = partition;
        header.count = matched.size();
        header.expanded = partitionExpanded(partition);
        rows.append(header);
        visible += matched.size();
        if (!header.expanded) continue;
        // 分区内保持清单顺序（新 -> 旧）。
        for (const int index : matched) {
            Row row;
            row.header = false;
            row.partition = partition;
            row.entry = index;
            rows.append(row);
        }
    }
    if (visibleVersions) *visibleVersions = visible;
    return rows;
}

void VersionListModel::rebuild()
{
    int visible = 0;
    const auto rows = computedRows(&visible);
    beginResetModel();
    m_rows = rows;
    m_visibleVersions = visible;
    endResetModel();
}

void VersionListModel::retranslate()
{
    // 只重算文案与检索词；搜索词、类型过滤与折叠状态保持不变，不重新取清单。
    refreshSearchText();
    int visible = 0;
    const auto rows = computedRows(&visible);
    bool sameShape = rows.size() == m_rows.size();
    if (sameShape) {
        for (int i = 0; i < rows.size(); ++i) {
            const auto &next = rows.at(i);
            const auto &current = m_rows.at(i);
            if (next.header != current.header || next.partition != current.partition
                || next.entry != current.entry || next.count != current.count
                || next.expanded != current.expanded) {
                sameShape = false;
                break;
            }
        }
    }
    if (sameShape) {
        m_rows = rows;
        m_visibleVersions = visible;
        if (!m_rows.isEmpty()) {
            emit dataChanged(index(0), index(m_rows.size() - 1),
                             {Qt::DisplayRole, Qt::ToolTipRole, PartitionLabelRole, LabelRole,
                              TagRole});
        }
    } else {
        beginResetModel();
        m_rows = rows;
        m_visibleVersions = visible;
        endResetModel();
    }
    emit changed();
}

void VersionListModel::toggleSection(const QString &partitionKey)
{
    VersionPartition partition = VersionPartition::Other;
    if (!VersionClassifier::parsePartition(partitionKey, &partition)) return;
    toggleSection(partition);
}

void VersionListModel::toggleSection(VersionPartition partition)
{
    const int key = static_cast<int>(partition);
    if (searchActive() || !m_typeFilter.isEmpty()) {
        // 搜索或类型过滤期间只改变本次临时展开状态，不改写用户原来的折叠记忆。
        m_searchExpanded.insert(key, !m_searchExpanded.value(key, true));
    } else if (m_userExpanded.contains(key)) {
        m_userExpanded.remove(key);
    } else {
        m_userExpanded.insert(key);
    }
    rebuild();
    emit changed();
}

void VersionListModel::setSearch(const QString &text)
{
    const auto normalized = text.trimmed();
    if (normalized == m_search) return;
    m_search = normalized;
    // 新的搜索重新自动展开命中分区；清空搜索后回到用户折叠状态。
    m_searchExpanded.clear();
    rebuild();
    emit changed();
}

void VersionListModel::setTypeFilter(const QStringList &keys)
{
    static const QSet<QString> known = {
        QStringLiteral("release"), QStringLiteral("snapshot"), QStringLiteral("alpha"),
        QStringLiteral("beta"), QStringLiteral("old"), QStringLiteral("aprilfools"),
        QStringLiteral("experimental"), QStringLiteral("other"),
    };
    QStringList normalized;
    bool all = false;
    for (const auto &raw : keys) {
        const auto key = raw.trimmed().toLower();
        if (key.isEmpty()) continue;
        if (key == QStringLiteral("all")) {
            all = true;
            continue;
        }
        if (!known.contains(key) || normalized.contains(key)) continue;
        normalized << key;
    }
    if (all) normalized.clear();
    normalized.sort();
    if (normalized == m_typeFilter) return;
    m_typeFilter = normalized;
    // 新的过滤重新自动展开命中分区；清空过滤后回到用户折叠状态。
    m_searchExpanded.clear();
    rebuild();
    emit changed();
}

void VersionListModel::setInstalledVersions(const QStringList &ids)
{
    m_installed = QSet<QString>(ids.begin(), ids.end());
    if (!m_rows.isEmpty())
        emit dataChanged(index(0), index(m_rows.size() - 1), {InstalledRole});
    emit changed();
}

void VersionListModel::setInstalledVersion(const QString &id, bool installed)
{
    if (installed) m_installed.insert(id);
    else m_installed.remove(id);
    if (!m_rows.isEmpty())
        emit dataChanged(index(0), index(m_rows.size() - 1), {InstalledRole});
    emit changed();
}

QStringList VersionListModel::expandedPartitions() const
{
    QStringList keys;
    for (const auto &row : m_rows) {
        if (row.header && row.expanded)
            keys << VersionClassifier::partitionKey(row.partition);
    }
    return keys;
}

QVariantMap VersionListModel::get(int row) const
{
    QVariantMap map;
    const auto roles = roleNames();
    for (auto it = roles.constBegin(); it != roles.constEnd(); ++it)
        map.insert(QString::fromUtf8(it.value()), data(index(row, 0), it.key()));
    return map;
}

int VersionListModel::rowOfVersion(const QString &id) const
{
    for (int row = 0; row < m_rows.size(); ++row) {
        const auto &entry = m_rows.at(row);
        if (entry.header || entry.entry < 0 || entry.entry >= m_entries.size()) continue;
        if (m_entries.at(entry.entry).version.id == id) return row;
    }
    return -1;
}

int VersionListModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid()) return 0;
    return m_rows.size();
}

QVariant VersionListModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size()) return {};
    const auto &row = m_rows.at(index.row());
    if (row.header) {
        const auto label = VersionClassifier::partitionLabel(row.partition);
        switch (role) {
        case Qt::DisplayRole:
        case LabelRole:
        case PartitionLabelRole:
            return label;
        case TypeRole: return QStringLiteral("header");
        case PartitionRole: return VersionClassifier::partitionKey(row.partition);
        case CountRole: return row.count;
        case ExpandedRole: return row.expanded;
        case LatestReleaseRole:
        case LatestSnapshotRole:
        case InstalledRole:
            return false;
        case VersionIdRole:
        case TagRole:
        case TagKeyRole:
        case ReleaseDateRole:
        case RawTypeRole:
            return QString();
        default:
            return {};
        }
    }
    if (row.entry < 0 || row.entry >= m_entries.size()) return {};
    const auto &entry = m_entries.at(row.entry);
    const auto &version = entry.version;
    const auto &cls = entry.classification;
    // 标签按稳定键在读取时求值：已加载版本模型随语言热切换重译，不依赖加载时的译文。
    const auto partitionLabel = VersionClassifier::partitionLabel(cls.partition);
    const auto tagLabel = versionTagLabel(cls.tagKey);
    switch (role) {
    case Qt::DisplayRole:
    case VersionIdRole:
        return version.id;
    case Qt::ToolTipRole: {
        QStringList parts{version.id, tagLabel};
        if (!entry.releaseDate.isEmpty()) parts << entry.releaseDate;
        return parts.join(QStringLiteral(" · "));
    }
    case TypeRole: return QStringLiteral("version");
    case PartitionRole: return cls.partitionKey;
    case PartitionLabelRole: return partitionLabel;
    case LabelRole:
    case TagRole:
        return tagLabel;
    case TagKeyRole: return cls.tagKey;
    case CountRole: return 0;
    case ExpandedRole: return false;
    case ReleaseDateRole: return entry.releaseDate;
    case LatestReleaseRole: return !m_latestRelease.isEmpty() && version.id == m_latestRelease;
    case LatestSnapshotRole: return !m_latestSnapshot.isEmpty() && version.id == m_latestSnapshot;
    case InstalledRole: return m_installed.contains(version.id);
    case RawTypeRole: return cls.rawType;
    default:
        return {};
    }
}

QHash<int, QByteArray> VersionListModel::roleNames() const
{
    return {
        {TypeRole, "type"},
        {PartitionRole, "partition"},
        {PartitionLabelRole, "partitionLabel"},
        {LabelRole, "label"},
        {CountRole, "count"},
        {ExpandedRole, "expanded"},
        {VersionIdRole, "versionId"},
        {TagRole, "tag"},
        {TagKeyRole, "tagKey"},
        {ReleaseDateRole, "releaseDate"},
        {LatestReleaseRole, "isLatestRelease"},
        {LatestSnapshotRole, "isLatestSnapshot"},
        {InstalledRole, "installed"},
        {RawTypeRole, "rawType"},
    };
}
