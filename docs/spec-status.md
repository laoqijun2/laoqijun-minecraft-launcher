# 规格实施状态

集成分支 `spec/qt-launcher`，基线 `main`。本文只陈述已经验证的事实；没有实机验证的组合一律标为待验证。

最后更新：2026-12-22，**最终集成 tip `1e40c2f`**（交叉编译三支 `cross-win 9f7e1c96` → `cross-mac-arm f72810e8` → `cross-linux-arm f0e493c6` 串行合入；其前为 `b1cd45f` 审查修复收口与 `45ca0f6` 代码/测试集成点；本文件为 `1e40c2f` 之上的文档提交）。按 2026-12-22 用户指示，**非本机架构/系统只做编译验证、不做运行测试**（见“交叉编译验证”）。`JOBS=2 ./scripts/check.sh` 全套 **28 套件 610 通过 + 1 按设计跳过、0 失败**（见“自动化测试”）；审查修复批次（`ec09b593` 经 `842adc9` 合入；`97bba87` 规范 23/28/29 状态为 `ready-for-agent`；`45ca0f6` 记录 31 报告 SHA1 路径口径）已修复 Forge/NeoForge 回滚、重复导入回滚、安装来源统计、OptiFine 判定与 09/28/30/31 口径，并补录 33/28 实测。

## QML 重写、关闭修复与下载提速（2026-12-26）

分支 `integration/qml-rewrite`（自旧 `kde-onboarding` 线继续，后续合入 `main`）。本轮代码与测试收口提交为 **`2083cbc`**（`Remove Widgets UI layer, migrate tests, fix idle CPU/style and lazy import dialog; add measurement script and final screenshots`；其前为 `baac56d` 批 1–3 集成、`494b127` 计划细化、`7b5ee02` 架构/基线、`48ec3cf` 规格/ADR/工单）。本文档与 README、证据、工单、PKGBUILD、ADR 实施记录等收口改动位于 `2083cbc` 之后，按指示未提交；`docs/evidence/screenshots/settings-light-final.png` 为本地未跟踪文件。

| 工单 | 主题 | 状态（2026-12-26） |
| --- | --- | --- |
| 01 | 关闭确认与优雅退出 | **完成**：单窗口（经典 Home 已随 07 删除）；确认弹窗按空闲/在途任务/游戏运行中显示说明；`confirmClose()` 幂等、取消注册表、≤1.5 s 有界等待、游戏 `detach()`、`--quit-after`；`tst_quit` 16 passed。真实退出：空闲 `--quit-after 1000` 的 requestClose 1252.39 → aboutToQuit 1297.35 → 返回 1319.52 ms，无残留；登录等待中退出与 `--quit-after 0` 见 `docs/evidence/quit-validation.md`；本轮真实会话未复测游戏运行中关闭（`tst_quit` 覆盖） |
| 02 | 下载引擎重写与吞吐验证 | **完成（HMCL 对比缺失）**：连接复用、按慢换源、动态分块/并发档位、元数据并行与下载重叠、in-flight 进度、取消保断点；`tst_downloadengine` 18 passed。真实基准 1.12.2 全新安装（含 Java 8）改造前 187.5 s → 改造后 75.1 s 中位（约 2.5×；6 次 0 失败）；未安装 HMCL，无法同机对比；1.20.1 未作基准（原因见 `docs/evidence/download-engine-benchmark.md`）；可选「路径+大小+修改时间」复用判定未实现 |
| 03 | 版本分类模型与下载控制器 | **完成**：`VersionClassifier`/`VersionListModel`/`DownloadController`、安装清单五分组、自动/手动安装与加载器/OptiFine 选择；`tst_versionmodel` 13、`tst_downloadcontroller` 20 passed；愚人节名单 `26w14a` 待人工复核 |
| 04 | 应用外壳与 QML 下载页（批 1） | **完成**：单窗口 `Kirigami.ApplicationWindow` + 6 项导航、`Loader` 按需加载、关闭确认；下载页分区/搜索/预览/安装清单/进度/取消；源探测移出首帧（后台异步写 `mirror-probe.json`）。真实会话验证下载页 936 版本、1.20.1 预览与安装 5 s 取消/断点保留；同 UI 会话内从断点续传到完成未单独取证（续传由 `tst_qmlshell`/`tst_downloadengine`/`tst_install` 与 CLI 基准覆盖） |
| 05 | 首页、实例与本地导入（批 2） | **完成（真实会话启动未复测）**：`InstancesController`、`ImportController`、`HomePage`/`InstancesPage`/`ImportDialog`；诊断并入首页；`tst_instancescontroller` 13、`tst_importcontroller` 12、`tst_instancesqml` 4、`tst_import` 8、`tst_importzip` 15+1 skip 通过。本轮真实会话未从新首页启动 1.20.1 进入主菜单，也未做真实目录导入（启动/窗口策略与导入由测试及既有实机证据覆盖） |
| 06 | 账号、模组、设置、诊断与引导 QML（批 3） | **完成（真实交互未逐项复测）**：`AccountsController`/`ModsController`/`SettingsController`、账号/模组/设置页与 `OnboardingWizard` 更新；低占用模式（`render.json`）与关闭确认开关；`tst_accountscontroller` 21、`tst_modscontroller` 13、`tst_settingscontroller` 16 通过。真实会话验证 6 页可启动与截图；离线账号启动、明暗切换、下载源切换、复制诊断、重开引导的交互由测试覆盖，未逐项在真实会话点击；账号页仍无「登录失败可复制诊断」 |
| 07 | 删除 Widgets 界面层与测试迁移 | **完成（全流程真实冒烟未跑）**：删除 `home.*`/`catalogdialog.*`/`moddialog.*`/`homecontroller.*`、`ImportDialog` 控件部分、`ui.pro`/`tst_home` 等；`QGuiApplication`、`launcher.pro` 去 `widgets`、`ldd` 无 `libQt6Widgets`；测试迁至控制器/QML 套件（`tst_qmlshell` 10、`tst_quit` 16 等）；证据见 `docs/evidence/widgets-removal.md` 与 `widgets-removal-test-migration.md`。07 验收中的首次引导→安装→启动→实例→导入→账号→模组→设置→诊断→退出全流程真实冒烟未在本轮执行 |
| 08 | 主题同步与低占用基线/验收 | **部分达成**：KDE 主题同步（Breeze 配色/图标/字体、明暗）、`org.kde.desktop` 风格、低占用软件渲染开关与遥测表完成；低占用 RSS 108,940 KiB（较基线证据页 223,946 −51.4%，目标线 ≤179,157 达成）、冷启动 −78.5%、热态首帧 −3.3%、空闲 CPU 0.00%；**未达**：硬件渲染 RSS 230,384 KiB（较同口径基线 208,548 +10.5%）、二进制 +15.6%（4,724,816 B）；包体未同方式重打对比。数据见 `docs/evidence/qml-rewrite-validation.md` §5 |
| 09 | 构建、交叉编译与真实会话验证/文档收口 | **部分达成**：45 套件 747 passed / 0 failed / 2 skipped（按 `scripts/check.sh` 同一命令行逐套件构建运行，未单次调用整脚本）；`qmllint` 17 文件 0 errors / 147 warnings；`desktop-file-validate` 通过；真实会话 6 页截图、1.20.1 安装取消/断点、退出无残留；下载 2.5×。**未达/未做**：Windows/macOS 交叉编译（本轮环境无工具链）、1.20.1 真实 UI 全量安装到完成、HMCL 同机对比；文档收口见本节与 README/证据/工单 |

