#pragma once

#include "componentstate.h"
#include "instances.h"
#include "install.h"
#include "packtypes.h"
#include <QTemporaryDir>
#include <memory>

namespace packs {

struct Selection {
    File file;
    bool selected = false;
    QString error, replacement;
    bool isMod = false;
    // 导出树（forExport/exportItems）：扁平先序行。顶层 depth=0，子项逐级 +1。
    // selected=true 表示随包；mode 为 bundle/manifest/exclude（目录由子项汇总）。
    // 补丁是独立 isPatch 行（file.sha256=补丁哈希、file.path=.lqj-patches/<hash>.jar），
    // 默认不选，选中表示作者确认可分发；patchIndex 指向 components::Plan::patches。
    bool isDir = false;
    int depth = 0;
    QString mode;       // bundle / manifest / exclude（目录由子项汇总）
    bool isPatch = false;
    bool partial = false; // 仅目录：部分子项随包（半选）
    // 目录直接含符号链接或特殊文件：不能作为「空目录」传给 writeLqj（会被拒绝）。
    bool hasUnsupported = false;
    int patchIndex = -1;
    // 可重译的条目错误/标题（稳定键+原始参数，或外部错误原文）；error/title 保留为当前语言
    // 渲染结果以兼容旧接口与既有断言，界面优先读取 errorText/titleText 并在语言切换后重算。
    LocalizedText errorText;
    LocalizedText titleText;
};

// The extracted source lives until the preview is discarded, including after a failed import.
struct Preview {
    std::shared_ptr<QTemporaryDir> temporary;
    QString root;
    Manifest manifest;
    QList<Selection> entries;
};

struct Setup {
    CatalogSetup catalog;
    InstallSetup install;
    DownloadOptions options;
    bool allowJavaDownload = true;
};

struct Prepared {
    std::shared_ptr<QTemporaryDir> staging;
    QString versionDirectory, java;
    // 导入所得的组件方案：准备阶段已把补丁/替换缓存与受管 OptiFine 模组放进暂存实例，
    // commit 时传入 InstanceRequest.components 交给 InstanceStore::create 持久化。
    components::Plan components;
};

Preview inspectSource(const QString &source, const Context &ctx, QString *error);
Prepared prepare(Preview *preview, const Setup &setup, const Context &ctx, QString *error);
GameInstance commit(InstanceStore &store, const InstanceRequest &request,
                    const Prepared &prepared, QString *error);
Preview forExport(const GameInstance &instance, QString *error);
bool exportSelected(const Preview &preview, const QString &output, const Context &ctx, QString *error);

// 可重译版本：错误以 LocalizedText 输出（稳定键+参数或外部原文），界面据此在语言切换后重算。
// QString 版本保留为兼容入口，返回同一条文案的当前语言渲染结果。
Preview inspectSource(const QString &source, const Context &ctx, LocalizedText *error);
Prepared prepare(Preview *preview, const Setup &setup, const Context &ctx, LocalizedText *error);
GameInstance commit(InstanceStore &store, const InstanceRequest &request,
                    const Prepared &prepared, LocalizedText *error);
Preview forExport(const GameInstance &instance, LocalizedText *error);
bool exportSelected(const Preview &preview, const QString &output, const Context &ctx, LocalizedText *error);

} // namespace packs
