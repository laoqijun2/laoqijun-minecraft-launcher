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

## 实施记录（2026-12-26）

（决策正文保持不变；以下记录实际落地、验证与偏差。最终测量口径见 `docs/evidence/qml-rewrite-validation.md` §5；代码与测试收口提交 `2083cbc`，分支 `integration/qml-rewrite`。）

- **落地**：单一 `Kirigami.ApplicationWindow` + 6 项常驻导航（首页/下载/实例/模组/账号/设置）；导入为首页/实例页内 `Loader` 懒加载对话框；诊断并入首页；首次运行引导保持独立全屏向导；账号、设置、模组、实例、下载等均经无控件依赖的控制器接入 QML。
- **删除与测试迁移**：`home.*`、`catalogdialog.*`、`moddialog.*`、`homecontroller.*`、`ImportDialog` 控件部分、`ui.pro`/`tst_home` 等已删除；`launcher.pro` 去 `widgets`、入口改为 `QGuiApplication`，`ldd` 无 `libQt6Widgets`；测试迁至控制器/QML 套件，最终 45 套件 747 passed / 0 failed / 2 skipped；细节见 `docs/evidence/widgets-removal.md` 与 `widgets-removal-test-migration.md`。
- **关闭与退出**：确认弹窗（空闲/在途任务/游戏运行中）、取消注册表、≤1.5 s 有界等待、游戏 `detach()`、`--quit-after`；真实会话空闲退出 requestClose→返回约 67 ms、无残留；登录等待中退出与 `--quit-after 0` 见 `docs/evidence/quit-validation.md`。原「经典 Home 窗口纳入同一关闭流程」的过渡方案随 07 删除经典窗口而不再需要。
- **下载**：连接复用、按慢换源、动态分块与并发档位、元数据并行与下载重叠、in-flight 进度、取消保断点；1.12.2 全新安装（含 Java 8）187.5 s → 75.1 s 中位（约 2.5×，6 次 0 失败），见 `docs/evidence/download-engine-benchmark.md`；HMCL 同机对比缺失。
- **主题与渲染**：`Kirigami.Theme` + KDE 主题同步（Breeze 配色/图标/字体与明暗）；`src/main.cpp` 在未显式设置 `QT_QUICK_CONTROLS_STYLE` 且安装 `org.kde.desktop` 时采用该风格（避免 Qt 6.12 默认 `org.kde.breeze` 在 KDE 下空闲持续重绘，玩家显式环境变量仍优先）；低占用模式写 `render.json` 的 `lowFootprint`（重启生效），开启时走 `QSGRendererInterface::Software`，默认仍为硬件渲染。
- **低占用结果与偏差**：低占用 RSS 108,940 KiB（较基线证据页 223,946 KiB −51.4%，目标线 ≤179,157 KiB 达成）、冷启动首帧 −78.5%、热态首帧 −3.3%、空闲 CPU 0.00%；**未达**：硬件渲染空闲 RSS 230,384 KiB（较同口径基线 208,548 KiB +10.5%）、二进制 4,724,816 B（+15.6%，not stripped）；包体未同方式重打对比。`depends` 新增建议依赖 `qqc2-desktop-style`（缺失时回退 Qt 默认，不阻断）。
- **未做/限制**：本轮未做 Windows/macOS 交叉编译（环境无 llvm-mingw/Qt 目标包；沿用 2026-12-22 非本机仅编译验证约定）；1.20.1 真实 UI 全量安装到完成、HMCL 同机对比、真实微软登录/KWallet 联测未执行；模组/整合包/资源包/光影包下载仅预留入口；愚人节名单 `26w14a` 待人工复核；账号页「登录失败可复制诊断」未提供。

## 0.1.0-10 渲染与窗口生命周期

为减少启动器在游戏运行时的常驻内存，未保存有效渲染偏好时默认采用 Qt Quick 软件渲染。已明确关闭低占用模式的用户继续使用硬件路径。显式设置的 `QT_QUICK_BACKEND` 或 `QSG_RHI_BACKEND` 优先。该默认值取代 2026-12-26 实施记录中的硬件默认值。

保留单窗口与 Kirigami。控制器保存任务状态，安装确认和进度界面按需创建并在关闭后卸载。「隐藏后恢复」只在游戏启动成功后卸载首页或下载页，普通最小化和正在编辑的设置保持原状。软件渲染可能影响高分辨率下的滚动流畅度，用户可关闭低占用模式并重启。