**关键验证事实（2026-12-26）**

- **测试**：45 套件 **747 passed / 0 failed / 2 skipped**（`importzip` 的 `realExperimentalZipRun` 需真实实验包；`compat` 冻结缓存 1 项，均按设计跳过）。复核时重跑 23 个套件（385 passed / 1 skipped），另 22 个读取 `build-clean/<suite>/test.log`（362 passed / 1 skipped）；未在一次 `./scripts/check.sh` 调用内完成。新增/迁移套件：`quit` 16、`downloadengine` 18、`versionmodel` 13、`downloadcontroller` 20、`instancescontroller` 13、`importcontroller` 12、`instancesqml` 4、`accountscontroller` 21、`settingscontroller` 16、`modscontroller` 13、`qmlpages` 7、`qmlshell` 10。
- **真实 KDE Wayland 会话**（最终构建 `build-clean/app`，4,724,816 B，sha256 `06ad8fec…`，孤立 HOME）：6 页截图 `docs/evidence/screenshots/{home,download,settings,accounts,instances,mods}-final.png`（1040×720，暗色 Breeze，高亮 `#3DAEE9`）；下载页真实清单 936 版本、1.20.1 预览；真实安装 1.20.1 → 5 s 取消：`progress value=0.071`、`files=55/3632`、`bytes=19,306,050`、`inFlight=32,798,924`、`state=cancelled`（「已取消，可续传」）、`partExists=1` `partBytes=23,028,853`；`--quit-after 1000` 退出总耗时约 67 ms（requestClose→返回 1319.52 ms），无残留；6 页 0 QML 错误。
- **低占用/首帧**：热态 attach 首帧 358.05 → 346.18 ms（−3.3%）；冷启动 2,619.13 → 562.27 ms（−78.5%）；`--measure-startup` 新口径热态中位 345.23 ms、冷 646.68 ms；硬件空闲 RSS 208,548（同口径重测基线）→ 230,384 KiB（+10.5%，未达）；低占用 108,940 KiB（−47.8% vs 同口径基线 / −51.4% vs 证据页 223,946；目标线 179,157 达成）；空闲 10 s CPU 0.00%。
- **依赖/包体**：`depends` 8 → 9 项（新增 `qqc2-desktop-style`，缺失回退 Qt 默认、不阻断）；`ldd` Qt6 库 12 个（另加 keychain），无 `libQt6Widgets`；二进制 4,088,616 → 4,724,816 B（+15.6%，均 not stripped）；未重打 PKGBUILD 包，包体对比缺失（建议 strip 后同方式对比）。
- **下载**：1.12.2 全新安装（含 Java 8）改造前 187.5 s → 改造后 75.1 s 中位（约 2.5×；6 次 0 失败）；1.20.1 文件数约 2.7 倍，未作基准；无同机 HMCL 对比。
- **未达标/限制**：硬件 RSS +10.5%、二进制 +15.6% 未达；1.20.1 真实 UI 全量安装到完成未跑；HMCL 同机对比缺失；本轮未做 Windows/macOS 交叉编译（沿用 2026-12-22 非本机仅编译验证约定）；真实微软登录 / KWallet 未联测；模组/整合包/资源包/光影包仅预留入口；愚人节 `26w14a` 待人工复核；账号页无登录失败复制诊断；未单次跑完整 `scripts/check.sh`。

