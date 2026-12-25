# 03: 版本分类模型与下载控制器

**What to build:** 纯 C++ 的版本分类/分区模型，以及把版本浏览、预览、加载器/OptiFine 选择、安装清单分组、安装/取消/恢复从 `CatalogDialog` 提取到无控件依赖的 `DownloadController`（供 04 的 QML 下载页绑定），并补齐测试。

**Status:** ready-for-agent

**Blocked by:** 02 的取消与进度接缝（可先按接口约定并行）。

## 验收条件

- [ ] `src/versiontypes.h/.cpp` 与 `VersionClassifier`：分区顺序 正式版/快照版/远古版本/愚人节版本/其他；愚人节静态名单（`15w14a`、`1.RV-Pre1`、`3D Shareware v1.34`、`20w14infinite`、`22w13oneblockatatime`、`23w13a_or_b`、`24w14potato`、`25w14craftmine`、`26w14a`，注释来源与更新方法）命中者从正式/快照/远古剥离；快照细分为 预发布（`-preN`/`-pre-N`）/候选（`-rcN`/`-rc-N`）/普通快照；远古行内标 Alpha/Beta；未知类型归「其他」。纯函数可测。
- [ ] `VersionListModel`（`QAbstractListModel`）：行含分区头（分区名、数量、展开状态）与版本行（版本号、类型标签、发布日期、最新正式版/最新快照标记、已安装标记可选）；默认仅正式版展开；`toggleSection`；`setSearch` 跨全部分区匹配版本号（不区分大小写）并自动展开命中分区、空结果可区分；保持清单顺序（新→旧）；含专门测试 `tests/tst_versionmodel.cpp`。
- [ ] `DownloadController`（QObject）：`loadCatalog`/`refresh`/`cancelLoad`；版本清单/预览加载状态（loading/error/ready）；选中版本后异步取版本描述并产出预览（Java 要求、类型、日期）；加载器族与构建列表（原版/Forge/NeoForge/Fabric/Quilt/OptiFine/LiteLoader/Legacy Fabric，沿用 200/25 上限、推荐/测试版标记与提示）；OptiFine 选择（沿用现有本地包/版本选择语义）；缺项与来源可用性沿用现有恢复语义。
- [ ] 安装清单分组模型：把现有 `PreviewCategory`（客户端、依赖库、资源索引、资源对象、日志配置 + 加载器/依赖库/描述 + Java 运行时 + OptiFine 安装包）映射为玩家可读分组：必需项·游戏本体（客户端、依赖库）、必需项·游戏资源（资源索引、资源对象）、必需项·运行环境（Java 运行时、日志配置）、附加组件（可选：加载器及依赖库、OptiFine）、已可复用（各类别可复用数量/字节）；保留每类条目数、大小、未知数、可复用数，汇总预计下载/可复用字节；JSON/属性对 QML 友好，QML 不重复计算。纯函数可测。
- [ ] 安装流程：`install` 异步执行，支持 取消（取消保留断点、结果为已取消）、失败（原因 + 恢复入口：缺项恢复/重试/换源，沿用现有 `DownloadItemRecovery` 语义）、完成（结果与来源统计）；进度信号含阶段、文件计数、总/已完成字节、在途字节、当前文件、当前来源；QML 不轮询（去掉现有 250 ms 轮询模型）。
- [ ] 安装前确认数据：版本与类型、下载源与来源策略、安装位置、加载器、OptiFine、预计下载/可复用、内容分组摘要、Java——由控制器产出，QML 只展示。
- [ ] 安装/取消/恢复/分组/分类的测试：新增 `tests/tst_downloadcontroller.cpp`（或并入现有套件）覆盖分区与搜索、加载器列表、分组转换、安装成功/失败/取消、取消后续传、进度含在途字节；原 `tst_catalog`、`tst_install` 保持通过。
- [ ] 更新 `launcher.pro` 与 `scripts/check.sh`；不引入控件依赖；`tools/cli.pro` 仍能编译。

## 说明

现有 `CatalogDialog`（`src/catalogdialog.cpp` 1574 行）是本工单的提取来源与行为对照；可保留到 04 完成后删除。加载器/预览/安装核心在 `src/catalog.cpp`、`src/loader.cpp`、`src/install.cpp`、`src/optifineinstall.cpp`、`src/java.cpp`、`src/download.cpp`。分组名称与说明见 spec「C. 版本分类与下载页」。
