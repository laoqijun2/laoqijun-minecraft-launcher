#include "i18n.h"
#include "versionlistmodel.h"
#include "versiontypes.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <cstdio>

namespace {

CatalogVersion version(const QString &id, const QString &type = QStringLiteral("snapshot"),
                       const QString &releaseTime = QStringLiteral("2024-01-01T12:00:00+00:00"))
{
    CatalogVersion value;
    value.id = id;
    value.type = type;
    value.releaseTime = releaseTime;
    value.url = QUrl(QStringLiteral("https://piston-meta.mojang.com/v1/packages/x/") + id + QStringLiteral(".json"));
    return value;
}

// 一份覆盖全部五个分区、含最新标记与清单顺序（新 -> 旧）的样本。
QVector<CatalogVersion> sampleVersions()
{
    return {
        version(QStringLiteral("1.20.1"), QStringLiteral("release"), QStringLiteral("2023-06-12T13:25:51+00:00")),
        version(QStringLiteral("1.20-pre1"), QStringLiteral("snapshot"), QStringLiteral("2023-05-10T12:19:34+00:00")),
        version(QStringLiteral("26w14a"), QStringLiteral("snapshot"), QStringLiteral("2026-04-01T12:13:30+00:00")),
        version(QStringLiteral("1.20-rc1"), QStringLiteral("snapshot"), QStringLiteral("2023-05-31T12:33:33+00:00")),
        version(QStringLiteral("24w14a"), QStringLiteral("snapshot"), QStringLiteral("2024-04-03T11:49:39+00:00")),
        version(QStringLiteral("1.20.6"), QStringLiteral("release"), QStringLiteral("2024-04-29T12:00:00+00:00")),
        version(QStringLiteral("15w14a"), QStringLiteral("snapshot"), QStringLiteral("2015-04-01T07:08:00+00:00")),
        version(QStringLiteral("b1.7.3"), QStringLiteral("old_beta"), QStringLiteral("2011-07-08T12:00:00+00:00")),
        version(QStringLiteral("a1.2.6"), QStringLiteral("old_alpha"), QStringLiteral("2010-12-03T12:00:00+00:00")),
        version(QStringLiteral("weird-type"), QStringLiteral("experimental"), QStringLiteral("2030-01-01T12:00:00+00:00")),
    };
}

QString rowType(const VersionListModel &model, int row)
{
    return model.data(model.index(row), VersionListModel::TypeRole).toString();
}

QString rowId(const VersionListModel &model, int row)
{
    return model.data(model.index(row), VersionListModel::VersionIdRole).toString();
}

QString rowLabel(const VersionListModel &model, int row)
{
    return model.data(model.index(row), VersionListModel::LabelRole).toString();
}

QStringList visibleIds(const VersionListModel &model)
{
    QStringList ids;
    for (int row = 0; row < model.rowCount(); ++row) {
        if (rowType(model, row) == QStringLiteral("version") && !rowId(model, row).isEmpty())
            ids << rowId(model, row);
    }
    return ids;
}

QStringList headerKeys(const VersionListModel &model)
{
    QStringList keys;
    for (int row = 0; row < model.rowCount(); ++row) {
        if (rowType(model, row) == QStringLiteral("header"))
            keys << model.data(model.index(row), VersionListModel::PartitionRole).toString();
    }
    return keys;
}

} // namespace

class TestVersionModel : public QObject {
    Q_OBJECT

private slots:
    void classifiesPartitionsAndTags()
    {
        struct Case {
            const char *id;
            const char *type;
            VersionPartition partition;
            const char *tag;
        };
        const QVector<Case> cases{
            {"1.20.1", "release", VersionPartition::Release, "正式版"},
            {"1.20-pre1", "snapshot", VersionPartition::Snapshot, "预发布"},
            {"1.20-pre-2", "snapshot", VersionPartition::Snapshot, "预发布"},
            {"1.20-rc1", "snapshot", VersionPartition::Snapshot, "候选"},
            {"1.20-rc-2", "snapshot", VersionPartition::Snapshot, "候选"},
            {"24w14a", "snapshot", VersionPartition::Snapshot, "快照"},
            {"26w14a", "snapshot", VersionPartition::AprilFools, "愚人节版本"},
            {"a1.2.6", "old_alpha", VersionPartition::OldVersion, "Alpha"},
            {"b1.7.3", "old_beta", VersionPartition::OldVersion, "Beta"},
            {"25w99z", "experimental", VersionPartition::Other, "其他"},
            // 愚人节名单优先于清单 type：即使被标成 release/old_alpha 也从正式/远古剥离。
            {"15w14a", "release", VersionPartition::AprilFools, "愚人节版本"},
            {"1.RV-Pre1", "old_alpha", VersionPartition::AprilFools, "愚人节版本"},
            // 精确匹配：大小写/空格不同不算名单成员。
            {"15w14A", "snapshot", VersionPartition::Snapshot, "快照"},
            {" 15w14a", "snapshot", VersionPartition::Snapshot, "快照"},
        };
        for (const auto &item : cases) {
            const auto cls = VersionClassifier::classify(QString::fromLatin1(item.id),
                                                          QString::fromLatin1(item.type));
            QVERIFY2(cls.partition == item.partition, item.id);
            QCOMPARE(cls.tagLabel, QString::fromUtf8(item.tag));
            QCOMPARE(cls.rawType, QString::fromLatin1(item.type));
        }
        // 愚人节版本在清单里的 type 都是 snapshot，但分类结果必须从快照版剥离。
        const auto april = VersionClassifier::classify(QString(QStringLiteral("24w14potato")),
                                                       QString(QStringLiteral("snapshot")));
        QVERIFY(april.partition == VersionPartition::AprilFools);
        QCOMPARE(april.tagKey, QString(QStringLiteral("aprilfools")));
        QVERIFY(april.aprilFools);
        QCOMPARE(april.partitionKey, QString(QStringLiteral("aprilfools")));
    }