**分支收口说明**：`integration/qml-rewrite` 的代码/测试收口提交为 `2083cbc`；`docs/evidence/qml-rewrite-validation.md` §5 为最终测量与验证口径，`docs/evidence/widgets-removal*.md` 为 Widgets 删除与测试迁移记录，`docs/evidence/download-engine-benchmark.md` 为下载基准，`docs/adr/0006-qml-only-ui-and-hmcl-style-download.md` 末尾为本轮实施记录。以下 2026-12-22 的旧状态内容保持原样，仅作为 `spec/qt-launcher` 线的历史记录。

## 已完成

| 工单 | 主题 | 状态 |
| --- | --- | --- |
| 01 | Qt 首页检查本地游戏 | 完成（真实 1.20.1 与多种加载器实例，见下）；其余平台/版本走模拟样例 |
| 02 | 启动一套本地原版 | **完成：真实 1.20.1 + Java 17 实机进入主菜单**（见下） |
| 03 | 多离线账号 | 完成（模拟 + 真实 1.20.1 以离线身份启动）；断网实机与微软登录见 16/35 |
| 04 | 官方版本清单浏览与预览 | 完成（冻结官方清单与描述夹具、真实取数核对；31 的 936 版本/58 资源索引为真实缓存） |
| 05 | 从官方源安装现代原版 | **完成：真实下载并安装 1.20.1，实机进入主菜单** |
| 06 | 自动匹配和下载 Java | **完成：真实下载 Mojang Java 17 并复用** |
| 07 | 实例级 Java 指定 | 完成（模拟假 Java 重放指定/缺失/版本/架构四条路径）；真实游戏启动沿用工单 02/05/06 证据 |
| 08 | 按文件自动换源 | **完成：真实双来源小文件请求验证**（资源对象与日志配置各 1 个，SHA1 均通过） |
| 09 | 锁定来源与临时补件 | 完成（模拟双源：暂停/本地补件/单文件换源；35 白名单回归）；真实来源未全量复测。**语义边界**：`allowMetadataSourceSwitch` 一次授权会同时放开该次安装/预览所需的整组元数据（版本描述、资源索引、Java 运行时清单与加载器元数据）；文件内容仍只对选定文件临时换源 |
| 10 | 断点续传与安装恢复 | **完成：真实来源 Range 续传验证**（官方源与 BMCLAPI 各一个公开文件）+ 中断/安装/解压失败的可控响应回归 |
| 11 | 同版本多实例隔离 | 完成（含真实 Forge+Fabric 双实例隔离，见工单 29） |
| 12 | 导入已有游戏目录 | 完成（模拟）；真实游戏文件导入待验证 |
| 13 | 导入实验版 ZIP | **完成：官方实验版描述包真实导入，独立 Xvfb 上进入标题界面**（见下） |
| 14 | 旧版游戏目录兼容 | **完成：真实 1.12.2 / 1.6.4 / 13w41a 旧布局安装与启动**（与 15/24/25 合并验证） |
| 15 | 远古 Alpha/Beta | **完成：真实 a1.2.6 / b1.7.3 启动并进入 Singleplayer 选择世界**；旧版 home 隔离与 SoundSystem 后置识别保留 |
| 16 | 微软登录与失败恢复 | 完成（**可控官方响应模拟**）：授权码 + PKCE、设备码、取消、脱敏；**真实登录未做**，需项目自己的 Minecraft 应用接入资格（工单 35） |
| 17 | 窗口策略与脱敏诊断 | **完成**：真实 Qt 窗口生命周期三种偏好（保持/隐藏/退出）、运行信号、关窗后启动器可用与诊断脱敏（见工单 30 证据）；Windows/macOS 窗口语义未测 |
| 18 | 已就绪实例快速启动 | **完成：真实 Qt 窗口 → 1.20.1 标题界面可交互**（见下） |
| 19 | ARM64 游戏运行架构 | 完成（**三条 ARM64 路径为模拟**）+ 真实 Linux AMD64 x86_64 校验与启动；**真实 ARM64 未验证**；33 修复 macOS-only 原生库族在其它平台的必需性判定 |
| 20 | Fabric 安装与启动 | **完成：真实安装 Fabric Loader 0.20.1 并进入 1.20.1 主菜单**（Linux AMD64，见下） |
| 21 | Quilt 安装与启动 | **完成：真实安装 Quilt Loader 0.24.0 并进入 1.20.1 主菜单**（Linux AMD64，见下） |
| 22 | Forge 安装与启动 | **完成：真实安装 Forge 47.4.32 并进入 1.20.1 主菜单**；首页/CLI 安装入口与隔离见 29；组合搭配见 28 |
| 23 | NeoForge 安装与启动 | **完成：真实安装 NeoForge 47.1.106 并进入 1.20.1 主菜单**（Linux AMD64；官方 `.sha1` 不可达时按官方 GnuPG 签名核对，镜像回退边界与「不保证字节与官方 Maven 当前内容一致」如实记录） |
| 24 | LiteLoader 历史安装与启动 | **完成：真实安装 LiteLoader 1.12.2-SNAPSHOT（1.12.2）与 1.10.2 稳定版（1.10.2），进入主菜单并点击 Singleplayer**（Linux AMD64）；更早历史构建与 1.13+ 待验证/无构建 |
| 25 | Legacy Fabric 安装与启动 | **完成：真实安装 Legacy Fabric 0.20.1（Fabric Loader 0.20.1 + intermediary 1.12.2）并进入 1.12.2 主菜单/选择世界** |
| 26 | 必需模组前置库 | **完成：预览只读元数据（零 JAR 请求）、确认只取选定候选并复核包身份/内部约束/冲突、坏声明保留旧实例**；真实 1.20.1 Fabric API 补齐后进入含模组主菜单（截图入库）；CLI 与首页共用入口 |
| 27 | OptiFine 独立安装与启动 | **完成：真实 OptiFine 官方安装器与启动（Linux AMD64 1.20.1，本地包接续）**；自动来源未登记（官方下载页分页） |
| 28 | OptiFine 与 Forge 组合 | **完成：真实 Forge 47.2.18 + OptiFine HD U I6 进入主菜单，并点击 Options → Video Settings 显示 `OptiFine HD I6 Ultra`**；精确配套（47.2.18+I6、47.0.35+I5）与已知冲突拦截均以发布方依据（官方日志写明 `not compatible with Forge` 的 1.20.2 I7_pre1、1.20 I5_pre3、1.17.1 G9、1.17 G9_pre26、1.14.4 F2、1.14.3 F1）；安装器 jar 不进 mods、放已补丁库；AA 禁用限制作已知限制。**NeoForge 47.1.56 + I6**：官方更新日志记载兼容，已按兼容组合接入组合安装路径（复用 Forge 兼容模组方式，自动化测试覆盖成功/失败保留），**未实机验证**，不写成已实测 |
| 29 | Forge 与 Fabric 双实例隔离 | **完成：真实两套 1.20.1 实例各自进入主菜单；修改/删除一套不影响另一套；无网络命名空间可启动；首页 Forge 安装入口** |
| 30 | Qt 界面性能实测与选择 | **完成：Widgets 保留（不重写），bench 独立、生产不依赖 Qt Quick**；安装期列表保持可滚动/可预览且不可重叠安装、进度保持；**启动准备已移出界面线程**（launch-preparation），真实 1.20.1 点击→首个可见变化 25.0–213.0 ms（最终 HEAD 48.8/37.0 ms）。按 `startup-raw.jsonl` 同轮配对更正：冷启动 5 轮 Widgets 3 轮更快 / Quick 软件 2 轮更快，再次打开 6 轮 Widgets 5 轮更快；Quick 仅是最小等价原型（缺登录/导入/加载器/OptiFine 等，仅用于首页与窗口行为对比）；基准的“可交互”终点为主菜单画面出现（截图），未在游戏内点击菜单或进入世界 |
| 31 | 全版本检查与兼容记录 | **完成（离线检查与精确台账）**：六平台只读检查器 + 证据台账 + CLI `--compat-check/--compat-record`；最终重跑 **5,616 条**（集成根 32,436,995 B，SHA1 `1dce8751…`；工作树内 32,437,022 B / `02248e1c…`，仅报告内台账绝对路径不同）：待验证 4,737、已知限制 870（全 Linux ARM64）、输入缺失 0、已实测 9（Linux AMD64）；证据台账 19 条（9 原版 + 9 组件 + 1 清单外）精确匹配；组件 54（9 实测）、清单外实验版 2；补录 33 的 1.17.1/1.21.11/26.4.1 与 28 的 Forge 47.2.18+I6；六个验收框按离线检查器/台账/测试覆盖勾选；**不声称 Windows/macOS/ARM64 真机运行**（留给 32–34） |
| 33 | Linux 双架构（Java 16/21/25 与 ARM64 编译验证） | **部分完成**：① **Linux AMD64 已实测**：真实 Java 16/21/25 分别运行 1.17.1/1.21.11/26.4.1，进入主菜单并点击 Singleplayer 打开 Create New World（`33-linux-validation.md`），三条证据已补录工单 31 最终台账；② **Linux ARM64 已完成真实交叉编译**（GCC 16.2.0 + Qt 6.12.1 `linux_gcc_arm64`，AArch64 PIE GUI 2,959,696 B / CLI 2,273,400 B，`cross-compile-linux-arm64.md`），**未运行**；③ `selectLibraries` 跨平台原生库族修复（macOS-only `lwjgl-vulkan` 不再阻塞 Linux/Windows）。按 2026-12-22 用户指示仅编译验证、不做运行测试：**Linux ARM64 运行与双架构实机验收未做，原实机验收框保持未勾** |
| 35 | 微软登录接入与镜像验证 | **受控验证完成**：`tst_mirror_auth` 5 项从首页验证登录成功/资格未确认/失败重试/手动离线、损坏镜像只换对应文件、锁定官方零镜像请求、凭据不进入下载/日志/界面；订阅/客户端注册只输出布尔检查（`LAUNCHER_MS_CLIENT_ID`/`LAUNCHER_MS_TENANT` 均 absent，`owner_authorized_test_account=unverified`）；**真实微软登录仍待项目接入资格与账号授权**，工单第 2 项保持未勾 |

