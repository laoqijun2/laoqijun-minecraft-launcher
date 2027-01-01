#include "installgroups.h"

#include "i18n.h"

#include <QFileInfo>

namespace {

const QString kGameKey = QStringLiteral("game");
const QString kAssetsKey = QStringLiteral("assets");
const QString kRuntimeKey = QStringLiteral("runtime");
const QString kAddonsKey = QStringLiteral("addons");
const QString kReusableKey = QStringLiteral("reusable");

struct CategoryTarget {
    QString group;
    QString item;
};

// 原始类别名 -> 分组与条目。保持与 PreviewCategory 的实际名称一致：
// 原版五类（客户端、依赖库、资源索引、资源对象、日志配置），加载器类（Fabric Loader、
// Fabric 依赖库、Quilt Loader、LiteLoader 加载器、Forge 安装器、NeoForge 安装器依赖库、
// 加载器描述、Fabric API 等），Java 运行时与 OptiFine 安装包。
CategoryTarget targetFor(const QString &name)
{
    // PreviewCategory.name 是固定简中原值（i18n::source），分组只按原值判断，
    // 不随界面语言变化；显示文字在 groupTitle()/itemName() 里用 i18n::text。
    if (name == i18n::source("install.category.client")) return {kGameKey, QStringLiteral("client")};
    if (name == i18n::source("install.category.libraries")) return {kGameKey, QStringLiteral("libraries")};
    if (name == i18n::source("install.category.assetIndex")) return {kAssetsKey, QStringLiteral("asset-index")};
    if (name == i18n::source("install.category.assets")) return {kAssetsKey, QStringLiteral("assets")};
    if (name == i18n::source("install.category.javaRuntime")) return {kRuntimeKey, QStringLiteral("java")};
    if (name == i18n::source("install.category.logging")) return {kRuntimeKey, QStringLiteral("logging")};
    const bool optiFine = name.contains(QStringLiteral("OptiFine"), Qt::CaseInsensitive);
    if (optiFine) return {kAddonsKey, QStringLiteral("optifine")};
    if (name == i18n::source("install.category.loaderDescription")) return {kAddonsKey, QStringLiteral("loader-meta")};
    // 加载器依赖库先于加载器判断：例如「NeoForge 安装器依赖库」同时含「安装器」与「依赖库」。
    if (name.contains(i18n::source("install.category.libraries")) || name == i18n::source("install.category.fabricApi"))
        return {kAddonsKey, QStringLiteral("loader-libs")};
    if (name.contains(i18n::source("install.category.loaderKeyword")) || name.contains(QStringLiteral("Loader"), Qt::CaseInsensitive)
        || name.contains(i18n::source("install.category.installerKeyword")))
        return {kAddonsKey, QStringLiteral("loader")};
    return {kAddonsKey, QStringLiteral("other")};
}

QString groupTitle(const QString &key)
{
    if (key == kGameKey) return i18n::text("install.group.title.game");
    if (key == kAssetsKey) return i18n::text("install.group.title.assets");
    if (key == kRuntimeKey) return i18n::text("install.group.title.runtime");
    if (key == kAddonsKey) return i18n::text("install.group.title.addons");
    return i18n::text("install.group.title.reusable");
}

QString groupDescription(const QString &key)
{
    if (key == kGameKey) return i18n::text("install.group.description.game");
    if (key == kAssetsKey) return i18n::text("install.group.description.assets");
    if (key == kRuntimeKey) return i18n::text("install.group.description.runtime");
    if (key == kAddonsKey) return i18n::text("install.group.description.addons");
    return i18n::text("install.group.description.reusable");
}

QString itemName(const QString &item, const QString &rawName)
{
    if (item == QStringLiteral("client")) return i18n::text("install.item.client");
    if (item == QStringLiteral("libraries")) return i18n::text("install.item.libraries");
    if (item == QStringLiteral("asset-index")) return i18n::text("install.item.assetIndex");
    if (item == QStringLiteral("assets")) return i18n::text("install.item.assets");
    if (item == QStringLiteral("java")) return i18n::text("install.item.java");
    if (item == QStringLiteral("logging")) return i18n::text("install.item.logging");
    if (item == QStringLiteral("loader")) return i18n::text("install.item.loader");
    if (item == QStringLiteral("loader-libs")) return i18n::text("install.item.loaderLibs");
    if (item == QStringLiteral("loader-meta")) return i18n::text("install.item.loaderMeta");
    if (item == QStringLiteral("optifine")) return i18n::text("install.item.optifine");
    if (item == QStringLiteral("other")) return i18n::text("install.item.other");
    return rawName.isEmpty() ? item : rawName;
}

QString itemDescription(const QString &item, const VersionPreview &preview, const InstallGroupInput &input)
{
    if (item == QStringLiteral("client")) {
        const auto fileName = QFileInfo(preview.clientPath).fileName();
        return fileName.isEmpty() ? i18n::text("install.item.description.client")
                                  : i18n::text("install.item.description.clientWithFile").arg(fileName);
    }
    if (item == QStringLiteral("libraries")) return i18n::text("install.item.description.libraries");
    if (item == QStringLiteral("asset-index")) {
        return preview.assetIndexId.isEmpty()
            ? i18n::text("install.item.description.assetIndex")
            : i18n::text("install.item.description.assetIndexWithId").arg(preview.assetIndexId);
    }
    if (item == QStringLiteral("assets")) return i18n::text("install.item.description.assets");
    if (item == QStringLiteral("logging")) {
        const auto fileName = QFileInfo(preview.loggingPath).fileName();
        return fileName.isEmpty() ? i18n::text("install.item.description.logging")
                                  : i18n::text("install.item.description.loggingWithFile").arg(fileName);
    }
    if (item == QStringLiteral("java")) {
        if (input.javaReusable) {
            const auto text = input.javaReuseText.isEmpty() ? QString()
                                                            : i18n::text("install.item.javaReuseSuffix").arg(input.javaReuseText);
            return i18n::text("install.item.description.javaReusable").arg(text);
        }
        const auto component = input.javaComponent.isEmpty()
            ? i18n::text("install.item.javaComponentUnknown")
            : input.javaComponent;
        return i18n::text("install.item.description.javaRequired")
            .arg(input.javaMajor)
            .arg(component);
    }
    if (item == QStringLiteral("loader")) {
        if (input.loaderFamily.isEmpty()) return i18n::text("install.item.description.loader");
        return input.loaderBuild.isEmpty()
            ? i18n::text("install.item.description.loaderWithFamily").arg(input.loaderFamily)
            : i18n::text("install.item.description.loaderWithBuild").arg(input.loaderFamily, input.loaderBuild);
    }
    if (item == QStringLiteral("loader-libs"))
        return i18n::text("install.item.description.loaderLibs");
    if (item == QStringLiteral("loader-meta"))
        return i18n::text("install.item.description.loaderMeta");
    if (item == QStringLiteral("optifine")) {
        if (input.optiFineEnabled) {
            QString tail;
            if (!input.optiFineFileName.isEmpty()) tail = i18n::text("install.item.optifineNameSuffix").arg(input.optiFineFileName);
            if (input.optiFinePackageLocal)
                return i18n::text("install.item.description.optifineLocal").arg(tail);
            return i18n::text("install.item.description.optifine").arg(tail);
        }
        return i18n::text("install.item.description.optifineGeneric");
    }
    return i18n::text("install.item.description.other");
}

InstallGroup *findGroup(QVector<InstallGroup> *groups, const QString &key)
{
    for (auto &group : *groups) {
        if (group.key == key) return &group;
    }
    return nullptr;
}

InstallGroupItem *findItem(InstallGroup *group, const QString &key)
{
    if (!group) return nullptr;
    for (auto &item : group->items) {
        if (item.key == key) return &item;
    }
    return nullptr;
}

InstallGroupItem *ensureItem(QVector<InstallGroup> *groups, const InstallGroupInput &input,
                             const QString &groupKey, const QString &itemKey,
                             const QString &rawName)
{
    auto *group = findGroup(groups, groupKey);
    if (!group) return nullptr;
    if (auto *existing = findItem(group, itemKey)) return existing;
    InstallGroupItem item;
    item.key = itemKey;
    item.name = itemName(itemKey, rawName);
    item.description = itemDescription(itemKey, input.preview, input);
    item.optional = groupKey == kAddonsKey;
    group->items.append(item);
    return &group->items.last();
}

void accumulate(InstallGroupItem *item, const PreviewCategory &category)
{
    item->count += category.count;
    if (category.bytes >= 0)
        item->bytes = item->bytes < 0 ? category.bytes : item->bytes + category.bytes;
    item->reusable += category.reusable;
    item->reusableBytes += category.reusableBytes;
    item->unknown += category.unknown;
    if (!item->categories.contains(category.name)) item->categories.append(category.name);
}

void aggregateGroup(InstallGroup *group)
{
    group->count = 0;
    group->bytes = 0;
    group->reusable = 0;
    group->reusableBytes = 0;
    group->unknown = 0;
    group->downloadBytes = 0;
    for (const auto &item : group->items) {
        group->count += item.count;
        group->bytes += item.bytes > 0 ? item.bytes : 0;
        group->reusable += item.reusable;
        group->reusableBytes += item.reusableBytes;
        group->unknown += item.unknown;
        group->downloadBytes += item.downloadBytes();
    }
}

} // namespace