    void aprilFoolsListMatchesTicket()
    {
        const QStringList expected{
            QStringLiteral("15w14a"),         QStringLiteral("1.RV-Pre1"),      QStringLiteral("3D Shareware v1.34"),
            QStringLiteral("20w14infinite"), QStringLiteral("22w13oneblockatatime"),
            QStringLiteral("23w13a_or_b"),    QStringLiteral("24w14potato"),
            QStringLiteral("25w14craftmine"), QStringLiteral("26w14a"),
        };
        QCOMPARE(VersionClassifier::aprilFoolsIds(), expected);
        for (const auto &id : expected) QVERIFY(VersionClassifier::isAprilFools(id));
        QVERIFY(!VersionClassifier::isAprilFools(QString(QStringLiteral("24w14a"))));
        QVERIFY(!VersionClassifier::isAprilFools(QString(QStringLiteral("1.20.1"))));
        QVERIFY(!VersionClassifier::isAprilFools(QString()));
    }

    void partitionOrderAndLabels()
    {
        const auto order = VersionClassifier::partitionOrder();
        QCOMPARE(order.size(), 5);
        QVERIFY(order.at(0) == VersionPartition::Release);
        QVERIFY(order.at(1) == VersionPartition::Snapshot);
        QVERIFY(order.at(2) == VersionPartition::OldVersion);
        QVERIFY(order.at(3) == VersionPartition::AprilFools);
        QVERIFY(order.at(4) == VersionPartition::Other);
        QCOMPARE(VersionClassifier::partitionLabel(VersionPartition::Release), QString(QStringLiteral("正式版")));
        QCOMPARE(VersionClassifier::partitionLabel(VersionPartition::Snapshot), QString(QStringLiteral("快照版")));
        QCOMPARE(VersionClassifier::partitionLabel(VersionPartition::OldVersion), QString(QStringLiteral("远古版本")));
        QCOMPARE(VersionClassifier::partitionLabel(VersionPartition::AprilFools), QString(QStringLiteral("愚人节版本")));
        QCOMPARE(VersionClassifier::partitionLabel(VersionPartition::Other), QString(QStringLiteral("其他")));
        QCOMPARE(VersionClassifier::partitionKey(VersionPartition::Release), QString(QStringLiteral("release")));
        QCOMPARE(VersionClassifier::partitionKey(VersionPartition::Snapshot), QString(QStringLiteral("snapshot")));
        QCOMPARE(VersionClassifier::partitionKey(VersionPartition::OldVersion), QString(QStringLiteral("old")));
        QCOMPARE(VersionClassifier::partitionKey(VersionPartition::AprilFools), QString(QStringLiteral("aprilfools")));
        QCOMPARE(VersionClassifier::partitionKey(VersionPartition::Other), QString(QStringLiteral("other")));
        VersionPartition parsed = VersionPartition::Other;
        QVERIFY(VersionClassifier::parsePartition(QStringLiteral("old"), &parsed));
        QVERIFY(parsed == VersionPartition::OldVersion);
        QVERIFY(VersionClassifier::parsePartition(QStringLiteral(" AprilFools "), &parsed));
        QVERIFY(parsed == VersionPartition::AprilFools);
        QVERIFY(!VersionClassifier::parsePartition(QStringLiteral("bogus"), &parsed));
    }