## 交叉编译验证（2026-12-22 用户指示：非本机架构/系统仅编译验证，不做运行测试）

三支均基于 `b1cd45f`，`src/`、`tests/`、`tools/launcher-cli.cpp` 无运行时代码改动（仅 `cross-win` 把 `launcher.pro`/`tools/cli.pro` 的 zlib 作用域改为 `win32-g++|win32-clang-g++: LIBS += -lz`）；产物与日志都在忽略的 `build/` 下，不入库。

| 工单/目标 | 编译验证结果（均未运行） | 证据与脚本 |
| --- | --- | --- |
| 32 Windows x86_64 | **真实交叉编译 + 链接成功**：llvm-mingw 20260602 / Clang 22.1.7 + Qt 6.12.1 `win64_llvm_mingw` + 交叉 zlib 1.3.1；GUI `local-launcher.exe` 3,387,392 B、CLI `launcher-cli.exe` 2,682,368 B，均为 PE32+ x86-64；两次 `--clean` 与新目录构建 SHA-256 一致 | `docs/evidence/cross-compile-windows.md`、`scripts/cross-build-windows.sh`；产物副本在 `build/spec-evidence/cross/windows-x64/` |
| 32 Windows ARM64 | **真实完整编译 + 链接成功**：MSYS2 clangarm64 Qt 6.12.1 + clang 23.1.7 / lld；GUI 3,288,064 B、CLI 2,577,408 B，PE32+ ARM64（`IMAGE_FILE_MACHINE_ARM64`）；67 个 ARM64 COFF 对象、0 编译错误；官方 MSVC Qt 包链接仍需 MSVC 工具链 + Windows SDK + `zlib.lib`（本机无） | `docs/evidence/cross-compile-other-targets.md`；产物副本在 `build/spec-evidence/cross/windows-arm64/` |
| 33 Linux ARM64 | **真实交叉编译 + 链接成功**：GCC 16.2.0 / binutils 2.47 / glibc 2.44 + Qt 6.12.1 `linux_gcc_arm64`；GUI 2,959,696 B、CLI 2,273,400 B，AArch64 PIE（`/lib/ld-linux-aarch64.so.1`）；同分支上 AMD64 全套 28 套 610+1 保持 | `docs/evidence/cross-compile-linux-arm64.md`、`scripts/cross-build-linux-arm64.sh`；产物副本在 `build/spec-evidence/cross/linux-arm64/` |
| 34 macOS x86_64 / arm64 | **未编译（不勾编译完成）**：本机缺 Apple SDK/Xcode（无 `MacOSX*.sdk`、`TargetConditionals.h`、`xcrun`/`xcodebuild`/`codesign`）；Qt 官方 macOS 6.12.1 universal 包 SHA1 已核验但无法用于真实链接；仅 clang Mach-O 对象探测（非项目编译）；阻塞清单与在 Mac 上构建步骤已记录 | `docs/evidence/cross-compile-other-targets.md`（macOS 章节） |