QString formatInstallSize(qint64 bytes)
{
    if (bytes < 0) return i18n::text("install.size.unknown");
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    static const char *units[] = {"KB", "MB", "GB", "TB"};
    double value = bytes;
    int unit = -1;
    while (value >= 1024 && unit < 3) {
        value /= 1024;
        ++unit;
    }
    return QStringLiteral("%1 %2").arg(value, 0, 'f', 1).arg(QString::fromLatin1(units[unit]));
}

qint64 InstallGroupItem::downloadBytes() const
{
    if (bytes < 0) return 0;
    return bytes > reusableBytes ? bytes - reusableBytes : 0;
}

QString InstallGroupItem::summaryText() const
{
    if (count == 0 && bytes <= 0 && reusable == 0 && unknown == 0) return {};
    QStringList parts;
    parts << (count > 0 ? i18n::text("install.item.count").arg(count) : i18n::text("install.item.countUnknown"));
    parts << (bytes < 0 ? i18n::text("install.item.sizeUnknown") : formatInstallSize(bytes));
    if (reusable > 0)
        parts << i18n::text("install.item.reusable").arg(reusable).arg(formatInstallSize(reusableBytes));
    if (unknown > 0) parts << i18n::text("install.item.pending").arg(unknown);
    return parts.join(QStringLiteral(" · "));
}

