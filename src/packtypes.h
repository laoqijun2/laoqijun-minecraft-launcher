#pragma once

#include "download.h"
#include "i18n.h"
#include <QHash>
#include <QMap>
#include <QStringList>
#include <QUrl>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>
#include <functional>

namespace packs {

// 可重译文案：保存“稳定键 + 原始参数/嵌套文案”或“原文”，读取时按当前语言渲染。
// 简单文案用共用 i18n::Message（i18n::message(key, args) / Message::raw）保存并在 render()
// 时渲染；参数中嵌套文案用 spec() 的 QVariantMap 表示，渲染时递归按当前语言重算，
// 绝不从已翻译字符串反查键。QString 隐式构造为原文直通，不查表、不格式化。
// spec() 是给 QML 快照用的纯数据（{key,args} / {raw} / {join} / {concat}），
// 已打开的窗口可保存它并在语言切换后重新渲染，避免把一次性译文串写死。
class LocalizedText {
public:
    LocalizedText() = default;
    // 原文直通（兼容旧字符串与外部错误/路径/玩家内容）；即使恰好等于稳定键也不查表。
    LocalizedText(const QString &raw) { m_spec.insert(QStringLiteral("raw"), raw); m_message = i18n::Message::raw(raw); }
    LocalizedText(const char *raw)
        : LocalizedText(raw ? QString::fromUtf8(raw) : QString()) {}

    // 稳定键 + 原始参数（参数可为原始值或嵌套文案的 spec()）。
    static LocalizedText keyed(const char *key, const QVariantList &args = QVariantList())
    {
        if (!key || !*key) return LocalizedText();
        QVariantMap spec;
        spec.insert(QStringLiteral("key"), QString::fromUtf8(key));
        spec.insert(QStringLiteral("args"), args);
        return fromSpec(spec);
    }
    static LocalizedText keyed(const QString &key, const QVariantList &args = QVariantList())
    {
        if (key.isEmpty()) return LocalizedText();
        QVariantMap spec;
        spec.insert(QStringLiteral("key"), key);
        spec.insert(QStringLiteral("args"), args);
        return fromSpec(spec);
    }
    static LocalizedText raw(const QString &text) { return LocalizedText(text); }
    static LocalizedText fromSpec(const QVariantMap &spec)
    {
        LocalizedText text;
        text.m_spec = spec;
        const bool raw = spec.contains(QStringLiteral("raw"));
        const bool keyed = spec.contains(QStringLiteral("key"));
        const bool nested = spec.contains(QStringLiteral("join")) || spec.contains(QStringLiteral("concat"));
        if (raw && !keyed && !nested) {
            text.m_message = i18n::Message::raw(spec.value(QStringLiteral("raw")).toString());
            text.m_simple = true;
            return text;
        }
        if (keyed && !nested) {
            const QVariantList args = spec.value(QStringLiteral("args")).toList();
            bool hasNested = false;
            for (const QVariant &arg : args) {
                if (arg.metaType().id() == QMetaType::QVariantMap) { hasNested = true; break; }
            }
            if (!hasNested) {
                text.m_message = i18n::message(spec.value(QStringLiteral("key")).toString(), args);
                text.m_simple = true;
                return text;
            }
        }
        text.m_simple = false;
        return text;
    }
    // 按顺序拼接多段文案（例如错误正文后附上外部撤销失败原因）。
    static LocalizedText concat(const QList<LocalizedText> &parts)
    {
        QVariantList specs;
        for (const auto &part : parts) specs.append(part.spec());
        QVariantMap spec;
        spec.insert(QStringLiteral("concat"), specs);
        return fromSpec(spec);
    }
    // 原始条目之间用本地化的分隔符连接（分隔符本身随语言切换重译）。
    static LocalizedText joined(const QStringList &parts, const char *separatorKey)
    {
        QVariantList list;
        for (const QString &part : parts) list.append(part);
        QVariantMap spec;
        spec.insert(QStringLiteral("join"), list);
        spec.insert(QStringLiteral("sep"), keyed(separatorKey).spec());
        return fromSpec(spec);
    }

    bool isEmpty() const
    {
        if (m_simple) return m_message.isEmpty();
        if (m_spec.contains(QStringLiteral("raw"))) return m_spec.value(QStringLiteral("raw")).toString().isEmpty();
        if (m_spec.contains(QStringLiteral("join"))) return m_spec.value(QStringLiteral("join")).toList().isEmpty();
        if (m_spec.contains(QStringLiteral("concat"))) {
            for (const QVariant &part : m_spec.value(QStringLiteral("concat")).toList())
                if (!fromSpec(part.toMap()).isEmpty()) return false;
            return true;
        }
        return m_spec.value(QStringLiteral("key")).toString().isEmpty();
    }

    QString render() const
    {
        if (m_simple) return m_message.render();
        return renderSpec(m_spec);
    }

    QVariantMap spec() const { return m_spec; }