共同边界：源工作树与构建目录已清理，产物副本与关键日志保留在 `build/spec-evidence/cross/`（未新增跟踪二进制）；未在目标系统/架构运行（无 Wine/qemu/转译），未加载目标 Qt 库/平台插件/DLL/系统库，测试套件未交叉编译；编译结果不替代 32–34 的实机验收，31 台账中 Windows/macOS/ARM64 组合状态不变（仍为待验证/已知限制）。工单 32/34 已加入按口径勾选的编译验收项（32：x86_64 与 ARM64 已勾；34：未编译，不勾），原实机运行验收框全部保持未勾。

## 自动化测试（28 套件，610 通过 + 1 跳过）

`./scripts/check.sh` 会构建应用与命令行工具并依次运行全部套件；2026-12-22 审查修复批次在最终集成分支上全套通过、0 失败：

```
readiness 40 · gameruntime 22 · catalog 16 · launch 29 · download 47 · java 22
install 42 · zip 11 · accounts 8 · auth 24 · window 13 · instances 14 · import 13
importzip 17（1 跳过）· layers 8 · quilt 22 · legacyfabric 23 · fabric 23
liteloader 19 · forge 26 · neoforge 16 · optifine 22 · compat 13 · moddeps 25
optifinecombo 10 · home 75 · mirror_auth 5 · isolation 5
```