QVariantMap InstallGroupItem::toVariantMap() const
{
    QVariantMap map;
    map.insert(QStringLiteral("key"), key);
    map.insert(QStringLiteral("name"), name);
    map.insert(QStringLiteral("description"), description);
    map.insert(QStringLiteral("categories"), categories);
    map.insert(QStringLiteral("count"), count);
    map.insert(QStringLiteral("bytes"), bytes);
    map.insert(QStringLiteral("reusable"), reusable);
    map.insert(QStringLiteral("reusableBytes"), reusableBytes);
    map.insert(QStringLiteral("unknown"), unknown);
    map.insert(QStringLiteral("optional"), optional);
    map.insert(QStringLiteral("downloadBytes"), downloadBytes());
    map.insert(QStringLiteral("bytesText"), formatInstallSize(bytes));
    map.insert(QStringLiteral("downloadBytesText"), formatInstallSize(downloadBytes()));
    map.insert(QStringLiteral("summaryText"), summaryText());
    return map;
}

QString InstallGroup::summaryText() const
{
    QString text = i18n::text("install.group.summary").arg(title).arg(count).arg(formatInstallSize(bytes));
    if (reusable > 0)
        text += i18n::text("install.group.summaryReusableSuffix").arg(reusable).arg(formatInstallSize(reusableBytes));
    if (unknown > 0) text += i18n::text("install.group.summaryUnknownSuffix").arg(unknown);
    return text;
}

QVariantMap InstallGroup::toVariantMap() const
{
    QVariantList itemList;
    for (const auto &item : items) itemList << item.toVariantMap();
    QVariantMap map;
    map.insert(QStringLiteral("key"), key);
    map.insert(QStringLiteral("title"), title);
    map.insert(QStringLiteral("description"), description);
    map.insert(QStringLiteral("optional"), optional);
    map.insert(QStringLiteral("items"), itemList);
    map.insert(QStringLiteral("count"), count);
    map.insert(QStringLiteral("bytes"), bytes);
    map.insert(QStringLiteral("reusable"), reusable);
    map.insert(QStringLiteral("reusableBytes"), reusableBytes);
    map.insert(QStringLiteral("unknown"), unknown);
    map.insert(QStringLiteral("downloadBytes"), downloadBytes);
    map.insert(QStringLiteral("bytesText"), formatInstallSize(bytes));
    map.insert(QStringLiteral("downloadBytesText"), formatInstallSize(downloadBytes));
    map.insert(QStringLiteral("summaryText"), summaryText());
    return map;
}

const InstallGroup *InstallGroups::group(const QString &key) const
{
    for (const auto &candidate : groups) {
        if (candidate.key == key) return &candidate;
    }
    return nullptr;
}

const InstallGroupItem *InstallGroups::item(const QString &key) const
{
    for (const auto &group : groups) {
        for (const auto &item : group.items) {
            if (item.key == key) return &item;
        }
    }
    return nullptr;
}

