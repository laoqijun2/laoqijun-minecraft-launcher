#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QStringList>

// 游戏实例的组件方案：玩家选定的一套游戏版本、加载器、OptiFine、LWJGL、补丁与
// 客户端替换。作为普通值类型在实例索引、整合包清单与界面之间传递。
//
// 约定：
//  - loader 取 loaderKeys() 中的值，空串按 none 处理；
//  - optiFine 是 OptiFine 构建标识（例如 HD_U_I6），空表示未启用；
//  - lwjgl 为空表示随版本，非空是目标库版本号；
//  - hash/optiFineHash/replacement 是 64 位小写十六进制 SHA256；
//  - patches 顺序即覆盖顺序，越靠后越优先；enabled=false 的补丁不参与合成；
//  - optiFineMod 是 mods/ 下的纯文件名，optiFineHash 是受管组合 OptiFine 模组的 SHA256；
//  - disabledLoader/disabledLoaderVersion/disabledOptiFine 记录被禁用但仍保留的组件，
//    方便重新启用；启用中的 loader/optiFine 与对应的 disabled* 不会同时非空；
//  - versionDirectory 与 javaExecutable 是本机路径，只在实例索引里有效，
//    不写入整合包（见 toPackJson/withoutHostPaths）。
//
// 这里只实现与上下文无关的读写；路径是否落在实例/游戏目录内、缓存哈希是否可信等
// 安全检查由 InstanceStore 在保存时完成。
namespace components {

// 模组加载器的稳定键。整合包清单、实例索引与界面共用同一组取值。
inline const QStringList &loaderKeys()
{
    static const QStringList keys{QStringLiteral("none"), QStringLiteral("fabric"),
                                  QStringLiteral("forge"), QStringLiteral("neoforge"),
                                  QStringLiteral("quilt"), QStringLiteral("legacyfabric"),
                                  QStringLiteral("liteloader")};
    return keys;
}

inline bool validLoaderKey(const QString &loader)
{
    return loaderKeys().contains(loader);
}

// 补丁（或模组）JAR：hash 指向实例 .launcher/components/blobs/<hash>.jar，
// name 是玩家可辨认的纯文件名，enabled=false 表示保留但不参与覆盖。
struct Patch {
    QString hash;
    QString name;
    bool enabled = true;

    bool operator==(const Patch &other) const
    {
        return hash == other.hash && name == other.name && enabled == other.enabled;
    }
    bool operator!=(const Patch &other) const { return !(*this == other); }
};

struct Plan {
    QString versionDirectory;
    QString javaExecutable;
    QString minecraft;
    QString loader;
    QString loaderVersion;
    QString optiFine;
    QString lwjgl;
    QList<Patch> patches;
    QString replacement;
    QString replacementName;
    bool replacementEnabled = true;
    QString disabledLoader;
    QString disabledLoaderVersion;
    QString disabledOptiFine;
    QString optiFineMod;
    QString optiFineHash;