- `importzip` 的 1 项真实材料用例按设计只在提供官方实验版包与真实 Java/网络时运行（`LAUNCHER_REAL_*`），默认跳过；在提供 `build/real-test/experimental/1_19_deep_dark_experimental_snapshot-1.zip` 时可单独实跑（17 通过 / 0 跳过）。
- `compat` 在本机存在冻结缓存 `build/spec-evidence/full-catalog` 时执行真实 5,616 条扫描（约 3 s，13/13 通过）；无缓存环境自动跳过该可选用例。最终台账 19 条、报告 32,436,995 B / SHA1 `1dce8751c86370264ce2d1bcca2020277a04b9d1`（集成根；工作树内 32,437,022 B / `02248e1c…`，差异仅为 `inputs.evidence.path` 绝对路径）。
- 本批次新增/加强的回归：`tst_forge`（+2：共享库同大小不同内容冲突保留旧实例、库移动失败回滚已发布库与旧版本目录）、`tst_importzip`（+1：重复导入失败/取消保留原实验版实例、已准备内容与存档、无半成品）、`tst_fabric`（+1：加载器失败时 local/paused 统计与摘要一致）、`tst_liteloader`（+1：加载器失败时 switched 统计与摘要一致）、`tst_optifinecombo`（+1：NeoForge 47.1.56+I6 兼容判定与组合安装成功/失败保留；已知冲突补入 1.20 I5_pre3 等）、`tst_install`（加强 local/switched 摘要断言）、`tst_compat`（按新台账/样例更新）；`download`/`fabric` 的本地补件写入前先建立目标目录（在加载器失败回归中暴露）。
- 全套只验证自动化与可控接缝；真实游戏/网络证据另列于下，不把模拟写成实测。

### 稳定性修正（d3d184d，测试夹具数据竞争）

`b621d1f` 首次全套运行时 HomeTests 出现 `double free or corruption (!prev)`（SIGABRT），随后 `lockedPreviewOffersMetadataRecovery` 卡到 300 s 看门狗。定位为**测试夹具数据竞争**而非生产路径：版本浏览器用两个后台任务并发取加载器列表与版本预览，09/10 时代的三个首页夹具把请求记录进无锁共享 `QStringList`（两处 fetch、一处 download）。修正为 QMutex 保护的 `RequestLog` 并把 Forge 首页夹具的 bodies 改为按值捕获；生产路径的 fetch/cache 本来就是按值传递。证据：崩溃日志保留在忽略目录 `build/spec-evidence/merge-work/check-b621d1f-crash-preserved.log`；pre-fix 临时二进制在 8 路 CPU 竞争下跑受影响的 2 个用例第 71 次 rc=139（SIGSEGV）；修正后同一压力 160/160 全绿、常规 home 75/75×3、两次全套 604+1 全绿。ASan 构建的全量 `tst_home` 75/75 无内存错误。临时旧二进制与旧源码已删除，未入仓库。

## 真实下载、实机启动与窗口证据

环境以 Linux AMD64（Xvfb + llvmpipe 软件渲染，必要时只读复用 `build/real-test` 的 1.20.1 与 Java 17）为主；产物只在 `build/`（gitignore），仓库不含 Mojang/Java 二进制。已提交截图位于 `docs/evidence/`。

