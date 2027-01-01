#pragma once

#include "catalog.h"
#include "download.h"

#include <QMap>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

// 模组前置库补齐（工单 26）：
// 从所选模组 JAR 的 fabric.mod.json 读取真实依赖声明，区分 Fabric Loader、游戏版本、
// Java、所选模组与前置库（例如 Fabric API），只从已知官方来源补齐能确认的缺项。
// 版本约束按 Fabric Loader 的版本谓词比较；声明不完整、来源未知或与已安装文件冲突时
// 只列出相关模组与待处理项，不猜测版本，也不覆盖已有文件。

// 按 Fabric Loader 的版本谓词语义比较版本。约束不合法时返回 false 并写入 error；
// 约束合法但版本不满足时返回 false 且 error 为空。
bool fabricVersionSatisfies(const QString &version, const QString &constraint,
                            QString *error = nullptr);

// 比较两个 Fabric 版本号：-1 / 0 / 1。构建元数据（+ 之后）不参与比较。
int fabricVersionCompare(const QString &left, const QString &right);

// 一个模组 JAR 的真实声明。只读取 JAR 根部的 fabric.mod.json（META-INF 嵌套 JAR
// 按需另行扫描）。缺少声明或格式错误时 metadataValid 为 false，error 说明原因。
struct ModJarInfo {
    QString path;
    QString fileName;
    QString sha1;
    qint64 size = 0;
    bool metadataFound = false;
    bool metadataValid = false;
    QString error;
    QString loader;  // 目前只接受 Fabric 模组（fabric.mod.json）
    QString id;
    QString name;
    QString version;
    QString environment;
    QStringList provides;
    // 依赖项 id -> 版本范围列表。列表内的多个范围是 OR；同一模组的多个依赖是 AND。
    QMap<QString, QStringList> depends;
    QMap<QString, QStringList> breaks;
    QMap<QString, QStringList> conflicts;
    QStringList nestedJars;
};

// 读取 JAR 元数据与 SHA1；失败时仍会填写 path/fileName/sha1/size，并写入 error。
bool readModJarMetadata(const QString &jarPath, ModJarInfo *info, QString *error = nullptr);

// 目标实例环境。modsDirectory 是唯一会写入的目录；versionDirectory 只读取加载器与游戏
// 版本；javaMajor/javaVersion 由调用方从实例实际使用的 Java 运行时读取。
struct ModDependencyTarget {
    QString modsDirectory;
    QString versionDirectory;
    QString gameVersion;  // 留空时按版本目录解析；实例记录的游戏版本可显式传入
    int javaMajor = 0;
    QString javaVersion;  // 展示用，例如 17.0.21.1
};

struct ModDependencySetup {
    CatalogFetch fetch;      // Modrinth API；只接受官方 Fabric API 项目
    DownloadFetch download;  // 文件下载（Modrinth CDN）
    QString cacheDirectory;  // 预览与确认共用的候选 JAR 缓存；留空时用应用数据目录
    // 与游戏文件相同的来源策略：自动/仅官方源允许从 Modrinth 官方 CDN 取得 Fabric API；
    // 锁定「仅 BMCLAPI」时不会静默改用 Modrinth，而是列出受下载源限制的待处理项。
    // 已经在实例 mods 目录里的有效 Fabric API 仍可直接复用（本地补件不受锁定影响）。
    DownloadSourcePolicy sourcePolicy;
};

struct ModChosenMod {
    ModJarInfo info;
    QString action;  // add / already-present / conflict / invalid
    QString note;
    bool blocking = false;
};

struct ModInstalledMod {
    ModJarInfo info;
    bool valid = false;
};

// 预览里的一个组件：环境（loader/game/java）、所选或已安装模组提供的依赖、待下载的
// 前置库、无法确认来源的依赖，或声明冲突。role 区分 Fabric Loader、Fabric API 与普通前置库。
struct ModDependencyEntry {
    QString id;
    QString name;
    QString role;       // loader / game / java / api / mod / conflict
    QString state;      // satisfied / missing / unresolved / conflict / incompatible / invalid
    QString version;    // 已满足时是实际版本；待下载时是计划安装的版本
    QString source;     // 实例环境 / 已安装文件 / 所选模组 / Modrinth 官方发布
    bool installedSource = false;  // 来源是实例 mods 目录中已安装的模组文件（稳定判断，不依赖本地化 source 文本）
    QStringList constraints;  // 形如 "appleskin: >=0.14.21"
    QStringList requiredBy;
    QString fileName;
    QUrl url;
    QString sha1;
    qint64 size = -1;
    QString note;
    bool blocking = false;
    bool installable = false;  // 仅限已知来源、已核对 SHA1/大小的待下载项
    // 预览不下载 JAR：待下载候选的包身份/内部声明/内嵌模块，以及没有明确子模块依据
    // 的依赖，都在确认取得候选 JAR 后核对；核对通过前不当作已满足，也不写入实例。
    bool verifyAtConfirm = false;
};

struct ModDependencyPreview {
    bool ok = false;
    QString error;
    QString modsDirectory;
    QString versionDirectory;
    QString gameVersion;
    QString loaderName;
    QString loaderVersion;
    int javaMajor = 0;
    QString javaVersion;
    QStringList selectedFiles;
    QVector<ModChosenMod> chosenMods;
    QVector<ModInstalledMod> installedMods;
    QVector<ModDependencyEntry> entries;
    QStringList notes;

    bool hasBlocking() const;
    bool hasChanges() const;
    bool installable() const;
    int modsToAdd() const;
    int dependenciesToDownload() const;
    int pendingVerificationCount() const;
    qint64 downloadBytes() const;
};

struct ModDependencyInstallResult {
    bool ok = false;
    QString error;
    int added = 0;
    int reused = 0;
    int downloaded = 0;
    qint64 bytes = 0;
    QStringList addedFiles;
    QStringList reusedFiles;
    QStringList notes;
};

// 界面与命令行共用的应用接口。preview 只读取实例目录并写入模组缓存（候选 JAR），
// 不改动实例模组目录；confirm 按预览快照重新核对来源与目标后，才把所选模组和缺少的
// 前置库写入 mods 目录。已有文件永不覆盖；失败或取消时不留下本次新增的文件。
class ModDependencyApp {
public:
    explicit ModDependencyApp(ModDependencySetup setup = {});

    ModDependencyPreview preview(const ModDependencyTarget &target,
                                 const QStringList &modFiles) const;
    ModDependencyInstallResult confirm(const ModDependencyPreview &preview) const;

    QString cacheDirectory() const;
    const ModDependencySetup &setup() const { return config; }

private:
    ModDependencySetup config;
};

QString modDependencyStateLabel(const QString &state);
QString modChosenActionLabel(const QString &action);
QString modDependencyRoleLabel(const QString &role);
QString modDependencyPreviewText(const ModDependencyPreview &preview);
QString modDependencyInstallText(const ModDependencyInstallResult &result);
