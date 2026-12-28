# 05: 首页实例与启动、实例管理、本地导入 QML（批 2）

**What to build:** 把 `Home` 的实例/就绪检查/启动/窗口策略/Java 指派/新建删除/诊断（检查详情、脱敏诊断文本与复制）、以及 `ImportDialog` 的本地目录与实验版压缩包导入提取为 `InstancesController`、`ImportController` 并写成 QML：`qml/pages/HomePage.qml`、`qml/pages/InstancesPage.qml`、`qml/dialogs/ImportDialog.qml`。批 2 结束后删除经典 Home 窗口、`ImportDialog` 界面与「打开经典界面」入口。

**Status:** ready-for-agent

**Blocked by:** 01（AppController 与窗口策略/退出）、04（外壳与导航）；03 的 DownloadController 用于新建实例时选择版本（若新建实例需安装版本，复用其安装流程）。

## 验收条件

- [x] `InstancesController`（QObject，无控件依赖）：实例列表模型（名称、游戏版本、加载器、Java、就绪状态/问题数、当前选中）；`refresh`/`select`/`check`（就绪检查，沿用 `Readiness` 与 `checkLocalGame`）；启动/取消（`prepareLaunch`、`GameLauncher`、启动阶段与失败诊断；启动成功信号才触发窗口策略）；窗口意图处理（保持/隐藏后恢复/完全退出，经 AppController 作用于 QML 窗口）；新建/删除实例（删除需确认，沿用回滚语义）；指派/跟随 Java；实例目录打开。保留既有测试接缝（ReadinessCheck、LaunchPrepare、WindowIntentHandler 等可由测试注入）。 （已达成：`src/instancescontroller.*` 实例模型/检查/启动/取消/窗口意图/新建删除/Java 指派/诊断；`tst_instancescontroller` 13 passed）
- [x] `HomePage.qml`：当前实例与实例切换；就绪状态徽标与问题列表（可展开）；「启动游戏/取消启动」；启动阶段与日志（最近阶段、失败原因与恢复建议、可复制诊断）；窗口行为提示（当前策略）；快捷入口（新建实例、导入、添加模组、下载版本）；不出现双窗口与「经典界面」。 （已达成：`qml/pages/HomePage.qml`；诊断并入首页；无经典入口/双窗口；`tst_instancesqml` 4、`tst_qmlpages`/`tst_qmlshell` 覆盖）
- [x] `InstancesPage.qml`：实例列表（名称、版本、加载器、Java、就绪状态）+ 选中详情/操作（启动、指派 Java、打开目录、删除确认）；新建实例流程（选游戏版本与加载器 → 安装 → 建实例；或复用已有版本/实例的既有语义，按现有 `instances` 与 `home.cpp` 行为对齐）；空态引导。 （已达成：`qml/pages/InstancesPage.qml`；新建/删除/Java/导入入口；`tst_instancesqml` 覆盖页面绑定）
- [x] `ImportPage.qml`（或对话框）：本地游戏目录导入（选目录/版本文件夹）与实验版压缩包导入（选 .zip）；展示导入预览（将复制的版本、库、资源、存档等与预计大小）、确认、进度、结果；保留原有语义：不移动原文件、重复导入与失败回滚、只复制选定内容；取消/关闭不留下半成品。 （已达成：`qml/dialogs/ImportDialog.qml` + `ImportController`；本地目录与实验版压缩包；预览/勾选/取消/失败回滚；`tst_importcontroller` 12、`tst_import` 8、`tst_importzip` 15+1 skip 通过）
- [x] 诊断：`InstancesController` 提供 `diagnosticsText`（脱敏，含 `redactSecrets` 与 `diagnostics::recentText`）、`copyDiagnosticsToClipboard()`、失败报告/恢复建议；`HomePage` 展示 issues、失败原因/建议、检查详情与诊断文本，复制内容不含令牌/凭据（沿用现有脱敏测试，迁移到 `tst_instancescontroller`）。 （已达成：`diagnosticsText`/`copyDiagnosticsToClipboard()` 脱敏；`tst_instancescontroller::failedLaunchKeepsWindowWithRedactedDiagnostics`、`tst_mirror_auth` 覆盖；登录失败复制诊断不在本项）
- [x] `ImportController` 提取 `src/import.cpp` 的逻辑部分，`ImportDialog` 控件部分不再使用；`tst_import`、`tst_importzip` 改为驱动 `ImportController`（或同时保留核心函数测试），断言语义不丢。 （已达成：`ImportController` 提取导入逻辑，`ImportDialog` 控件已删除；`tst_import`/`tst_importzip` 驱动控制器）
- [x] 删除经典 Home：`src/home.cpp`、`home.h`、从 `main.cpp` 移除 `Home window`；「打开经典界面」移除；窗口策略、首帧测量改由 QML 窗口与控制器承担；`tst_home` 中实例/启动/窗口策略/Java 指派相关覆盖迁入 `tst_instances`（或 `tst_home` 改名重写）并逐项记录映射，账号/模组/设置/诊断部分留到 06。 （已达成：`home.*`、`HomeController` 已删除；「打开经典界面」移除；窗口策略与首帧由 QML 窗口/控制器承担；`tst_home` 迁移映射见 `docs/evidence/widgets-removal-test-migration.md`）
- [x] `tests/tst_qmlshell` 增加首页/实例/导入的 offscreen 用例；`qmllint` 通过；`scripts/check.sh` 全绿。 （已达成：`tst_qmlshell` 10、`tst_instancesqml` 4、`tst_qmlpages` 7、`tst_importcontroller` 12；`qmllint` 0 errors；45 套件 747 passed / 2 skipped）
- [ ] 真实 KDE 会话：切换实例、就绪检查、启动原版 1.20.1 进入主菜单（或环境允许的版本）、隐藏后恢复、完全退出、导入本地目录，确认无残留进程与双窗口。 （未做：本轮真实会话未从新 QML 首页启动 1.20.1 进入主菜单、未做真实目录导入与隐藏后恢复/完全退出真实复测；启动/窗口策略与导入由 `tst_instancescontroller`/`tst_quit`/`tst_import*` 与既有 2026-12-22 实机证据覆盖）