QString InstallGroups::summaryText() const
{
    QString text = i18n::text("install.groups.summary")
                       .arg(formatInstallSize(expectedDownloadBytes), formatInstallSize(reusableBytes));
    if (unknownItems > 0) text += i18n::text("install.groups.summaryUnknownSuffix").arg(unknownItems);
    return text;
}

QVariantList InstallGroups::toGroupList() const
{
    QVariantList list;
    for (const auto &group : groups) list << group.toVariantMap();
    return list;
}

QVariantMap InstallGroups::toVariantMap() const
{
    QVariantMap map;
    map.insert(QStringLiteral("groups"), toGroupList());
    map.insert(QStringLiteral("totalBytes"), totalBytes);
    map.insert(QStringLiteral("expectedDownloadBytes"), expectedDownloadBytes);
    map.insert(QStringLiteral("reusableBytes"), reusableBytes);
    map.insert(QStringLiteral("reusableFiles"), reusableFiles);
    map.insert(QStringLiteral("unknownItems"), unknownItems);
    map.insert(QStringLiteral("fileCount"), fileCount);
    map.insert(QStringLiteral("hasUnknown"), hasUnknown());
    map.insert(QStringLiteral("totalText"), formatInstallSize(totalBytes));
    map.insert(QStringLiteral("expectedDownloadText"), formatInstallSize(expectedDownloadBytes));
    map.insert(QStringLiteral("reusableText"), formatInstallSize(reusableBytes));
    map.insert(QStringLiteral("summaryText"), summaryText());
    map.insert(QStringLiteral("categoryMap"), categoryMap);
    return map;
}

