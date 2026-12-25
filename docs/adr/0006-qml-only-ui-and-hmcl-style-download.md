# 以 QML/Kirigami 重写全部界面并删除 Widgets 界面层

[ADR-0004](./0004-incremental-kirigami-migration.md) 选择保留 Widgets、增量迁移 Kirigami/QML，暂留 Widgets 对话框。2026-12-25 用户明确要求：用 QML 重写所有 UI、参考 HMCL 的版本分类与下载方式、跟随当前桌面主题（KDE 主题同步）、力求低占用；同时反馈启动器关不掉（窗口消失但进程残留）与下载慢。只读调查确认：QML 外壳与隐藏的 Widgets `Home` 双窗口并存是「关不掉」的直接原因，且窗口策略只作用于 Widgets 窗口；下载页的版本分类/安装清单/加载器选择全部在 `CatalogDialog`（1574 行 Widgets）中，改造为 HMCL 式分区、搜索、自动/手动安装的交互成本高于用 QML 重做；Widgets 界面合计约 6.8k 行，且仍需逐控件手工适配系统调色板。全量重写可得到单窗口、自然跟随 KDE 主题、可删除 QtWidgets 链接，并让页面按需加载与列表虚拟化服务于低占用目标。

## 决定

1. **全部界面改为 QML/Kirigami，单窗口。** 删除 Widgets 界面层（`src/home.*`、`src/catalogdialog.*`、`src/moddialog.*`、`src/homecontroller.*`、`import.cpp` 的对话框部分）、「打开经典界面」入口与加载失败回落 Widgets 的路径；加载失败显示明确错误页。保留现有首次运行引导（QML）并统一到新设计。
2. **保留 qmake、全部 C++ 核心逻辑与 QtTest。** 新增无控件依赖的 QObject 控制器层（`AppController`、`SettingsController`、`AccountsController`、`InstancesController`、`DownloadController`、`ImportController`、`ModsController`、`DiagnosticsController`），负责状态编排、线程/取消、任务注册与 QML 暴露；核心模块（catalog/install/download/java/launch/instances/import/moddeps/readiness/auth/credentials/zip/loader 族）保持可独立测试。QML 只经控制器访问核心；版本/实例等列表使用 C++ `QAbstractListModel`，QML 用 `ListView` 虚拟化。
3. **主题继续 Kirigami + KDE 主题同步。** 配色、Breeze 图标、系统字体与明暗切换沿用现有 `kde_theme` 与 `Kirigami.Theme` 语义色，不写死颜色、不恢复 `QT_QPA_PLATFORMTHEME=generic` 与硬编码 QSS；不新增 KF6 C++ 链接；文件选择改用 `QtQuick.Dialogs`；`launcher.pro` 移除 `widgets`。
4. **关闭与下载语义按 `.scratch/qml-rewrite/spec.md` 执行。** 关闭统一走确认弹窗，确认后取消在途任务（保留下载断点）、`detach()` 游戏进程并退出；下载保留断点续传/校验/源锁定/代理语义，重写连接复用、按慢换源、动态分块、元数据并行与 in-flight 进度；版本分类与下载页按 HMCL 的版本分区、搜索、自动/手动安装与安装清单分组重做。
5. **分三批交付并保留可运行中间态。** 批 1：关闭确认与优雅退出 + 下载引擎重写 + 版本分类模型与 QML 下载页（过渡期保留经典 Home 窗口并纳入同一关闭流程）；批 2：QML 实例与启动、实例管理、本地导入；批 3：账号、模组、设置、诊断、引导 QML，删除 Widgets 界面层与经典入口，迁移测试。平台验证沿用 2026-12-22 用户指示：Linux KDE 实机验证，Windows/macOS 只保证交叉编译通过。
6. **低占用先量基线再验收。** 基线：空闲 RSS、冷启动首帧、空闲 10 s CPU、包体/依赖；目标：RSS 较基线下降 ≥20%、首帧不慢于约 127 ms、空闲 CPU 接近 0、不新增运行时依赖。实测写入 `docs/evidence/qml-rewrite-validation.md`。

## 后果

- **收益**：单一顶层窗口，关闭/退出行为确定；主题跟随 KDE 无需逐控件适配；下载、版本分类与安装清单可做成 HMCL 式分区与搜索并虚拟化；删除 QtWidgets 链接与约 6.8k 行 Widgets 界面代码；页面按需加载、无轮询定时器，利于内存、CPU 与包体。
- **代价**：需把 `tests/tst_home.cpp`（6103 行、约 397 处控件操作）等 Widgets 测试迁移为控制器/模型测试并保留断言语义，`tst_import*`、`tst_isolation`、`tst_mirror_auth`、`tst_qmlshell` 同步改写；批 1 过渡期经典 Home 窗口仍在（纳入统一关闭流程与窗口策略），批 2/3 才删除；`--measure-startup` 等测量入口需改为 QML 首帧/控制器报告时点。
- **推翻**：取代 [ADR-0004](./0004-incremental-kirigami-migration.md) 的「暂留 Widgets、增量迁移」决定；保留其中 KDE 主题同步、保留 qmake 与 C++ 核心的决策。
