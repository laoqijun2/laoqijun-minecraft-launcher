#pragma once

#include "download.h"
#include <QHash>
#include <QMap>
#include <QStringList>
#include <QUrl>
#include <functional>

namespace packs {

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
struct Context {
    DownloadCancelPtr cancel;
    Progress progress;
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