InstallGroups buildInstallGroups(const InstallGroupInput &input)
{
    InstallGroups result;
    // 固定分组顺序：游戏本体、游戏资源、运行环境、附加组件；已可复用最后按需追加。
    for (const auto &key : {kGameKey, kAssetsKey, kRuntimeKey, kAddonsKey}) {
        InstallGroup group;
        group.key = key;
        group.title = groupTitle(key);
        group.description = groupDescription(key);
        group.optional = key == kAddonsKey;
        result.groups.append(group);
    }

    // 原始 PreviewCategory 逐项映射；全空的类别（例如仅用于提示前置库的「Fabric API」）
    // 不生成空条目，其说明由预览的 notes 承担。
    for (const auto &category : input.preview.categories) {
        if (category.count == 0 && category.bytes <= 0 && category.reusable == 0 && category.unknown == 0)
            continue;
        const auto target = targetFor(category.name);
        auto *item = ensureItem(&result.groups, input, target.group, target.item, category.name);
        if (!item) continue;
        accumulate(item, category);
        QVariantMap mapped;
        mapped.insert(QStringLiteral("group"), target.group);
        mapped.insert(QStringLiteral("groupTitle"), groupTitle(target.group));
        mapped.insert(QStringLiteral("item"), target.item);
        mapped.insert(QStringLiteral("itemName"), item->name);
        result.categoryMap.insert(category.name, mapped);
    }

    // Java 运行时：预览不包含 Java 类别时按 Java 要求合成（大小未知，待清单确定）。
    InstallGroup *runtimeGroup = findGroup(&result.groups, kRuntimeKey);
    if (runtimeGroup && !findItem(runtimeGroup, QStringLiteral("java"))
        && (input.javaRequired || input.javaMajor > 0)) {
        InstallGroupItem item;
        item.key = QStringLiteral("java");
        item.name = itemName(item.key, QString());
        item.description = itemDescription(item.key, input.preview, input);
        item.count = 1;
        item.bytes = -1;
        item.reusable = input.javaReusable ? 1 : 0;
        item.reusableBytes = 0;
        item.unknown = 1;
        runtimeGroup->items.append(item);
        QVariantMap mapped;
        mapped.insert(QStringLiteral("group"), kRuntimeKey);
        mapped.insert(QStringLiteral("groupTitle"), groupTitle(kRuntimeKey));
        mapped.insert(QStringLiteral("item"), item.key);
        mapped.insert(QStringLiteral("itemName"), item.name);
        result.categoryMap.insert(i18n::source("install.category.javaRuntime"), mapped);
    }

    // OptiFine：预览不包含 OptiFine 类别时按选择合成一个安装包条目。
    InstallGroup *addonsGroup = findGroup(&result.groups, kAddonsKey);
    if (addonsGroup && input.optiFineEnabled
        && !findItem(addonsGroup, QStringLiteral("optifine"))) {
        InstallGroupItem item;
        item.key = QStringLiteral("optifine");
        item.name = itemName(item.key, QString());
        item.description = itemDescription(item.key, input.preview, input);
        item.optional = true;
        item.count = 1;
        item.bytes = input.optiFinePackageBytes;
        // 任务缓存中已核对或玩家选了本地安装包时，安装包不再需要下载，计入可复用。
        const bool packageAvailable = input.optiFinePackageCached || input.optiFinePackageLocal;
        item.reusable = packageAvailable && input.optiFinePackageBytes >= 0 ? 1 : 0;
        item.reusableBytes = packageAvailable && input.optiFinePackageBytes >= 0
            ? input.optiFinePackageBytes
            : 0;
        item.unknown = input.optiFinePackageBytes < 0 ? 1 : 0;
        addonsGroup->items.append(item);
        QVariantMap mapped;
        mapped.insert(QStringLiteral("group"), kAddonsKey);
        mapped.insert(QStringLiteral("groupTitle"), groupTitle(kAddonsKey));
        mapped.insert(QStringLiteral("item"), item.key);
        mapped.insert(QStringLiteral("itemName"), item.name);
        result.categoryMap.insert(i18n::source("install.category.optifinePackage"), mapped);
    }

    // 条目顺序固定为玩家阅读顺序；未知的附加项排在最后。
    const QStringList gameOrder{QStringLiteral("client"), QStringLiteral("libraries")};
    const QStringList assetsOrder{QStringLiteral("asset-index"), QStringLiteral("assets")};
    const QStringList runtimeOrder{QStringLiteral("java"), QStringLiteral("logging")};
    const QStringList addonsOrder{QStringLiteral("loader"), QStringLiteral("loader-libs"),
                                  QStringLiteral("loader-meta"), QStringLiteral("optifine"),
                                  QStringLiteral("other")};
    for (auto &group : result.groups) {
        const QStringList *order = nullptr;
        if (group.key == kGameKey) order = &gameOrder;
        else if (group.key == kAssetsKey) order = &assetsOrder;
        else if (group.key == kRuntimeKey) order = &runtimeOrder;
        else if (group.key == kAddonsKey) order = &addonsOrder;
        if (!order) continue;
        QVector<InstallGroupItem> sorted;
        for (const auto &key : *order) {
            for (const auto &item : group.items) {
                if (item.key == key) sorted.append(item);
            }
        }
        for (const auto &item : group.items) {
            if (!order->contains(item.key)) sorted.append(item);
        }
        group.items = sorted;
    }

    // 移除没有任何条目的分组（保留标题与顺序）。
    QVector<InstallGroup> nonEmpty;
    for (auto &group : result.groups) {
        if (group.items.isEmpty()) continue;
        aggregateGroup(&group);
        nonEmpty.append(group);
    }
    result.groups = nonEmpty;

    // 已可复用：按类别列出可复用条目数与字节；条目 key 与名称沿用来源条目。
    InstallGroup reusable;
    reusable.key = kReusableKey;
    reusable.title = groupTitle(kReusableKey);
    reusable.description = groupDescription(kReusableKey);
    for (const auto &group : result.groups) {
        if (group.key == kReusableKey) continue;
        for (const auto &item : group.items) {
            if (item.reusable <= 0 || item.reusableBytes <= 0) continue;
            InstallGroupItem entry;
            entry.key = item.key;
            entry.name = item.name;
            entry.description = i18n::text("install.group.reusableEntryDescription");
            entry.categories = item.categories;
            entry.count = item.reusable;
            entry.bytes = item.reusableBytes;
            entry.reusable = 0;          // 已可复用组的条目自身不再重复计可复用
            entry.reusableBytes = 0;
            entry.unknown = 0;
            entry.optional = item.optional;
            reusable.items.append(entry);
        }
    }
    if (!reusable.items.isEmpty()) {
        aggregateGroup(&reusable);
        result.groups.append(reusable);
    }

    // 汇总：只统计前四组（已可复用组是视图，不重复计入）。
    result.totalBytes = 0;
    result.expectedDownloadBytes = 0;
    result.reusableBytes = 0;
    result.reusableFiles = 0;
    result.unknownItems = 0;
    result.fileCount = 0;
    for (const auto &group : result.groups) {
        if (group.key == kReusableKey) continue;
        for (const auto &item : group.items) {
            result.totalBytes += item.bytes > 0 ? item.bytes : 0;
            result.expectedDownloadBytes += item.downloadBytes();
            result.reusableBytes += item.reusableBytes;
            result.reusableFiles += item.reusable;
            result.unknownItems += item.unknown;
            result.fileCount += item.count;
        }
    }
    // 预览已标出的未知项（例如版本描述声明了大小未知的条目）也计入汇总。
    if (input.preview.unknownItems > result.unknownItems) result.unknownItems = input.preview.unknownItems;
    return result;
}