- **原版 1.20.1 + Java 17**（02/05/06）：Java `java-runtime-gamma` 17.0.21.1（134 文件 / 95.8 MB，第二次 0 下载）；1.20.1 3632 文件 / 701.9 MB，第二次 0 B 复用；真实启动进入主菜单（`evidence/minecraft-1-20-1-main-menu.png`、`-onboarding.png`）。
- **实验版 ZIP（13）**：官方 `1_19_deep_dark_experimental_snapshot-1` 真实导入后在 Xvfb 进入标题界面（`build/real-test/experimental/evidence-title-65.png`，构建时不入库）；导入补齐旧 natives 布局的转换记在工单 13 Comments。
- **旧版与远古版（14/15）**：真实 1.12.2 / 1.6.4 / 13w41a 旧布局；真实 a1.2.6 / b1.7.3 进入主菜单并点击 Singleplayer（截图与日志见工单 15 证据与 31 台账）；SoundSystem 后置旧版标记、前置纯失败回归与旧版 home 隔离由 `tst_launch` 覆盖。
- **加载器真实启动（均在 Linux AMD64）**：Fabric 0.20.1（`evidence/minecraft-1-20-1-fabric-main-menu.png`）；Quilt 0.24.0；Forge 47.4.32（`evidence/forge-1-20-1-main-menu.png`）；NeoForge 47.1.106（`evidence/neoforge-1-20-1-main-menu.png`）；LiteLoader 1.12.2-SNAPSHOT 与 1.10.2（`evidence/minecraft-1-12-2-liteloader-*.png`、`minecraft-1-10-2-liteloader-*.png`）；Legacy Fabric 0.20.1（`evidence/minecraft-1-12-2-legacyfabric-*.png`）。各工单证据文档：`docs/evidence/{20-fabric,21-quilt,22-forge,23-neoforge,24-liteloader,25-legacy-fabric}.md`。
- **模组前置库（26）**：真实 1.20.1 + Fabric API 依赖补齐后进入含模组主菜单（`evidence/minecraft-1-20-1-fabric-api-mods-main-menu.png`）；安装窗口截图 `26-mod-dialog-preview.png`、`26-mod-dialog-installed.png`；证据 `docs/evidence/26-mod-dependencies.md`。
- **OptiFine（27/28）**：独立安装真实 CLI/GUI 与启动；Forge 47.2.18 + I6 主菜单与 Video Settings 显示 `OptiFine HD I6 Ultra`（`evidence/28-forge-optifine-*.png`）；证据 `docs/evidence/27-optifine.md`、`28-optifine-combinations.md`。**NeoForge 47.1.56 + I6** 按官方更新日志记载为兼容并接入组合安装路径（自动化），但未实机验证；已知冲突按官方 changelog 收录 1.20.2 I7_pre1、1.20 I5_pre3、1.17.1 G9、1.17 G9_pre26、1.14.4 F2、1.14.3 F1。
- **双实例隔离（29）**：真实 Forge + Fabric 双实例各自进入主菜单、删除两方向与断网菜单（`evidence/forge-fabric-isolation-*.png`、`29-forge-fabric-isolation.md`）。
- **窗口生命周期与启动准备（17/30）**：真实 `local-launcher` 下保持/隐藏/退出三偏好、运行信号、关窗后游戏继续与启动器可用；启动准备移出界面线程后点击→首个可见变化 25.0–213.0 ms（最终 HEAD 48.8/37.0 ms），详见 `docs/evidence/ticket-30-qt-ui.md`（含「启动准备移出界面线程后的复测」与基准原始数据 `ticket-30-raw/`）。基准同轮配对按 `startup-raw.jsonl` 计算：冷启动 5 轮 Widgets 3 轮更快 / Quick 软件 2 轮更快，再次打开 6 轮 Widgets 5 轮更快；该基准的“可交互”终点是主菜单画面与窗口关闭（未在游戏内点击菜单或进入世界），游戏内点击证据来自 22/28/33。
- **Linux Java 16/21/25（33）**：1.17.1 + Java 16、1.21.11 + Java 21、26.4.1 + Java 25 真实主菜单与点击 Singleplayer 打开 Create New World 截图 `docs/evidence/linux-*.png` 与 `33-linux-validation.md`；三条证据已补录进 31 最终台账；gameruntime 跨平台原生库族修复的回归见 `tst_gameruntime`。Linux ARM64 交叉编译（未运行）见 `docs/evidence/cross-compile-linux-arm64.md`；Windows x86_64/ARM64 交叉编译与 macOS 阻塞见 `cross-compile-windows.md` / `cross-compile-other-targets.md`。
- **六平台兼容台账（31）**：冻结输入 936 版本 × 6 目标 = 5,616 条；审查修复批次最终重跑 32,436,995 B / SHA1 `1dce8751c86370264ce2d1bcca2020277a04b9d1`（集成根；工作树 32,437,022 B / `02248e1ce90d5e3c06a390825a315bfeb1d44464`，仅 `inputs.evidence.path` 不同）；待验证 4,737、已知限制 870、输入缺失 0、已实测 9（Linux AMD64）；组件 54（9 实测）、清单外实验版 2；证据 19 条精确匹配（9 原版 + 9 组件 + 1 清单外）。补录 33 的 1.17.1/1.21.11/26.4.1 与 28 的 Forge 47.2.18+I6；完整记录与复现命令见 `docs/evidence/31-version-compatibility.md` 与 `31-compat-evidence.json`（完整报告与输入缓存在忽略目录 `build/spec-evidence/`）。

