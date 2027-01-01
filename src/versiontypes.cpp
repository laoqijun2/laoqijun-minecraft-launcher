#include "versiontypes.h"

#include "i18n.h"

#include <QDate>
#include <QDateTime>
#include <QRegularExpression>

const QStringList &VersionClassifier::aprilFoolsIds()
{
    // 精确字符串集合：清单里的版本标识保持原样（大小写、空格、标点都不改）。
    // 来源与更新方法见 versiontypes.h 的说明。
    static const QStringList ids{
        QStringLiteral("15w14a"),
        QStringLiteral("1.RV-Pre1"),
        QStringLiteral("3D Shareware v1.34"),
        QStringLiteral("20w14infinite"),
        QStringLiteral("22w13oneblockatatime"),
        QStringLiteral("23w13a_or_b"),
        QStringLiteral("24w14potato"),
        QStringLiteral("25w14craftmine"),
        QStringLiteral("26w14a"),  // 2026-04-01，待人工复核
    };
    return ids;
}

bool VersionClassifier::isAprilFools(const QString &id)
{
    // 用精确集合成员判断，不做前缀/正则匹配，避免误伤同名的普通快照。
    return aprilFoolsIds().contains(id);
}

VersionClassification VersionClassifier::classify(const CatalogVersion &version)
{
    return classify(version.id, version.type);
}

VersionClassification VersionClassifier::classify(const QString &id, const QString &type)
{
    VersionClassification result;
    result.rawType = type;
    result.aprilFools = isAprilFools(id);
    if (result.aprilFools) {
        // 愚人节版本优先于清单 type：名单里都是 snapshot，但个别年份可能被标成
        // release 或 old_alpha，统一从正式/快照/远古中剥离。
        result.partition = VersionPartition::AprilFools;
        result.partitionKey = partitionKey(result.partition);
        result.partitionLabel = partitionLabel(result.partition);
        result.tagKey = QStringLiteral("aprilfools");
        result.tagLabel = versionTagLabel(result.tagKey);
        return result;
    }
    if (type == QStringLiteral("release")) {
        result.partition = VersionPartition::Release;
        result.tagKey = QStringLiteral("release");
        result.tagLabel = versionTagLabel(result.tagKey);
    } else if (type == QStringLiteral("snapshot")) {
        result.partition = VersionPartition::Snapshot;
        // 预发布与候选按版本标识区分：1.20-pre1 / 1.20-pre-1 / 1.20-rc1 / 1.20-rc-1。
        static const QRegularExpression preRelease(QStringLiteral("-pre-?\\d+"));
        static const QRegularExpression candidate(QStringLiteral("-rc-?\\d+"));
        if (preRelease.match(id).hasMatch()) {
            result.tagKey = QStringLiteral("prerelease");
            result.tagLabel = versionTagLabel(result.tagKey);
        } else if (candidate.match(id).hasMatch()) {
            result.tagKey = QStringLiteral("rc");
            result.tagLabel = versionTagLabel(result.tagKey);
        } else {
            result.tagKey = QStringLiteral("snapshot");
            result.tagLabel = versionTagLabel(result.tagKey);
        }
    } else if (type == QStringLiteral("old_alpha")) {
        result.partition = VersionPartition::OldVersion;
        result.tagKey = QStringLiteral("alpha");
        result.tagLabel = versionTagLabel(result.tagKey);
    } else if (type == QStringLiteral("old_beta")) {
        result.partition = VersionPartition::OldVersion;
        result.tagKey = QStringLiteral("beta");
        result.tagLabel = versionTagLabel(result.tagKey);
    } else {
        result.partition = VersionPartition::Other;
        result.tagKey = QStringLiteral("other");
        result.tagLabel = versionTagLabel(result.tagKey);
    }
    result.partitionKey = partitionKey(result.partition);
    result.partitionLabel = partitionLabel(result.partition);
    return result;
}

