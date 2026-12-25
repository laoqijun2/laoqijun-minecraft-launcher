# 03: 版本分类模型与下载控制器

**What to build:** 纯 C++ 的版本分类/分区模型，以及把版本浏览、预览、加载器/OptiFine 选择、安装清单分组、安装/取消/恢复从 `CatalogDialog` 提取到无控件依赖的 `DownloadController`（供 04 的 QML 下载页绑定），并补齐测试。

**Status:** ready-for-agent

**Blocked by:** 02 的取消与进度接缝（可先按接口约定并行）。

## 验收条件

- [x] `src/versiontypes.h/.cpp` 与 `VersionClassifier`：分区顺序 正式版/快照版/远古版本/愚人节版本/其他；愚人节静态名单（`15w14a`、`1.RV-Pre1`、`3D Shareware v1.34`、`20w14infinite`、`22w13oneblockatatime`、`23w13a_or_b`、`24w14potato`、`25w14craftmine`、`26w14a`，注释来源与更新方法）命中者从正式/快照/远古剥离；快照细分为 预发布（`-preN`/`-pre-N`）/候选（`-rcN`/`-rc-N`）/普通快照；远古行内标 Alpha/Beta；未知类型归「其他」。纯函数可测。 （已达成：`src/versiontypes.h/.cpp` 分区顺序、愚人节静态名单、快照细分预发布/候选、远古行内 Alpha/Beta、未知归其他；`26w14a` 待人工复核）
- [x] `VersionListModel`（`QAbstractListModel`）：行含分区头（分区名、数量、展开状态）与版本行（版本号、类型标签、发布日期、最新正式版/最新快照标记、已安装标记可选）；默认仅正式版展开；`toggleSection`；`setSearch` 跨全部分区匹配版本号（不区分大小写）并自动展开命中分区、空结果可区分；保持清单顺序（新→旧）；含专门测试 `tests/tst_versionmodel.cpp`。 （已达成：`src/versionlistmodel.*`，默认仅正式版展开、`toggleSection`、跨区搜索自动展开、保持清单顺序；`tst_versionmodel` 13 passed）
- [x] `DownloadController`（QObject）：`loadCatalog`/`refresh`/`cancelLoad`；版本清单/预览加载状态（loading/error/ready）；选中版本后异步取版本描述并产出预览（Java 要求、类型、日期）；加载器族与构建列表（原版/Forge/NeoForge/Fabric/Quilt/OptiFine/LiteLoader/Legacy Fabric，沿用 200/25 上限、推荐/测试版标记与提示）；OptiFine 选择（沿用现有本地包/版本选择语义）；缺项与来源可用性沿用现有恢复语义。 （已达成：`src/downloadcontroller.*` 覆盖 loadCatalog/refresh/cancelLoad、预览、加载器族与 OptiFine、缺项/来源语义；`tst_downloadcontroller` 20 passed）
- [x] 安装清单分组模型：把现有 `PreviewCategory`（客户端、依赖库、资源索引、资源对象、日志配置 + 加载器/依赖库/描述 + Java 运行时 + OptiFine 安装包）映射为玩家可读分组：必需项·游戏本体（客户端、依赖库）、必需项·游戏资源（资源索引、资源对象）、必需项·运行环境（Java 运行时、日志配置）、附加组件（可选：加载器及依赖库、OptiFine）、已可复用（各类别可复用数量/字节）；保留每类条目数、大小、未知数、可复用数，汇总预计下载/可复用字节；JSON/属性对 QML 友好，QML 不重复计算。纯函数可测。 （已达成：五分组映射与条目数/大小/可复用/未知、汇总预计下载/可复用；`tst_downloadcontroller` 覆盖）
- [x] 安装流程：`install` 异步执行，支持 取消（取消保留断点、结果为已取消）、失败（原因 + 恢复入口：缺项恢复/重试/换源，沿用现有 `DownloadItemRecovery` 语义）、完成（结果与来源统计）；进度信号含阶段、文件计数、总/已完成字节、在途字节、当前文件、当前来源；QML 不轮询（去掉现有 250 ms 轮询模型）。 （已达成：异步 install、取消保断点返回已取消、失败原因与恢复入口、完成与来源统计、进度含在途字节；QML 无 250 ms 轮询）
- [x] 安装前确认数据：版本与类型、下载源与来源策略、安装位置、加载器、OptiFine、预计下载/可复用、内容分组摘要、Java——由控制器产出，QML 只展示。 （已达成：安装前确认数据由控制器产出，QML 只展示）
- [x] 安装/取消/恢复/分组/分类的测试：新增 `tests/tst_downloadcontroller.cpp`（或并入现有套件）覆盖分区与搜索、加载器列表、分组转换、安装成功/失败/取消、取消后续传、进度含在途字节；原 `tst_catalog`、`tst_install` 保持通过。 （已达成：`tst_versionmodel` 13、`tst_downloadcontroller` 20；`tst_catalog` 16、`tst_install` 46 保持通过）
- [x] 更新 `launcher.pro` 与 `scripts/check.sh`；不引入控件依赖；`tools/cli.pro` 仍能编译。 （已达成：`launcher.pro` 与 `scripts/check.sh` 已更新；无控件依赖；`tools/cli.pro` 构建通过）

## 说明

现有 `CatalogDialog`（`src/catalogdialog.cpp` 1574 行）是本工单的提取来源与行为对照；可保留到 04 完成后删除。加载器/预览/安装核心在 `src/catalog.cpp`、`src/loader.cpp`、`src/install.cpp`、`src/optifineinstall.cpp`、`src/java.cpp`、`src/download.cpp`。分组名称与说明见 spec「C. 版本分类与下载页」。

## Comments

### 实现与验证摘要（2026-12-26，文档收口）

- 实现：`src/versiontypes.h/.cpp`（分区顺序、愚人节静态名单、快照细分、Alpha/Beta 行内标记）、`src/versionlistmodel.*`（分区头/版本行、默认仅正式版展开、跨区搜索自动展开、保持清单顺序）、`src/downloadcontroller.*`（loadCatalog/refresh/cancelLoad、预览、加载器族与 OptiFine、安装清单五分组、安装/取消/失败/完成、进度含在途字节）；`qml/pages/DownloadPage.qml` 只展示控制器数据。
- 测试：`tst_versionmodel` **13 passed**、`tst_downloadcontroller` **20 passed**、`tst_catalog` 16、`tst_install` 46 均 0 failed（最终 45 套件 747 passed / 2 skipped）。
- 真实会话：下载页真实官方清单 **936 个版本**、分区/搜索/1.20.1 预览与安装清单渲染；安装 5 s 取消保留断点（[qml-rewrite-validation.md](../../../docs/evidence/qml-rewrite-validation.md) §5.4）。
- 遗留：愚人节名单 `26w14a` 为新纳入项，待人工复核（名单与来源方法见 `src/versiontypes.cpp` 注释）；真实清单仅核对 936 版本与分区展示，未逐项人工核对每个愚人节/远古版本分类。
- 提交：`2083cbc`。
