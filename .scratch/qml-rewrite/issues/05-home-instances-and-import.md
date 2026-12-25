# 05: 首页实例与启动、实例管理、本地导入 QML（批 2）

**What to build:** 把 `Home` 的实例/就绪检查/启动/窗口策略/Java 指派/新建删除/诊断（检查详情、脱敏诊断文本与复制）、以及 `ImportDialog` 的本地目录与实验版压缩包导入提取为 `InstancesController`、`ImportController` 并写成 QML：`qml/pages/HomePage.qml`、`qml/pages/InstancesPage.qml`、`qml/dialogs/ImportDialog.qml`。批 2 结束后删除经典 Home 窗口、`ImportDialog` 界面与「打开经典界面」入口。

**Status:** ready-for-agent

**Blocked by:** 01（AppController 与窗口策略/退出）、04（外壳与导航）；03 的 DownloadController 用于新建实例时选择版本（若新建实例需安装版本，复用其安装流程）。

## 验收条件

- [ ] `InstancesController`（QObject，无控件依赖）：实例列表模型（名称、游戏版本、加载器、Java、就绪状态/问题数、当前选中）；`refresh`/`select`/`check`（就绪检查，沿用 `Readiness` 与 `checkLocalGame`）；启动/取消（`prepareLaunch`、`GameLauncher`、启动阶段与失败诊断；启动成功信号才触发窗口策略）；窗口意图处理（保持/隐藏后恢复/完全退出，经 AppController 作用于 QML 窗口）；新建/删除实例（删除需确认，沿用回滚语义）；指派/跟随 Java；实例目录打开。保留既有测试接缝（ReadinessCheck、LaunchPrepare、WindowIntentHandler 等可由测试注入）。
- [ ] `HomePage.qml`：当前实例与实例切换；就绪状态徽标与问题列表（可展开）；「启动游戏/取消启动」；启动阶段与日志（最近阶段、失败原因与恢复建议、可复制诊断）；窗口行为提示（当前策略）；快捷入口（新建实例、导入、添加模组、下载版本）；不出现双窗口与「经典界面」。
- [ ] `InstancesPage.qml`：实例列表（名称、版本、加载器、Java、就绪状态）+ 选中详情/操作（启动、指派 Java、打开目录、删除确认）；新建实例流程（选游戏版本与加载器 → 安装 → 建实例；或复用已有版本/实例的既有语义，按现有 `instances` 与 `home.cpp` 行为对齐）；空态引导。
- [ ] `ImportPage.qml`（或对话框）：本地游戏目录导入（选目录/版本文件夹）与实验版压缩包导入（选 .zip）；展示导入预览（将复制的版本、库、资源、存档等与预计大小）、确认、进度、结果；保留原有语义：不移动原文件、重复导入与失败回滚、只复制选定内容；取消/关闭不留下半成品。
- [ ] 诊断：`InstancesController` 提供 `diagnosticsText`（脱敏，含 `redactSecrets` 与 `diagnostics::recentText`）、`copyDiagnosticsToClipboard()`、失败报告/恢复建议；`HomePage` 展示 issues、失败原因/建议、检查详情与诊断文本，复制内容不含令牌/凭据（沿用现有脱敏测试，迁移到 `tst_instancescontroller`）。
- [ ] `ImportController` 提取 `src/import.cpp` 的逻辑部分，`ImportDialog` 控件部分不再使用；`tst_import`、`tst_importzip` 改为驱动 `ImportController`（或同时保留核心函数测试），断言语义不丢。
- [ ] 删除经典 Home：`src/home.cpp`、`home.h`、从 `main.cpp` 移除 `Home window`；「打开经典界面」移除；窗口策略、首帧测量改由 QML 窗口与控制器承担；`tst_home` 中实例/启动/窗口策略/Java 指派相关覆盖迁入 `tst_instances`（或 `tst_home` 改名重写）并逐项记录映射，账号/模组/设置/诊断部分留到 06。
- [ ] `tests/tst_qmlshell` 增加首页/实例/导入的 offscreen 用例；`qmllint` 通过；`scripts/check.sh` 全绿。
- [ ] 真实 KDE 会话：切换实例、就绪检查、启动原版 1.20.1 进入主菜单（或环境允许的版本）、隐藏后恢复、完全退出、导入本地目录，确认无残留进程与双窗口。

## 说明

启动/就绪/窗口策略现状见 `src/home.cpp` 与 `src/windowpolicy.*`；实例创建语义见 `src/instances.*` 与工单 11；导入见 `src/import.*` 与工单 12/13。