    void buildPartitionedRowsWithDefaultExpansion()
    {
        VersionListModel model;
        QCOMPARE(model.versionCount(), 0);
        QVERIFY(model.catalogEmpty());
        QVERIFY(model.isEmpty());
        model.setVersions(sampleVersions(), QStringLiteral("1.20.6"), QStringLiteral("26w14a"));
        QCOMPARE(model.versionCount(), 10);
        QCOMPARE(model.visibleVersionCount(), 10);
        QVERIFY(!model.catalogEmpty());
        QVERIFY(!model.isEmpty());
        // 5 个分区头 + 默认展开的正式版 2 行 = 7 行。
        QCOMPARE(model.rowCount(), 7);
        QCOMPARE(headerKeys(model),
                 QStringList({QString(QStringLiteral("release")), QString(QStringLiteral("snapshot")),
                              QString(QStringLiteral("old")), QString(QStringLiteral("aprilfools")),
                              QString(QStringLiteral("other"))}));
        // 分区头：type / partition / label / count / expanded。
        QCOMPARE(rowType(model, 0), QString(QStringLiteral("header")));
        QCOMPARE(rowLabel(model, 0), QString(QStringLiteral("正式版")));
        QCOMPARE(model.data(model.index(0), VersionListModel::CountRole).toInt(), 2);
        QCOMPARE(model.data(model.index(0), VersionListModel::ExpandedRole).toBool(), true);
        // 正式版内保持清单顺序（新 -> 旧）：1.20.1 在前（清单顺序），1.20.6 在后，不按日期重排。
        QCOMPARE(rowId(model, 1), QString(QStringLiteral("1.20.1")));
        QCOMPARE(rowId(model, 2), QString(QStringLiteral("1.20.6")));
        QCOMPARE(rowLabel(model, 1), QString(QStringLiteral("正式版")));
        QCOMPARE(model.data(model.index(1), VersionListModel::TagRole).toString(), QString(QStringLiteral("正式版")));
        QCOMPARE(model.data(model.index(2), VersionListModel::LatestReleaseRole).toBool(), true);
        QCOMPARE(model.data(model.index(1), VersionListModel::LatestReleaseRole).toBool(), false);
        // 快照分区折叠，但头里带数量 3（预发布 + 候选 + 普通快照；愚人节已剥离）。
        QCOMPARE(model.data(model.index(3), VersionListModel::CountRole).toInt(), 3);
        QCOMPARE(model.data(model.index(3), VersionListModel::ExpandedRole).toBool(), false);
        QCOMPARE(model.data(model.index(4), VersionListModel::CountRole).toInt(), 2);  // 远古
        QCOMPARE(model.data(model.index(5), VersionListModel::CountRole).toInt(), 2);  // 愚人节
        QCOMPARE(model.data(model.index(6), VersionListModel::CountRole).toInt(), 1);  // 其他
        QCOMPARE(model.expandedPartitions(), QStringList{QString(QStringLiteral("release"))});
    }

    void toggleSectionExpandsAndCollapses()
    {
        VersionListModel model;
        model.setVersions(sampleVersions(), QStringLiteral("1.20.6"), QStringLiteral("26w14a"));
        model.toggleSection(QStringLiteral("snapshot"));
        QCOMPARE(model.expandedPartitions(),
                 QStringList({QString(QStringLiteral("release")), QString(QStringLiteral("snapshot"))}));
        QCOMPARE(model.rowCount(), 10);  // 5 头 + 2 正式 + 3 快照
        QCOMPARE(rowType(model, 3), QString(QStringLiteral("header")));
        QCOMPARE(rowLabel(model, 3), QString(QStringLiteral("快照版")));
        QCOMPARE(rowId(model, 4), QString(QStringLiteral("1.20-pre1")));
        QCOMPARE(model.data(model.index(4), VersionListModel::TagRole).toString(), QString(QStringLiteral("预发布")));
        QCOMPARE(rowId(model, 5), QString(QStringLiteral("1.20-rc1")));
        QCOMPARE(model.data(model.index(5), VersionListModel::TagRole).toString(), QString(QStringLiteral("候选")));
        QCOMPARE(rowId(model, 6), QString(QStringLiteral("24w14a")));
        QCOMPARE(model.data(model.index(6), VersionListModel::TagRole).toString(), QString(QStringLiteral("快照")));
        // 折叠正式版后，可见行只剩分区头。
        model.toggleSection(QStringLiteral("release"));
        QCOMPARE(model.expandedPartitions(), QStringList{QString(QStringLiteral("snapshot"))});
        QCOMPARE(model.rowCount(), 8);  // 5 头 + 3 快照
        QCOMPARE(rowType(model, 0), QString(QStringLiteral("header")));
        QCOMPARE(rowLabel(model, 0), QString(QStringLiteral("正式版")));
        QCOMPARE(model.data(model.index(0), VersionListModel::ExpandedRole).toBool(), false);
        // 展开远古与愚人节，验证 Alpha/Beta 行内标签。
        model.toggleSection(QStringLiteral("old"));
        model.toggleSection(QStringLiteral("aprilfools"));
        // 正式版与其他折叠：3 快照 + 2 远古 + 2 愚人节 = 7 个版本行。
        QCOMPARE(visibleIds(model).size(), 7);
    }

    void oldVersionsCarryAlphaAndBetaTags()
    {
        VersionListModel model;
        model.setVersions(sampleVersions(), QStringLiteral("1.20.6"), QStringLiteral("26w14a"));
        model.toggleSection(QStringLiteral("old"));
        int alphaRow = -1;
        int betaRow = -1;
        for (int row = 0; row < model.rowCount(); ++row) {
            if (rowId(model, row) == QStringLiteral("a1.2.6")) alphaRow = row;
            if (rowId(model, row) == QStringLiteral("b1.7.3")) betaRow = row;
        }
        QVERIFY(alphaRow >= 0);
        QVERIFY(betaRow >= 0);
        QCOMPARE(model.data(model.index(alphaRow), VersionListModel::TagRole).toString(), QString(QStringLiteral("Alpha")));
        QCOMPARE(model.data(model.index(betaRow), VersionListModel::TagRole).toString(), QString(QStringLiteral("Beta")));
        QCOMPARE(model.data(model.index(alphaRow), VersionListModel::PartitionRole).toString(), QString(QStringLiteral("old")));
        QCOMPARE(model.data(model.index(betaRow), VersionListModel::PartitionRole).toString(), QString(QStringLiteral("old")));
    }