    static QString renderSpecValue(const QVariant &value);
    static QString renderSpec(const QVariantMap &spec);

private:
    QVariantMap m_spec;
    i18n::Message m_message; // 简单键/原文优先用共用 Message 渲染
    bool m_simple = true;
};

inline QString LocalizedText::renderSpecValue(const QVariant &value)
{
    if (value.metaType().id() == QMetaType::QVariantMap)
        return renderSpec(value.toMap());
    if (value.metaType().id() == QMetaType::QVariantList) {
        QString out;
        for (const QVariant &part : value.toList()) out += renderSpecValue(part);
        return out;
    }
    return value.toString();
}

inline QString LocalizedText::renderSpec(const QVariantMap &spec)
{
    if (spec.contains(QStringLiteral("raw")))
        return spec.value(QStringLiteral("raw")).toString();
    if (spec.contains(QStringLiteral("concat"))) {
        QString out;
        for (const QVariant &part : spec.value(QStringLiteral("concat")).toList())
            out += renderSpecValue(part);
        return out;
    }
    if (spec.contains(QStringLiteral("join"))) {
        const QString separator = renderSpecValue(spec.value(QStringLiteral("sep")));
        QStringList parts;
        for (const QVariant &part : spec.value(QStringLiteral("join")).toList())
            parts << renderSpecValue(part);
        return parts.join(separator);
    }
    const QString key = spec.value(QStringLiteral("key")).toString();
    if (key.isEmpty()) return QString();
    const QVariantList args = spec.value(QStringLiteral("args")).toList();
    if (args.isEmpty()) return i18n::translate(key);
    QVariantList rendered;
    rendered.reserve(args.size());
    for (const QVariant &arg : args) rendered.append(renderSpecValue(arg));
    return i18n::translate(key, QVariant::fromValue(rendered));
}

// Paths inside a pack and paths relative to the instance use forward slashes.
struct File {
    QString path;           // e.g. mods/example.jar, empty when only platform IDs are known
    QString source;         // relative to the unpacked source root, empty for a download
    QString platform;       // modrinth, curseforge, ftb, direct
    QString projectId;
    QString versionId;      // Modrinth version ID or CurseForge file ID
    QStringList urls;
    QString sha1, sha512, sha256;
    qint64 size = -1;
    bool required = true;
    QString title;
    QString alternatePlatform, alternateProjectId, alternateVersionId;
    QString componentKind;  // 组件专用补件：patch / replacement / optifine；普通文件为空
};

struct Manifest {
    QString format, name, icon, description, version;
    QString minecraft, loader, loaderVersion; // none, fabric, quilt, forge, neoforge, liteloader, legacyfabric
    QList<File> files;
    QStringList warnings;
    QString componentPlan;  // game.txt 的 components= 紧凑 JSON 单行；旧包或未声明时为空
};

using Progress = std::function<void(const QString &, qint64, qint64)>;
// 可重译进度：PackController 通过它保存稳定键+原始参数；未设置时退回 Progress 的原文串。
using LocalizedProgress = std::function<void(const LocalizedText &, qint64, qint64)>;
struct Context {
    DownloadCancelPtr cancel;
    Progress progress;
    LocalizedProgress localizedProgress;
    DownloadSourcePolicy policy;
    QString curseKey;
    bool cancelled() const { return cancel && cancel->isCancelled(); }
    // 树形导出的精确快照模式（exportSelected 设置）：paths 是预览已确认的普通文件叶与
    // 空目录，writeLqj 不再扫描或递归目录；snapshotDirs 列出允许写成空目录项的相对路径，
    // 其余路径必须仍是普通文件。类型/存在性变化或符号链接一律拒绝，避免把预览后新增的
    // 内容或未授权文件带进包。未开启时 writeLqj 传目录仍按旧行为递归收集。
    bool exactSnapshot = false;
    QStringList snapshotDirs;
};

// Pack formats. The caller supplies a local, unpacked directory.
bool parse(const QString &root, Manifest *result, QString *error);
QString modLine(const File &file); // single compact UTF-8 JSON record in mods.txt
bool parseModLine(const QString &line, File *file, QString *error);

// Archives. The caller owns empty destination directories and validates final paths too.
bool unpack(const QString &archive, const QString &root, const Context &ctx, QString *error);
bool safePath(const QString &relative);

// 实例内相对路径能否随包导出。与 writeLqj 的排除保持一致：不安全的路径、启动器内部
// .launcher、保留区（.lqj-patches、versions/libraries/assets）、账号/凭据、日志、OptiFine
// 二进制与原版核心/服务端 JAR 返回 false；普通目录可在内部继续递归筛选。合法配置与资源
// （如 config/optifine、resourcepacks/<包>/optifine）和普通模组不受影响。
bool exportablePath(const QString &relative);

// 校验并规范化 LQJ 组件计划（game.txt 的 components= 字段）。raw 为空表示未声明；成功时
// normalized 为紧凑单行 JSON（空串表示未声明）。minecraft 用于识别原版核心文件名。
// 不能包含 URL、绝对路径、命令、Java 参数或未知组件；随包补丁只接受普通 JAR 文件名，
// 补丁与替换 JAR 也不能共用同一 hash（替换 JAR 的字节不能借补丁重复分发）。
bool normalizeComponentPlan(const QString &raw, const QString &minecraft, QString *normalized,
                            QString *error);
bool copyFile(const QString &sourceRoot, const QString &source, const QString &targetRoot,
              const QString &target, const Context &ctx, QString *error);
bool writeLqj(const QString &instanceRoot, const Manifest &manifest, const QStringList &paths,
              const QString &output, const Context &ctx, QString *error);
// 组件重载：patchFiles 的 key 是小写 SHA256，value 是已授权位于
// instanceRoot/.launcher/components 下的本地文件绝对路径。只有 componentPlan 中
// bundled=true 的补丁会校验 SHA256 并归档到 data/.lqj-patches/<hash>.jar；其余条目忽略。
bool writeLqj(const QString &instanceRoot, const Manifest &manifest, const QStringList &paths,
              const QString &output, const Context &ctx, QString *error,
              const QMap<QString, QString> &patchFiles);

// Network and recovery. Local replacements go through the same size and hash checks.
bool fetchPack(const QUrl &url, const QString &output, const Context &ctx, QString *error);
bool materialize(File *file, const QString &localReplacement, const QString &emptyRoot,
                 const Context &ctx, QString *error);
bool identify(const QString &localFile, File *file, const Context &ctx, QString *error);

} // namespace packs