QVector<VersionPartition> VersionClassifier::partitionOrder()
{
    return {VersionPartition::Release, VersionPartition::Snapshot, VersionPartition::OldVersion,
            VersionPartition::AprilFools, VersionPartition::Other};
}

QString VersionClassifier::partitionKey(VersionPartition partition)
{
    switch (partition) {
    case VersionPartition::Release: return QStringLiteral("release");
    case VersionPartition::Snapshot: return QStringLiteral("snapshot");
    case VersionPartition::OldVersion: return QStringLiteral("old");
    case VersionPartition::AprilFools: return QStringLiteral("aprilfools");
    case VersionPartition::Other: break;
    }
    return QStringLiteral("other");
}

QString VersionClassifier::partitionLabel(VersionPartition partition)
{
    switch (partition) {
    case VersionPartition::Release: return i18n::text("install.version.partition.release");
    case VersionPartition::Snapshot: return i18n::text("install.version.partition.snapshot");
    case VersionPartition::OldVersion: return i18n::text("install.version.partition.old");
    case VersionPartition::AprilFools: return i18n::text("install.version.partition.aprilfools");
    case VersionPartition::Other: break;
    }
    return i18n::text("install.version.partition.other");
}

bool VersionClassifier::parsePartition(const QString &key, VersionPartition *partition)
{
    const auto normalized = key.trimmed().toLower();
    VersionPartition value = VersionPartition::Other;
    if (normalized == QStringLiteral("release")) value = VersionPartition::Release;
    else if (normalized == QStringLiteral("snapshot")) value = VersionPartition::Snapshot;
    else if (normalized == QStringLiteral("old") || normalized == QStringLiteral("oldversion")
             || normalized == QStringLiteral("old_version")) value = VersionPartition::OldVersion;
    else if (normalized == QStringLiteral("aprilfools") || normalized == QStringLiteral("april_fools")
             || normalized == QStringLiteral("april")) value = VersionPartition::AprilFools;
    else if (normalized == QStringLiteral("other")) value = VersionPartition::Other;
    else return false;
    if (partition) *partition = value;
    return true;
}

QString versionPartitionKey(VersionPartition partition)
{
    return VersionClassifier::partitionKey(partition);
}

QString versionPartitionLabel(VersionPartition partition)
{
    return VersionClassifier::partitionLabel(partition);
}

QString versionTagLabel(const QString &tagKey)
{
    if (tagKey == QStringLiteral("release"))
        return i18n::text("install.version.tag.release");
    if (tagKey == QStringLiteral("snapshot"))
        return i18n::text("install.version.tag.snapshot");
    if (tagKey == QStringLiteral("prerelease"))
        return i18n::text("install.version.tag.prerelease");
    if (tagKey == QStringLiteral("rc"))
        return i18n::text("install.version.tag.candidate");
    if (tagKey == QStringLiteral("aprilfools"))
        return i18n::text("install.version.tag.aprilfools");
    if (tagKey == QStringLiteral("other"))
        return i18n::text("install.version.tag.other");
    // Alpha/Beta 是版本类型名称，两种界面语言下保持原样。
    if (tagKey == QStringLiteral("alpha")) return QStringLiteral("Alpha");
    if (tagKey == QStringLiteral("beta")) return QStringLiteral("Beta");
    return tagKey;
}

QString versionReleaseDate(const QString &releaseTime)
{
    if (releaseTime.isEmpty()) return {};
    // 清单里的 releaseTime 是带时区的 ISO 8601 时间；行内显示本地日期（年-月-日）。
    const auto parsed = QDateTime::fromString(releaseTime, Qt::ISODate);
    if (parsed.isValid()) return parsed.toLocalTime().date().toString(QStringLiteral("yyyy-MM-dd"));
    // 个别测试或旧缓存可能只给日期部分；能解析就原样使用，否则不显示。
    const auto dateOnly = releaseTime.left(10);
    if (QDate::fromString(dateOnly, QStringLiteral("yyyy-MM-dd")).isValid()) return dateOnly;
    return {};
}
