# 下载域 API（工单 03，供 04 QML 下载页使用）

实现代理：download-domain。新增文件：

- `src/versiontypes.h/.cpp`：`VersionPartition`、`VersionClassification`、`VersionClassifier`、`versionReleaseDate()`
- `src/versionlistmodel.h/.cpp`：`VersionListModel`（`QAbstractListModel`，分区头 + 版本行）
- `src/installgroups.h/.cpp`：安装清单分组纯函数（`buildInstallGroups()`、`formatInstallSize()`）
- `src/downloadcontroller.h/.cpp`：`DownloadController`（`QObject`，无控件依赖）
- 测试：`tests/tst_versionmodel.cpp` + `tests/versionmodel.pro`；`tests/tst_downloadcontroller.cpp` + `tests/downloadcontroller.pro`
- 已更新 `launcher.pro`（新增 SOURCES/HEADERS）与 `scripts/check.sh`（新增 `versionmodel`、`downloadcontroller` 套件行）。

## 1. 版本分类与列表模型

`VersionClassifier::classify(id, type)`：

| 分区 | key | 标题 | 标签（行内） |
|---|---|---|---|
| 正式版 | `release` | 正式版 | 正式版 |
| 快照版 | `snapshot` | 快照版 | 预发布（`-preN`/`-pre-N`）、候选（`-rcN`/`-rc-N`）、快照 |
| 远古版本 | `old` | 远古版本 | Alpha（old_alpha）、Beta（old_beta） |
| 愚人节版本 | `aprilfools` | 愚人节版本 | 愚人节版本 |
| 其他 | `other` | 其他 | 其他 |

愚人节静态名单（精确字符串，优先于清单 type）：`15w14a`、`1.RV-Pre1`、`3D Shareware v1.34`、`20w14infinite`、`22w13oneblockatatime`、`23w13a_or_b`、`24w14potato`、`25w14craftmine`、`26w14a`（待人工复核）。来源与更新方法见 `src/versiontypes.h` 注释（`version_manifest_v2.json`，2026-12-25 取数）。

`VersionListModel`（QML：`model: downloads.versionModel` 或直接属性绑定）：

- 角色（`roleNames`）：`type`（`"header"`/`"version"`）、`partition`、`partitionLabel`、`label`（头：分区名；版本行：类型标签）、`count`（头：可见版本数）、`expanded`、`versionId`、`tag`、`tagKey`、`releaseDate`（`yyyy-MM-dd` 本地日期）、`isLatestRelease`、`isLatestSnapshot`、`installed`、`rawType`。
- 方法：`toggleSection(partitionKey)`、`setSearch(text)`、`setInstalledVersions(ids)`、`setInstalledVersion(id, bool)`、`get(row)`（返回整行 map）、`rowOfVersion(id)`（不可见返回 -1）、`expandedPartitions()`。
- 属性：`versionCount`、`visibleVersionCount`、`search`、`empty`（无可见行；搜索无结果或清单为空）、`catalogEmpty`、`searchActive`；信号 `changed()`。
- 默认仅正式版展开；折叠状态按分区记忆；搜索不区分大小写、多词按空格 AND，匹配版本号 + 类型词（中文/英文别名：正式版/release、快照/snapshot、预发布/pre、候选/rc、Alpha/Beta、远古/old、愚人节/april、其他/other）；命中分区自动展开、空分区隐藏；搜索期间对分区头的折叠只影响本次搜索，清空搜索恢复用户折叠状态；分区内保持清单顺序（新→旧）。

QML 片段：

```qml
ListView {
    model: downloads.versionModel
    delegate: ItemDelegate {
        visible: model.type === "header"
        text: model.type === "header"
              ? model.label + "（" + model.count + "）"
              : ""   // 头行只显示标题与数量；展开态用 model.expanded / model.partition
        onClicked: if (model.type === "header") downloads.versionModel.toggleSection(model.partition)
    }
}
// 实际页面通常用两个 delegate（或 Loader）分别渲染 header / version 行：
// version 行：model.versionId、model.tag、model.releaseDate、model.isLatestRelease、model.isLatestSnapshot
// 点击版本行：downloads.selectVersion(model.versionId)
```

## 2. 安装清单分组（`installgroups.h`）