    bool operator==(const Plan &other) const
    {
        return versionDirectory == other.versionDirectory
               && javaExecutable == other.javaExecutable && minecraft == other.minecraft
               && loader == other.loader && loaderVersion == other.loaderVersion
               && optiFine == other.optiFine && lwjgl == other.lwjgl
               && patches == other.patches && replacement == other.replacement
               && replacementName == other.replacementName
               && replacementEnabled == other.replacementEnabled
               && disabledLoader == other.disabledLoader
               && disabledLoaderVersion == other.disabledLoaderVersion
               && disabledOptiFine == other.disabledOptiFine
               && optiFineMod == other.optiFineMod && optiFineHash == other.optiFineHash;
    }
    bool operator!=(const Plan &other) const { return !(*this == other); }
};

// 实例缓存中组件 JAR 的相对路径规则：.launcher/components/blobs/<hash>.jar。
// 补丁、客户端替换与受管组合 OptiFine 模组都使用同一位置；完整路径为
// <instanceDir>/<blobRelativePath(hash)>。
inline QString blobRelativePath(const QString &hash)
{
    return QStringLiteral(".launcher/components/blobs/") + hash + QStringLiteral(".jar");
}

inline QJsonObject patchToJson(const Patch &patch)
{
    return QJsonObject{{QStringLiteral("hash"), patch.hash},
                       {QStringLiteral("name"), patch.name},
                       {QStringLiteral("enabled"), patch.enabled}};
}

// 完整 JSON：包含本机路径，用于实例索引。
inline QJsonObject toJson(const Plan &plan)
{
    QJsonArray patches;
    for (const auto &patch : plan.patches) patches.append(patchToJson(patch));
    return QJsonObject{
        {QStringLiteral("versionDirectory"), plan.versionDirectory},
        {QStringLiteral("javaExecutable"), plan.javaExecutable},
        {QStringLiteral("minecraft"), plan.minecraft},
        {QStringLiteral("loader"), plan.loader},
        {QStringLiteral("loaderVersion"), plan.loaderVersion},
        {QStringLiteral("optiFine"), plan.optiFine},
        {QStringLiteral("lwjgl"), plan.lwjgl},
        {QStringLiteral("patches"), patches},
        {QStringLiteral("replacement"), plan.replacement},
        {QStringLiteral("replacementName"), plan.replacementName},
        {QStringLiteral("replacementEnabled"), plan.replacementEnabled},
        {QStringLiteral("disabledLoader"), plan.disabledLoader},
        {QStringLiteral("disabledLoaderVersion"), plan.disabledLoaderVersion},
        {QStringLiteral("disabledOptiFine"), plan.disabledOptiFine},
        {QStringLiteral("optiFineMod"), plan.optiFineMod},
        {QStringLiteral("optiFineHash"), plan.optiFineHash},
    };
}

// 宽容读取：类型不符的字段退回到默认值；合法性与路径范围由调用方（InstanceStore）
// 或 List 读取方再核对，避免手改坏一个字段就丢掉整个实例。
inline Plan fromJson(const QJsonObject &object)
{
    Plan plan;
    plan.versionDirectory = object.value(QStringLiteral("versionDirectory")).toString();
    plan.javaExecutable = object.value(QStringLiteral("javaExecutable")).toString();
    plan.minecraft = object.value(QStringLiteral("minecraft")).toString();
    plan.loader = object.value(QStringLiteral("loader")).toString();
    plan.loaderVersion = object.value(QStringLiteral("loaderVersion")).toString();
    plan.optiFine = object.value(QStringLiteral("optiFine")).toString();
    plan.lwjgl = object.value(QStringLiteral("lwjgl")).toString();
    for (const auto &value : object.value(QStringLiteral("patches")).toArray()) {
        if (!value.isObject()) continue;
        const auto entry = value.toObject();
        Patch patch;
        patch.hash = entry.value(QStringLiteral("hash")).toString();
        patch.name = entry.value(QStringLiteral("name")).toString();
        patch.enabled = entry.value(QStringLiteral("enabled")).toBool(true);
        plan.patches.append(patch);
    }
    plan.replacement = object.value(QStringLiteral("replacement")).toString();
    plan.replacementName = object.value(QStringLiteral("replacementName")).toString();
    plan.replacementEnabled = object.value(QStringLiteral("replacementEnabled")).toBool(true);
    plan.disabledLoader = object.value(QStringLiteral("disabledLoader")).toString();
    plan.disabledLoaderVersion =
        object.value(QStringLiteral("disabledLoaderVersion")).toString();
    plan.disabledOptiFine = object.value(QStringLiteral("disabledOptiFine")).toString();
    plan.optiFineMod = object.value(QStringLiteral("optiFineMod")).toString();
    plan.optiFineHash = object.value(QStringLiteral("optiFineHash")).toString();
    return plan;
}

// 去掉本机路径后的副本：整合包与任何跨机器数据只记录组件选择，不写入实例外路径。
inline Plan withoutHostPaths(const Plan &plan)
{
    Plan copy = plan;
    copy.versionDirectory.clear();
    copy.javaExecutable.clear();
    return copy;
}

// 写入整合包/跨机器清单的 JSON：不包含 versionDirectory 与 javaExecutable。
inline QJsonObject toPackJson(const Plan &plan)
{
    return toJson(withoutHostPaths(plan));
}

} // namespace components