    void releaseDateIsLocalDateAndLatestFlags()
    {
        const QString releaseTime = QStringLiteral("2023-06-12T13:25:51+00:00");
        const auto expected = QDateTime::fromString(releaseTime, Qt::ISODate)
                                  .toLocalTime()
                                  .date()
                                  .toString(QStringLiteral("yyyy-MM-dd"));
        VersionListModel model;
        model.setVersions({version(QStringLiteral("1.20.1"), QStringLiteral("release"), releaseTime),
                           version(QStringLiteral("26w14a"), QStringLiteral("snapshot"), QStringLiteral("")),
                           version(QStringLiteral("a1.2.6"), QStringLiteral("old_alpha"), QStringLiteral("2010-12-03T12:00:00+00:00"))},
                          QStringLiteral("1.20.1"), QStringLiteral("26w14a"));
        QCOMPARE(model.data(model.index(1), VersionListModel::ReleaseDateRole).toString(), expected);
        QVERIFY(QRegularExpression(QStringLiteral("^\\d{4}-\\d{2}-\\d{2}$"))
                    .match(expected)
                    .hasMatch());
        QCOMPARE(model.data(model.index(1), VersionListModel::LatestReleaseRole).toBool(), true);
        QCOMPARE(model.data(model.index(1), VersionListModel::LatestSnapshotRole).toBool(), false);
        // 无 releaseTime 的版本不显示日期，但仍可被选中。
        QCOMPARE(model.data(model.index(2), VersionListModel::ReleaseDateRole).toString(), QString());
        QCOMPARE(model.rowOfVersion(QStringLiteral("26w14a")), -1);  // 快照分区默认折叠
        model.toggleSection(QStringLiteral("aprilfools"));
        const int aprilRow = model.rowOfVersion(QStringLiteral("26w14a"));
        QVERIFY(aprilRow >= 0);
        QCOMPARE(model.data(model.index(aprilRow), VersionListModel::LatestSnapshotRole).toBool(), true);
        QCOMPARE(model.data(model.index(aprilRow), VersionListModel::LatestReleaseRole).toBool(), false);
        QCOMPARE(model.data(model.index(aprilRow), VersionListModel::TagRole).toString(), QString(QStringLiteral("愚人节版本")));
    }

    void searchMatchesIdsAndTypeWordsCaseInsensitively()
    {
        QVector<CatalogVersion> versions = sampleVersions();
        versions.append(version(QStringLiteral("3D Shareware v1.34"), QStringLiteral("snapshot"),
                                 QStringLiteral("2019-04-01T11:18:08+00:00")));
        versions.append(version(QStringLiteral("1.RV-Pre1"), QStringLiteral("snapshot"),
                                 QStringLiteral("2016-03-31T16:18:53+00:00")));
        VersionListModel model;
        model.setVersions(versions, QStringLiteral("1.20.6"), QStringLiteral("26w14a"));
        const int total = model.versionCount();
        QCOMPARE(total, 12);

        // 搜索命中折叠分区时自动展开，并隐藏无命中分区。
        model.setSearch(QStringLiteral("1.20"));
        QVERIFY(model.searchActive());
        QCOMPARE(model.search(), QString(QStringLiteral("1.20")));
        QCOMPARE(visibleIds(model), QStringList({QString(QStringLiteral("1.20.1")), QString(QStringLiteral("1.20.6")),
                                                  QString(QStringLiteral("1.20-pre1")), QString(QStringLiteral("1.20-rc1"))}));
        QCOMPARE(headerKeys(model), QStringList({QString(QStringLiteral("release")), QString(QStringLiteral("snapshot"))}));
        QCOMPARE(model.data(model.index(0), VersionListModel::ExpandedRole).toBool(), true);
        QCOMPARE(model.data(model.index(0), VersionListModel::CountRole).toInt(), 2);
        QCOMPARE(model.data(model.index(3), VersionListModel::ExpandedRole).toBool(), true);
        QCOMPARE(model.data(model.index(3), VersionListModel::CountRole).toInt(), 2);
        QCOMPARE(model.visibleVersionCount(), 4);
        QVERIFY(!model.isEmpty());
        QCOMPARE(model.expandedPartitions(),
                 QStringList({QString(QStringLiteral("release")), QString(QStringLiteral("snapshot"))}));

        // 不区分大小写：清单里的 3D Shareware v1.34 用全小写也能命中。
        model.setSearch(QStringLiteral("3d shareware"));
        QCOMPARE(visibleIds(model), QStringList{QString(QStringLiteral("3D Shareware v1.34"))});
        QCOMPARE(headerKeys(model), QStringList{QString(QStringLiteral("aprilfools"))});

        // 类型词：分区名、行内标签与英文别名均可匹配。
        model.setSearch(QStringLiteral("快照"));
        QCOMPARE(visibleIds(model), QStringList({QString(QStringLiteral("1.20-pre1")), QString(QStringLiteral("1.20-rc1")),
                                                  QString(QStringLiteral("24w14a"))}));
        QCOMPARE(headerKeys(model), QStringList{QString(QStringLiteral("snapshot"))});
        model.setSearch(QStringLiteral("预发布"));
        QCOMPARE(visibleIds(model), QStringList{QString(QStringLiteral("1.20-pre1"))});
        model.setSearch(QStringLiteral("候选"));
        QCOMPARE(visibleIds(model), QStringList{QString(QStringLiteral("1.20-rc1"))});
        model.setSearch(QStringLiteral("alpha"));
        QCOMPARE(visibleIds(model), QStringList{QString(QStringLiteral("a1.2.6"))});
        model.setSearch(QStringLiteral("BETA"));
        QCOMPARE(visibleIds(model), QStringList{QString(QStringLiteral("b1.7.3"))});
        model.setSearch(QStringLiteral("愚人节"));
        QCOMPARE(visibleIds(model), QStringList({QString(QStringLiteral("26w14a")), QString(QStringLiteral("15w14a")),
                                                  QString(QStringLiteral("3D Shareware v1.34")),
                                                  QString(QStringLiteral("1.RV-Pre1"))}));
        QCOMPARE(headerKeys(model), QStringList{QString(QStringLiteral("aprilfools"))});
        model.setSearch(QStringLiteral("正式版"));
        QCOMPARE(visibleIds(model), QStringList({QString(QStringLiteral("1.20.1")), QString(QStringLiteral("1.20.6"))}));

        // 多个词（空格分隔）按 AND 匹配：版本号 + 类型词。
        model.setSearch(QStringLiteral("1.20   快照"));
        QCOMPARE(model.search(), QString(QStringLiteral("1.20   快照")));
        QCOMPARE(visibleIds(model), QStringList({QString(QStringLiteral("1.20-pre1")), QString(QStringLiteral("1.20-rc1"))}));
        QCOMPARE(headerKeys(model), QStringList{QString(QStringLiteral("snapshot"))});

        // pre 既命中断言过的版本号片段，也命中预发布标签。
        model.setSearch(QStringLiteral("pre"));
        QCOMPARE(visibleIds(model), QStringList({QString(QStringLiteral("1.20-pre1")),
                                                  QString(QStringLiteral("1.RV-Pre1"))}));  // 1.RV-Pre1 在愚人节分区
        QCOMPARE(headerKeys(model), QStringList({QString(QStringLiteral("snapshot")), QString(QStringLiteral("aprilfools"))}));
    }