`buildInstallGroups(InstallGroupInput)` → `InstallGroups`（纯函数）：

- 分组顺序：`game` 必需项·游戏本体（客户端、依赖库）→ `assets` 必需项·游戏资源（资源索引、资源对象）→ `runtime` 必需项·运行环境（Java 运行时、日志配置）→ `addons` 附加组件（可选）（模组加载器、加载器依赖库、加载器版本配置、OptiFine 安装包、其他）→ `reusable` 已可复用（仅列可复用数/字节 > 0 的条目；无可复用项时该组不出现）。
- 每项：`key`、`name`、`description`（一句说明）、`categories`（原始 `PreviewCategory` 名称，保留映射）、`count`、`bytes`（-1=未知）、`reusable`、`reusableBytes`、`unknown`、`optional`、`downloadBytes`、`summaryText`。
- 汇总：`totalBytes`、`expectedDownloadBytes`（已知大小项 `max(0, bytes - reusableBytes)` 之和）、`reusableBytes`、`reusableFiles`、`unknownItems`（含 Java/OptiFine 合成项的未知大小）、`fileCount`、`categoryMap`（原始类别名 → {group, groupTitle, item, itemName}）。
- 合成项：预览不含 Java 类别时按 `javaDeclared/javaMajor/javaComponent/javaReusable` 合成「Java 运行时」（大小未知 unknown=1，可复用时 reusable=1）；预览不含 OptiFine 类别且启用 OptiFine 时合成「OptiFine 安装包」（本地包/缓存包计可复用、不计下载；尚未取得时 unknown=1）。
- 每个 struct 有 `toVariantMap()` / `toGroupList()`，含格式化文本：`bytesText`、`downloadBytesText`、`summaryText`、`expectedDownloadText`、`reusableText`、`totalText`、`groupSummaries`。QML 不重复计算大小。

## 3. DownloadController

### 构造与注入

```cpp
CatalogSetup catalog;
catalog.fetch = httpFetch();                  // 真实启动器
catalog.cache = CatalogCache::defaults();
catalog.reuseRoot = existingGameRoot;         // 可复用来源（现有游戏目录），可为空
catalog.source = sourcePolicy;                // 自动/锁定
InstallSetup install;
install.fetch = catalog.fetch;
install.download = httpDownloadFetch();
install.source = sourcePolicy;
install.gameRoot = gameRoot;
install.javaRoot = javaRoot;
install.systemJava = systemJavaPath;          // 可执行文件或运行时目录
auto *downloads = new DownloadController(catalog, install, parent);
downloads->setDownloadOptions(options);       // 下载档位/并发/限速预留；cancel/recoveries 由控制器填写
```

另有 `setCatalogSetup()`、`setInstallSetup()`（安装位置/系统 Java 变化后调用，会刷新 Java 可复用、分组、确认数据与可用性）、`setFetch()`、`setDownloadFetch()`。

### Q_PROPERTY（全部带 NOTIFY）

- 清单：`catalogLoading`、`catalogLoaded`、`catalogError`、`catalogEmpty`、`latestRelease`、`latestSnapshot`、`catalogSourceText`（如「Mojang 官方版本清单（在线/本地缓存）」）、`catalogNotes`、`versionModel`（CONSTANT）。
- 自动/选中：`autoVersion`（`"latestRelease"` 默认 / `"latestSnapshot"` / `""` 手动；可写，`setAutoVersion()` 会切换选中版本）、`selectedVersionId`、`selectedVersion`（map：id/type/tag/tagKey/partition/partitionKey/releaseDate/isLatestRelease/isLatestSnapshot）。
- 预览：`previewLoading`、`previewReady`、`previewBlocked`、`previewError`、`preview`（map）、`previewGated`、`previewGateError`、`previewRecovery`、`previewAllowMetadataSwitch`。
- 加载器：`loadersLoading`、`loaderFamilies`、`loaderFamily`（none/forge/neoforge/fabric/quilt/optifine/liteloader/legacyfabric）、`loaderFamilyName`、`loaderBuild`、`loaderStatus`、`loaderError`。
- OptiFine：`optiFineLoading`、`optiFineBuilds`、`optiFineBuild`、`optiFineEnabled`、`optiFineStatus`、`optiFineGuidance`、`optiFinePackagePath`、`optiFinePackageReady`、`optiFinePackageMessage`、`optiFinePackageProblem`、`optiFineCompatibility`（map：status/label/installable/summary/reason/alternatives/evidence）、`optiFinePageUrl`。
- 清单/确认：`installGroups`（QVariantList）、`installSummary`（QVariantMap）、`confirmation`（QVariantMap，含 `text`）、`confirmationText`、`installReady`、`installBlockedReason`。
- 安装状态：`installState`（`idle/running/succeeded/failed/cancelled`）、`installing`、`cancelling`、`installError`、`installRecoveryActions`、`installNotes`、`pausedFiles`、`installGated`、`installResult`（map，含 installed 信息）、`installSummaryText`、`installStatusText`。
- 进度：`progressPhase`、`progressCurrentFile`、`progressCurrentSource`、`progressFilesTotal`、`progressFilesCompleted`、`progressBytesTotal`、`progressBytesCompleted`、`progressBytesInFlight`、`progressValue`（0..1，按 `(completedBytes + inFlightBytes) / totalBytes`；无字节信息时按文件计数）、`progressText`、`progressSourceSummary`。