## 未完成 / 待验证（如实区分）

**待设备/外部条件**：
- **32（Windows）与 34（macOS）的实机运行**：未做；按 2026-12-22 用户指示非本机平台只做编译验证、不做运行测试。Windows x86_64 与 ARM64 已完成真实交叉编译（**未运行**；工单 32 原四项实机运行验收框保持未勾）；macOS x86_64/arm64 **未编译**（缺 Apple SDK，阻塞与在 Mac 上构建步骤见 `docs/evidence/cross-compile-other-targets.md`，不勾编译完成）；31 台账中 Windows/macOS 组合全部保持待验证，编译结果不替代运行证据。
- **33 的 Linux ARM64 运行 / 双架构实机**：未验证（Linux ARM64 仅完成真实交叉编译，**未运行**）；31 中 Linux ARM64 的 66 条方案可用视为「待验证（需本机 ARM64 Java + 已验证兼容库）」，870 条为已知限制。33 已实跑的 1.17.1/1.21.11/26.4.1 仅覆盖 Linux AMD64 + Java 16/21/25；原实机验收框保持未勾。
- **16/35 的真实微软登录**：仅可控响应模拟；订阅/客户端注册与账号授权不具备，`sh scripts/check-microsoft-registration.sh` 只输出布尔状态（client id/tenant absent、授权测试账号未核验）。工单 35 第 2 项保持未勾。
- **真实 ARM64 启动（19）**：三条 ARM64 路径仍是注入模拟；真实 ARM64 设备待验证。

**已实现但只做了有限实机组合**：
- 加载器多数只实机验证代表版本：Fabric 0.20.1、Quilt 0.24.0、Forge 47.4.32（组合另测 47.2.18 + I6）、NeoForge 47.1.106、LiteLoader 1.12.2-SNAPSHOT + 1.10.2、Legacy Fabric 0.20.1；其它版本/组合在 `tst_compat` 中为待验证。
- OptiFine 其它组合与独立安装的其它版本、更早 LiteLoader 构建、1.13+ LiteLoader 均未实测/无构建。**NeoForge 47.1.56 + OptiFine I6** 仅按官方 changelog 记载 + 自动化组合安装验证，未实机启动；Forge 47.4.32 + I6 与 I5 + 47.2.18 按依据不足拦截，未声称崩溃或可用；1.20 I5_pre3 等已知冲突只验证了依据与写入前拦截，未实跑。
- 12 的真实游戏文件导入、09/10 的真实全量来源复测未做（09/10 有模拟双源 + 10 的真实 Range 探测）。
- 31 剩余 **121 条** `native-coverage-ambiguous` 全在 macOS（AMD64 119 条：`lwjgl-freetype:3.3.3` 的 `natives-macos-patch` 与 `text2speech`；ARM64 2 条 `text2speech`），仍需核对官方启动器行为或实机证据；`1_16_combat-6` 6 个目标保持待验证。
- 30 的基准只在 Linux AMD64 + Xvfb/llvmpipe、高负载下完成，Windows/macOS/ARM64 与硬件 GPU 未测；Quick 候选仅最小等价原型（缺登录/导入/加载器/OptiFine/实例级 Java），不是完整功能等价；基准只到主菜单画面（仅截图）与窗口关闭，未在本次点击游戏内菜单或进入世界，真实游戏内交互证据来自 22/28/33；早期版本的启动仍沿用 15 的同步启动路径（异步准备覆盖现代流程）。

## 已知结构债

- `src/home.cpp` 已超过 1000 行，布局/检查/实例/账号/安装/导入/窗口意图/快速启动/异步准备混杂。
- 构建清单在多个 `.pro` 中重复；JSON 存储样板在 accounts/instances/windowpolicy/catalog 各写一份。
- natives 每实例各解压一份（19 起按 `<版本>-<架构>` 分目录），未跨实例共享。
- 每次重装对全部文件重算 SHA1（701.9 MB 约 11 s）。
- Windows/macOS 的 zlib 链接与运行时符号链接未在真机编译验证。
- BMCLAPI 实测资源对象约 9 次请求后 429 限流，日志配置 `client-1.12.xml` 404；08 已按文件换源，09 已实现锁定与临时补件（模拟双源验证），10 已让镜像在签名跳转后仍可用普通 Range 续传。
- 版本浏览器/模组窗口的测试夹具需注意：取数/下载回调在后台线程并发执行，测试内共享记录必须加锁（见 d3d184d 的 `RequestLog`）。