    void searchEmptyStateAndCollapseMemory()
    {
        QVector<CatalogVersion> versions = sampleVersions();
        versions.append(version(QStringLiteral("1.RV-Pre1"), QStringLiteral("snapshot"), QStringLiteral("2016-03-31T16:18:53+00:00")));
        VersionListModel model;
        model.setVersions(versions, QStringLiteral("1.20.6"), QStringLiteral("26w14a"));
        QSignalSpy changes(&model, &VersionListModel::changed);

        // 用户展开快照分区后，再执行搜索；搜索清空后应恢复用户折叠状态。
        model.toggleSection(QStringLiteral("snapshot"));
        QVERIFY(changes.count() >= 1);
        const QStringList userExpanded{QString(QStringLiteral("release")), QString(QStringLiteral("snapshot"))};
        QCOMPARE(model.expandedPartitions(), userExpanded);

        // 搜索期间可临时折叠命中分区，但不改写用户状态。
        model.setSearch(QStringLiteral("1.20"));
        QVERIFY(model.searchActive());
        model.toggleSection(QStringLiteral("snapshot"));
        QCOMPARE(model.expandedPartitions(), QStringList{QString(QStringLiteral("release"))});
        QCOMPARE(visibleIds(model), QStringList({QString(QStringLiteral("1.20.1")), QString(QStringLiteral("1.20.6"))}));
        QCOMPARE(visibleIds(model).size(), 2);

        // 空结果可区分：有清单但无命中；行数为 0、empty=true、catalogEmpty=false。
        model.setSearch(QStringLiteral("zzz-no-such-version"));
        QVERIFY(model.searchActive());
        QCOMPARE(model.rowCount(), 0);
        QVERIFY(model.isEmpty());
        QVERIFY(!model.catalogEmpty());
        QCOMPARE(model.visibleVersionCount(), 0);
        QCOMPARE(model.versionCount(), 11);
        QCOMPARE(headerKeys(model), QStringList{});
        QCOMPARE(model.rowOfVersion(QStringLiteral("1.20.1")), -1);

        // 清空搜索：恢复用户折叠状态（release 与 snapshot 展开），且全部版本可见。
        model.setSearch(QString());
        QVERIFY(!model.searchActive());
        QCOMPARE(model.search(), QString());
        QCOMPARE(model.expandedPartitions(), userExpanded);
        QCOMPARE(model.visibleVersionCount(), 11);
        QVERIFY(!model.isEmpty());
        // 5 个头 + 正式版 2 行 + 快照版 3 行；远古、愚人节、其他折叠。
        QCOMPARE(model.rowCount(), 5 + 2 + 3);
        // 清空搜索后重新按用户状态折叠快照。
        model.toggleSection(QStringLiteral("snapshot"));
        QCOMPARE(model.expandedPartitions(), QStringList{QString(QStringLiteral("release"))});

        // 空清单状态：catalogEmpty=true 且 empty=true，无分区头。
        model.setVersions({}, QString(), QString());
        QCOMPARE(model.versionCount(), 0);
        QVERIFY(model.catalogEmpty());
        QVERIFY(model.isEmpty());
        QCOMPARE(model.rowCount(), 0);
        model.setSearch(QStringLiteral("x"));
        QVERIFY(model.searchActive());
        QVERIFY(model.isEmpty());
        QVERIFY(model.catalogEmpty());
    }