## 说明

启动/就绪/窗口策略现状见 `src/home.cpp` 与 `src/windowpolicy.*`；实例创建语义见 `src/instances.*` 与工单 11；导入见 `src/import.*` 与工单 12/13。

## Comments

### 实现与验证摘要（2026-12-26，文档收口）

- 实现：`src/instancescontroller.*`（实例列表模型、检查、启动/取消、窗口意图、新建/删除、Java 指派、诊断）、`src/importcontroller.*`（预览/导入/取消/失败回滚）；`qml/pages/HomePage.qml`、`InstancesPage.qml`、`qml/dialogs/ImportDialog.qml`（首页/实例页内 `Loader` 懒加载）；诊断并入首页；无「经典界面」/双窗口。
- 迁移：`src/home.*`、`HomeController` 已随 07 删除；`tst_home` 的实例/启动/窗口策略/Java 指派/诊断覆盖迁到 `tst_instancescontroller`、`tst_instancesqml`、`tst_quit`、`tst_mirror_auth`、`tst_isolation`，逐主题映射见 [widgets-removal-test-migration.md](../../../docs/evidence/widgets-removal-test-migration.md)。
- 测试：`tst_instancescontroller` 13、`tst_instancesqml` 4、`tst_importcontroller` 12、`tst_import` 8、`tst_importzip` 15+1 skip、`tst_isolation` 5、`tst_mirror_auth` 5 全过；45 套件 747 passed / 0 failed / 2 skipped。
- 真实会话：6 页启动与截图（home/instances 等）0 QML 错误；**未做**从新首页启动 1.20.1 进入主菜单、真实目录导入、隐藏后恢复/完全退出的真实会话复测；由测试与既有 2026-12-22 实机证据覆盖，见 validation §5.4/§5.6。
- 遗留：导入对话框的 `BusyIndicator` 空闲动画已修（`running: parent.visible`）；`ImportDialog` 懒加载首帧 393→346 ms；登录失败复制诊断不在本工单范围。
- 提交：`2083cbc`。