### Q_INVOKABLE

- `loadCatalog()`、`refresh()`、`cancelLoad()`
- `selectVersion(id)`（手动选择会清空 `autoVersion`）、`setAutoVersion(key)`、`refreshPreview()`、`retryPreviewMetadata()`（授权仅为元数据换源并重取预览/加载器）
- `selectLoaderFamily(key)`、`selectLoaderBuild(build)`、`selectOptiFine(build)`（空=不安装）、`selectOptiFinePackage(path)`（空=清除本地包）、`clearOptiFinePackage()`
- `install()`（bool）、`retryInstall()`（bool，重试同一份清单）、`cancel()`
- `recoverLocalFile(relativePath, localPath)`、`recoverOtherSource(relativePath)`、`recoverMetadataSource()`、`clearRecoveries()`

### 信号

`catalogChanged`、`selectionChanged`、`previewChanged`、`loadersChanged`、`loaderSelectionChanged`、`optiFineChanged`、`installGroupsChanged`、`confirmationChanged`、`installAvailabilityChanged`、`installStateChanged`、`progressChanged`、`autoVersionChanged`、`installFinished(bool ok)`、`installSucceeded`、`installFailed`、`installCancelled`。

### 关键数据结构

`loaderFamilies`（顺序：none、forge、neoforge、fabric、quilt、optifine、liteloader、legacyfabric）：

```json
{ "key": "fabric", "name": "Fabric Loader", "kind": "fabric", "available": true,
  "selected": false, "status": "Fabric Loader：3 个可用构建，最新稳定版 0.20.1",
  "error": "", "total": 3, "limit": 25, "fromCache": false,
  "latestStable": "0.20.1", "recommendedBuild": "0.20.1",
  "entries": [ { "build": "0.20.1", "label": "Fabric Loader 0.20.1", "stable": true,
                 "recommended": false, "requiredJavaMajor": 0, "selected": false } ] }
```

- Forge/NeoForge 上限 200（标签带「（推荐）」与「（测试版）」），其余 25；无匹配时 `available=false` 且 `error` 为说明文本。
- `optifine` 族的 `entries` 即 `optiFineBuilds`：`{build, displayName, fileName, preview, forgeVersion, releaseDate, label, compatibilityKey, compatibilityLabel, installable, recommended, selected}`。

`pausedFiles` 每项：`{relativePath, label, failure, failureKind, recoveryHint, recoveryOptions（"retry"/"local-file"/"other-source"）, localFile, hasLocalFile, allowOtherSource}`。恢复入口：`recoverOtherSource(relativePath)`、`recoverLocalFile(relativePath, 本地文件)`；元数据 gated 用 `recoverMetadataSource()` / `retryPreviewMetadata()`；普通失败用 `retryInstall()` 或再次 `install()`。