    void installedFlagsAndRowHelpers()
    {
        VersionListModel model;
        model.setVersions(sampleVersions(), QStringLiteral("1.20.6"), QStringLiteral("26w14a"));
        // roleNames 完整覆盖全部角色。
        const auto roles = model.roleNames();
        for (int role = VersionListModel::TypeRole; role <= VersionListModel::RawTypeRole; ++role)
            QVERIFY2(roles.contains(role), qPrintable(QString::number(role)));
        QCOMPARE(roles.value(VersionListModel::TypeRole), QByteArray("type"));
        QCOMPARE(roles.value(VersionListModel::VersionIdRole), QByteArray("versionId"));
        QCOMPARE(roles.value(VersionListModel::ReleaseDateRole), QByteArray("releaseDate"));
        QCOMPARE(roles.value(VersionListModel::LatestReleaseRole), QByteArray("isLatestRelease"));
        QCOMPARE(roles.value(VersionListModel::LatestSnapshotRole), QByteArray("isLatestSnapshot"));

        // 默认未安装；预留的已安装标记可按版本设置。
        QCOMPARE(model.data(model.index(1), VersionListModel::InstalledRole).toBool(), false);
        model.setInstalledVersions({QString(QStringLiteral("1.20.1")), QString(QStringLiteral("1.20.6"))});
        QCOMPARE(model.data(model.index(1), VersionListModel::InstalledRole).toBool(), true);
        QCOMPARE(model.data(model.index(2), VersionListModel::InstalledRole).toBool(), true);
        model.setInstalledVersion(QStringLiteral("1.20.1"), false);
        QCOMPARE(model.data(model.index(1), VersionListModel::InstalledRole).toBool(), false);
        QCOMPARE(model.data(model.index(2), VersionListModel::InstalledRole).toBool(), true);

        // get(row) 与 rowOfVersion() 供 QML 读取选中行。
        QCOMPARE(model.rowOfVersion(QStringLiteral("1.20.6")), 2);
        QCOMPARE(model.rowOfVersion(QStringLiteral("does-not-exist")), -1);
        const auto versionRow = model.get(2);
        QCOMPARE(versionRow.value(QStringLiteral("type")).toString(), QString(QStringLiteral("version")));
        QCOMPARE(versionRow.value(QStringLiteral("versionId")).toString(), QString(QStringLiteral("1.20.6")));
        QCOMPARE(versionRow.value(QStringLiteral("partition")).toString(), QString(QStringLiteral("release")));
        QCOMPARE(versionRow.value(QStringLiteral("tag")).toString(), QString(QStringLiteral("正式版")));
        QCOMPARE(versionRow.value(QStringLiteral("isLatestRelease")).toBool(), true);
        QCOMPARE(versionRow.value(QStringLiteral("installed")).toBool(), true);
        const auto header = model.get(0);
        QCOMPARE(header.value(QStringLiteral("type")).toString(), QString(QStringLiteral("header")));
        QCOMPARE(header.value(QStringLiteral("label")).toString(), QString(QStringLiteral("正式版")));
        QCOMPARE(header.value(QStringLiteral("count")).toInt(), 2);
        QCOMPARE(header.value(QStringLiteral("expanded")).toBool(), true);
    }

    void typeFilterLimitsPartitionsAndSearchCoversAllTypes()
    {
        VersionListModel model;
        model.setVersions(sampleVersions(), QStringLiteral("1.20.6"), QStringLiteral("24w14a"));
        // 缺省无过滤：与下载页原有行为一致，五个分区头都在，仅正式版默认展开。
        QVERIFY(!model.filterActive());
        QVERIFY(model.typeFilter().isEmpty());
        QCOMPARE(headerKeys(model), QStringList({"release", "snapshot", "old", "aprilfools", "other"}));
        QCOMPARE(visibleIds(model), QStringList({"1.20.1", "1.20.6"}));

        // 按正式版过滤：只剩正式版分区，且自动展开；快照/远古/愚人节/实验都不显示。
        model.setTypeFilter({QStringLiteral("release")});
        QVERIFY(model.filterActive());
        QCOMPARE(model.typeFilter(), QStringList({QStringLiteral("release")}));
        QCOMPARE(headerKeys(model), QStringList({QStringLiteral("release")}));
        QCOMPARE(visibleIds(model), QStringList({"1.20.1", "1.20.6"}));
        QCOMPARE(model.visibleVersionCount(), 2);
        QCOMPARE(model.versionCount(), 10);

        // 快照只包含快照/预发布/候选（愚人节 26w14a 已剥离）。
        model.setTypeFilter({QStringLiteral("snapshot")});
        QCOMPARE(headerKeys(model), QStringList({QStringLiteral("snapshot")}));
        QVERIFY(model.expandedPartitions().contains(QStringLiteral("snapshot")));
        QCOMPARE(visibleIds(model), QStringList({"1.20-pre1", "1.20-rc1", "24w14a"}));

        // Beta 与 Alpha 分开过滤；old 命中整个远古分区。
        model.setTypeFilter({QStringLiteral("beta")});
        QCOMPARE(headerKeys(model), QStringList({QStringLiteral("old")}));
        QCOMPARE(visibleIds(model), QStringList({"b1.7.3"}));
        model.setTypeFilter({QStringLiteral("alpha")});
        QCOMPARE(visibleIds(model), QStringList({"a1.2.6"}));
        model.setTypeFilter({QStringLiteral("old")});
        QCOMPARE(visibleIds(model), QStringList({"b1.7.3", "a1.2.6"}));

        // 愚人节与实验（未知类型）分区。
        model.setTypeFilter({QStringLiteral("aprilfools")});
        QCOMPARE(headerKeys(model), QStringList({QStringLiteral("aprilfools")}));
        QCOMPARE(visibleIds(model), QStringList({"26w14a", "15w14a"}));
        model.setTypeFilter({QStringLiteral("experimental")});
        QCOMPARE(headerKeys(model), QStringList({QStringLiteral("other")}));
        QCOMPARE(visibleIds(model), QStringList({"weird-type"}));

        // 多选合并：正式版 + Beta，两个分区都显示且自动展开。
        model.setTypeFilter({QStringLiteral("release"), QStringLiteral("beta")});
        QCOMPARE(headerKeys(model), QStringList({QStringLiteral("release"), QStringLiteral("old")}));
        QCOMPARE(visibleIds(model), QStringList({"1.20.1", "1.20.6", "b1.7.3"}));

        // 过滤期间折叠只影响本次，不改写用户折叠记忆；清空过滤后回到默认（仅正式版展开）。
        model.toggleSection(QStringLiteral("release"));
        QCOMPARE(visibleIds(model), QStringList({"b1.7.3"}));
        model.setTypeFilter({QStringLiteral("all")});
        QVERIFY(!model.filterActive());
        QCOMPARE(headerKeys(model), QStringList({"release", "snapshot", "old", "aprilfools", "other"}));
        QCOMPARE(visibleIds(model), QStringList({"1.20.1", "1.20.6"}));

        // 搜索覆盖全部类型：正式版过滤下搜索 24w14a 仍命中快照；清空搜索恢复正式版过滤。
        model.setTypeFilter({QStringLiteral("release")});
        model.setSearch(QStringLiteral("24w14a"));
        QCOMPARE(visibleIds(model), QStringList({"24w14a"}));
        QVERIFY(!model.filterActive());
        model.setSearch(QString());
        QVERIFY(model.filterActive());
        QCOMPARE(visibleIds(model), QStringList({"1.20.1", "1.20.6"}));

        // 未知键忽略、重复键去重；刷新清单保留过滤；clear() 回到全部。
        model.setTypeFilter({QStringLiteral("release"), QStringLiteral("release"), QStringLiteral("bogus")});
        QCOMPARE(model.typeFilter(), QStringList({QStringLiteral("release")}));
        model.setVersions(sampleVersions(), QStringLiteral("1.20.6"), QStringLiteral("24w14a"));
        QCOMPARE(model.typeFilter(), QStringList({QStringLiteral("release")}));
        QCOMPARE(visibleIds(model), QStringList({"1.20.1", "1.20.6"}));
        model.clear();
        QVERIFY(!model.filterActive());
        QVERIFY(model.typeFilter().isEmpty());
    }