`installResult` 主要字段：`ok`、`cancelled`、`error`、`failures`、`gated`、`gate`、`paused`、`pausedFiles`、`local`、`switched`、`switchedFiles`、`reused`、`downloaded`、`recovered`、`files`、`bytes`、`downloadedBytes`、`sourceModeKey/Name`、`sourceSummary`、`installed`、`versionId`、`versionDirectory`、`loaderInstalled/loaderKind/loaderFamily/loaderBuild/loaderFullId`、`optiFineInstalled/optiFineStandalone/optiFineBuild/optiFineFullId/optiFineVersionDirectory/optiFineModPlaced/optiFineModPath`、`javaValid/javaVersion/javaMajor/javaExecutable/javaDownloaded/javaReused`、`recoverySummary`、`recoveryActions`、`notes`、`modPlacements`（[{sourcePath,fileName,sha1,size}]）。

`confirmation`（安装前确认；`text` 为可读文本）主要字段：`versionId`、`versionType`、`versionTag`、`versionText`、`sourceModeKey/Name`、`sourceName`、`sourceLocked`、`sourcePolicyText`、`gameRoot`、`javaRoot`、`reuseRoot`、`loaderKind/Family/Build/FullId/Text/Note`、`optiFineEnabled/Build/Display/FileName/CompatibilityKey/CompatibilityLabel/Reason/Installable/PackageReady/PackagePath/PackageCached/PackageText/Guidance/Status`、`expectedDownloadBytes/reusableBytes/totalBytes/unknownItems` 与对应 `*Text`、`summaryText`、`groupSummaries`、`groups`、`javaDeclared/javaMajor/javaComponent/javaReusable/javaSystemVersion/javaText`、`notes`、`text`。

### 状态机与恢复语义

- `loadCatalog()`：`catalogLoading=true`；完成后写 `versionModel`、`latestRelease/Snapshot`、`catalogSourceText`。失败时 `catalogLoaded=false`、`catalogError` 非空，保留旧列表（若有）。`cancelLoad()` 递增 epoch 丢弃在途结果（取数接缝无取消参数，后台请求本身会自然结束，结果被丢弃）。
- 默认 `autoVersion="latestRelease"`：首次加载后自动选中最新正式版并开始预览；手动 `selectVersion()` 清空 `autoVersion`。`setAutoVersion("latestSnapshot")` 切到最新快照；`setAutoVersion("")` 仅关闭自动跟随。
- 换版本：重置加载器（原版）、OptiFine 选择/本地包、逐文件恢复方式与元数据换源授权；同一版本重复选择/刷新只重取预览。
- 预览用一个 epoch 丢弃过期结果；选中版本后并行取加载器族、OptiFine 下载页与版本预览；切换加载器/构建会重取预览（`preview` 的 `loaderFamily/loaderBuild/loaderError` 随结果更新）。
- OptiFine：选择发行版后按当前加载器评估兼容（独立安装 / Forge·NeoForge 组合 / 其他加载器依据不足）；没有本地包且缓存无已核对副本时 `installReady=false`、`installBlockedReason` 为官网指导文案；本地包核对（版本/SHA1/大小、Forge 模组入口）后 `optiFinePackageReady=true`。
- `install()`：先 `updateInstallAvailability()`；不可装时返回 false 并置 `installState="failed"`、`installError=installBlockedReason`（`installFailed` 信号只在真实安装失败时发出）。可装时构建 `InstallRequest`（版本、缓存、fetch、download、downloadOptions、source、allowMetadataSourceSwitch、gameRoot、reuseRoot、javaRoot、systemJava、installJava=true、allowJavaDownload=true、loader、optifine、forgeInstaller/installerRunner、cancel、recoveries）并后台执行 `installVersion`。
- 取消：`cancel()` 置取消令牌并令 `cancelling=true`；结果为 `cancelled` 时进入 `installState="cancelled"`、`installSummaryText="已取消，可续传"`、`installStatusText` 说明已完成文件数与断点续传，`.part/.part.meta` 与已完成内容保留；`retryInstall()` 复用上次请求（新取消令牌）重新安装。
- 失败：`installState="failed"`，`installError` 为原因（含 gated/paused/实际来源补充），`installRecoveryActions` 为可执行动作，`pausedFiles` 列出暂停文件。`retryInstall()` 重试同一清单；`recoverOtherSource(rel)` / `recoverLocalFile(rel, path)` 设置逐文件恢复后自动重试；`recoverMetadataSource()` 授权元数据换源后重试上次安装（或重取预览）。
- 成功：`installState="succeeded"`，`installResult.installed=true`，`installSummaryText` 为完成摘要（含文件数、大小、来源、加载器/OptiFine/Java 片段），`versionModel` 中对应版本 `installed=true`；清空逐文件恢复选择。
- 安装期间仍可浏览/切换预览（安装按开始时的请求完成）；`installReady` 在安装中为 false。