    void languageSwitchRetranslatesLoadedModelPreservingState()
    {
        // 隔离测试：临时 HOME/XDG 由 main 提供；语言切换只走内存中的已加载模型。
        QString error;
        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        struct RestoreLanguage {
            ~RestoreLanguage()
            {
                QString ignored;
                i18n::selectLanguage(QStringLiteral("zh_CN"), &ignored);
            }
        } restoreLanguage;

        VersionListModel model;
        model.setVersions(sampleVersions(), QStringLiteral("1.20.6"), QStringLiteral("24w14a"));
        // 玩家折叠记忆：默认正式版展开；这里再展开快照版。
        model.toggleSection(QStringLiteral("snapshot"));
        QVERIFY(model.expandedPartitions().contains(QStringLiteral("snapshot")));
        QSignalSpy changedSpy(&model, &VersionListModel::changed);

        // 中文搜索词在切换后保留，已加载清单不重新取数。
        model.setSearch(QStringLiteral("快照"));
        QCOMPARE(model.search(), QString(QStringLiteral("快照")));
        QCOMPARE(visibleIds(model), QStringList({QStringLiteral("1.20-pre1"),
                                                 QStringLiteral("1.20-rc1"),
                                                 QStringLiteral("24w14a")}));
        // 搜索只命中快照版，行首是快照版分区头。
        QCOMPARE(model.data(model.index(0), VersionListModel::PartitionLabelRole).toString(),
                 QString(QStringLiteral("快照版")));

        // 搜索期间的临时折叠只影响本次搜索，语言切换后仍保留。
        model.toggleSection(QStringLiteral("snapshot"));
        QCOMPARE(visibleIds(model), QStringList{});

        QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
        QVERIFY2(changedSpy.count() >= 1, "语言切换后版本模型应发出只读刷新信号");
        QCOMPARE(model.search(), QString(QStringLiteral("快照")));
        QCOMPARE(visibleIds(model), QStringList{});  // 临时折叠仍生效
        int snapshotHeader = -1;
        for (int row = 0; row < model.rowCount(); ++row) {
            if (rowType(model, row) == QStringLiteral("header")
                && model.data(model.index(row), VersionListModel::PartitionRole).toString()
                       == QStringLiteral("snapshot"))
                snapshotHeader = row;
        }
        QVERIFY(snapshotHeader >= 0);
        QCOMPARE(model.data(model.index(snapshotHeader), VersionListModel::PartitionLabelRole)
                     .toString(),
                 QStringLiteral("Snapshot version"));
        QCOMPARE(model.data(model.index(snapshotHeader), VersionListModel::ExpandedRole).toBool(),
                 false);

        // 英文类型词与英文行内标签按当前语言匹配。
        model.setSearch(QStringLiteral("candidate"));
        QCOMPARE(visibleIds(model), QStringList{QStringLiteral("1.20-rc1")});
        QCOMPARE(model.data(model.index(1), VersionListModel::TagRole).toString(),
                 QStringLiteral("Candidate"));

        // 清空搜索后恢复用户折叠记忆；标签随当前语言显示。
        model.setSearch(QString());
        QVERIFY(!model.searchActive());
        QCOMPARE(model.expandedPartitions(),
                 QStringList({QStringLiteral("release"), QStringLiteral("snapshot")}));
        QCOMPARE(model.data(model.index(0), VersionListModel::PartitionLabelRole).toString(),
                 QStringLiteral("Release"));
        QCOMPARE(model.data(model.index(0), VersionListModel::PartitionRole).toString(),
                 QStringLiteral("release"));

        // 类型过滤键是稳定值：切换语言不改变过滤，也不重新取清单。
        model.setTypeFilter({QStringLiteral("snapshot")});
        QCOMPARE(model.typeFilter(), QStringList{QStringLiteral("snapshot")});
        QCOMPARE(model.visibleVersionCount(), 3);
        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        QCOMPARE(model.typeFilter(), QStringList{QStringLiteral("snapshot")});
        QCOMPARE(model.visibleVersionCount(), 3);
        QCOMPARE(model.data(model.index(0), VersionListModel::PartitionLabelRole).toString(),
                 QString(QStringLiteral("快照版")));
        QCOMPARE(model.data(model.index(1), VersionListModel::TagRole).toString(),
                 QString(QStringLiteral("预发布")));
    }

    void setCatalogUsesManifestLatestAndClearResets()
    {
        Catalog catalog;
        catalog.latestRelease = QStringLiteral("1.20.6");
        catalog.latestSnapshot = QStringLiteral("24w14a");
        catalog.versions = sampleVersions();
        VersionListModel model;
        model.toggleSection(QStringLiteral("snapshot"));
        model.setSearch(QStringLiteral("1.20"));
        model.setCatalog(catalog);
        // 重新载入清单时清空搜索，但保留用户折叠状态。
        QVERIFY(!model.searchActive());
        QCOMPARE(model.expandedPartitions(),
                 QStringList({QString(QStringLiteral("release")), QString(QStringLiteral("snapshot"))}));
        QCOMPARE(model.rowOfVersion(QStringLiteral("24w14a")), 6);
        QCOMPARE(model.data(model.index(6), VersionListModel::LatestSnapshotRole).toBool(), true);
        // clear() 回到空清单与默认折叠（仅正式版）。
        model.clear();
        QCOMPARE(model.rowCount(), 0);
        QVERIFY(model.catalogEmpty());
        model.setVersions(sampleVersions(), QStringLiteral("1.20.6"), QStringLiteral("26w14a"));
        QCOMPARE(model.expandedPartitions(), QStringList{QString(QStringLiteral("release"))});
    }
};

int main(int argc, char **argv)
{
    // 隔离：临时 HOME/XDG 与固定语言，避免读写真实用户数据或依赖宿主区域设置。
    qputenv("LC_ALL", "zh_CN.UTF-8");
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir home;
    if (!home.isValid()) {
        fprintf(stderr, "tst_versionmodel: 无法创建临时 HOME\n");
        return 2;
    }
    const QString homePath = home.path();
    if (!QDir().mkpath(homePath + QStringLiteral("/share"))
        || !QDir().mkpath(homePath + QStringLiteral("/config"))
        || !QDir().mkpath(homePath + QStringLiteral("/cache"))
        || !QDir().mkpath(homePath + QStringLiteral("/state"))) {
        fprintf(stderr, "tst_versionmodel: 无法初始化临时 XDG 目录\n");
        return 2;
    }
    qputenv("HOME", homePath.toUtf8());
    qputenv("XDG_DATA_HOME", (homePath + QStringLiteral("/share")).toUtf8());
    qputenv("XDG_CONFIG_HOME", (homePath + QStringLiteral("/config")).toUtf8());
    qputenv("XDG_CACHE_HOME", (homePath + QStringLiteral("/cache")).toUtf8());
    qputenv("XDG_STATE_HOME", (homePath + QStringLiteral("/state")).toUtf8());

    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(
        QStringLiteral("tst_versionmodel_%1").arg(QCoreApplication::applicationPid()));

    TestVersionModel tests;
    const int rc = QTest::qExec(&tests, argc, argv);

    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!appData.isEmpty()) QDir(appData).removeRecursively();
    return rc;
}

#include "tst_versionmodel.moc"