### 进度（无 QML 轮询）

- 控制器用后台进度泵线程约每 100 ms 读取 `InstallProgressState` 快照（`DownloadProgress`：completed/下载/复用/字节/在途字节/当前文件/取消状态 + 阶段文本），变化时经 `QMetaObject::invokeMethod(..., Qt::QueuedConnection)` 回控制器线程更新属性并发出 `progressChanged()`。
- 在途字节来自下载引擎的流式回调（`DownloadProgress::inFlightBytes`）；`progressValue` 把 `completedBytes + inFlightBytes` 计入总量，大文件下载期间持续推进；`progressText` 含「在途 X」与当前文件。
- 结束时：成功 `progressPhase="安装完成"`、`progressValue=1.0`、`progressBytesInFlight=0`；取消 `progressPhase="已取消"`；失败 `progressPhase="安装未完成"`。
- 说明：`installVersion()` 当前只暴露 `shared_ptr<InstallProgressState>` 共享快照、没有进度回调参数，因此控制器用上述采样泵实现约 100 ms 节流；QML 侧不轮询、也没有 `QTimer`。若后续 `installVersion` 增加进度回调，可替换 `startProgressPump/stopProgressPump` 而不改 QML API。

### QML 使用示例（DownloadPage 骨架）

```qml
// 自动安装
ComboBox { model: ["最新正式版", "最新快照"]; onActivated: downloads.setAutoVersion(index === 0 ? "latestRelease" : "latestSnapshot") }
ComboBox {
    model: downloads.loaderFamilies
    textRole: "name"
    onActivated: downloads.selectLoaderFamily(downloads.loaderFamilies[index].key)
}
Button {
    text: "安装"
    enabled: downloads.installReady
    onClicked: confirmDialog.open()          // 确认弹窗展示 downloads.confirmationText
}
// 手动安装详情
Text { text: downloads.selectedVersion.tag + " · " + downloads.selectedVersion.releaseDate }
Text { text: downloads.previewReady ? ("Java " + downloads.preview.javaMajor) : "" }
ComboBox { model: downloads.loaderFamilies[index].entries; textRole: "label"; onActivated: downloads.selectLoaderBuild(model[index].build) }
// 安装清单
Repeater {
    model: downloads.installGroups
    delegate: Column {
        Text { text: modelData.title + "：" + modelData.summaryText }
        Repeater { model: modelData.items; delegate: Text { text: modelData.name + " — " + modelData.summaryText } }
    }
}
// 进度（无轮询；进度信号约 100 ms 节流）
ProgressBar { value: downloads.progressValue }
Text { text: downloads.progressText }
Button { text: downloads.cancelling ? "正在取消…" : "取消"; enabled: downloads.installing && !downloads.cancelling; onClicked: downloads.cancel() }
// 结果与恢复
Text { visible: downloads.installState === "succeeded"; text: downloads.installSummaryText }
Column {
    visible: downloads.installState === "failed" || downloads.installState === "cancelled"
    Text { text: downloads.installStatusText }
    Button { text: "重试安装"; onClicked: downloads.retryInstall() }
    Button { visible: downloads.installGated; text: "仅为元数据换源重试"; onClicked: downloads.recoverMetadataSource() }
}
// 锁定来源缺项：pausedFiles -> 本地补件 / 仅该文件换源
```

```cpp
// main.cpp（04）：默认选中最新正式版；注入真实取数与安装位置。
CatalogSetup catalog;
catalog.fetch = httpFetch();
catalog.cache = CatalogCache::defaults();
catalog.reuseRoot = existingGameRoot;
catalog.source = sourcePolicy;
InstallSetup install;
install.fetch = catalog.fetch;
install.download = httpDownloadFetch();
install.source = sourcePolicy;
install.gameRoot = defaultGameRoot();
install.javaRoot = defaultJavaRoot();
install.systemJava = systemJavaPath;
auto *downloads = new DownloadController(catalog, install, &app);
downloads->setDownloadOptions(downloadOptionsFromSettings());  // 档位/限速
engine.rootContext()->setContextProperty("downloads", downloads);
// 页面显示时：downloads->loadCatalog();
```

## 4. 验证命令与结果（2026-12-25，build-domain/ 独立构建）

```sh
# 版本分类与列表模型（13 passed）
mkdir -p build-domain/versionmodel && qmake6 -o build-domain/versionmodel/Makefile tests/versionmodel.pro \
  && make -s -C build-domain/versionmodel -j2 && ./build-domain/versionmodel/tst_versionmodel -silent
# 下载控制器 + 分组 + 真实 installVersion 流程（20 passed）
mkdir -p build-domain/downloadcontroller && qmake6 -o build-domain/downloadcontroller/Makefile tests/downloadcontroller.pro \
  && make -s -C build-domain/downloadcontroller -j2 && ./build-domain/downloadcontroller/tst_downloadcontroller -silent
# 应用编译检查（launcher.pro 加入新文件后，build-domain/app）
qmake6 -o build-domain/app/Makefile launcher.pro CONFIG+=release && make -s -C build-domain/app -j2
```

`tst_downloadcontroller` 覆盖：分组映射（必需/附加/已可复用/未知大小/OptiFine 合成/本地与缓存包）、清单加载/失败/空清单/cancelLoad、自动选中最新正式版、选中版本与 epoch 丢弃过期预览、加载器族与构建（Fabric 3 个构建、Forge 推荐 47.4.32/上限 200、无匹配提示、选族/选构建/非法构建/加载器错误/切回原版）、OptiFine 列表与兼容（独立安装、本地包核对、缺失指导、Fabric 依据不足拦截）、确认数据与分组、预览可复用、安装成功（7 文件/5 下载/2 复用、二次安装全复用）、进度含在途字节与约 100 ms 节流、失败与重试恢复、取消保留 `.part/.part.meta` 与再次安装、已有断点续传（fetch 收到 `resume.offset=6`）、锁定源缺项暂停 + 仅该文件换源 / 本地补件恢复、gated 预览 + 仅元数据换源恢复并安装成功。

## 5. 已知限制与待联调（交付时状态）

1. **小文件取消后续传**：取消后 `.part/.part.meta` 正确保留（已测），但 `download.cpp:908-911` 把「`.part.meta` 含 completed 区间且 totalSize==item.size」一律当成「分块中断」并把 `offset` 置 0；单连接保存的断点也带 completed 区间，因此 **小于分块阈值（4 MB）的文件取消后再次安装会从头下载而不是续传**（`tst_downloadcontroller` 中通过「已有 .part 无 sidecar」用例验证了真正的 offset>0 续传路径）。修复建议（download-engine）：`hasChunkRanges` 增加 `item.size >= options.chunkThresholdBytes` 条件，或单连接 `saveTransferState` 不写 `completed` 区间 / 由连续 completed 区间推出 offset。控制器侧无需改动。
2. **进度来源**：`installVersion` 无进度回调，仅共享快照；当前约 100 ms 节流由控制器后台采样泵实现（不是 QTimer，QML 不轮询）。若 02 后续给 `installVersion` 增加回调，可直接替换泵实现，QML API 不变。
3. **取消加载/预览**：`cancelLoad()` 靠 epoch 丢弃结果（`loadCatalog` 接缝无取消参数）；`selectVersion` 切换版本靠 epoch 丢弃过期预览；未中止在途 HTTP 请求（元数据极小，影响有限）。
4. **OptiFine 自动来源**：未登记自动获取来源，安装包只能选本地文件或复用任务缓存（与现有 CatalogDialog 语义一致）。
5. **Oracle 类**：`optifine` 作为加载器族与 `optiFineBuild` 并存；选择 `optifine` 族 = 独立安装（加载器置空）；组合安装（Forge/NeoForge + OptiFine）请先 `selectLoaderFamily("forge")`（或 neoforge）再 `selectOptiFine(build)`，此时 `loaderFamily` 保持加载器族。
