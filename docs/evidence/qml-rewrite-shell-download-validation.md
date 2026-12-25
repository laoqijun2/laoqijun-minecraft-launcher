# 工单 04 验证证据：应用外壳与 QML 下载页（批 1）

> **历史证据说明（2026-12-26）**：本文为批 1（工单 04）阶段证据；其中 `--measure-restore`/经典窗口等入口已随工单 07 删除，单样本首帧/RSS 等数字为当时中间构建结果。最终口径与对照见 `docs/evidence/qml-rewrite-validation.md` §5。

日期：2026-12-25（真实 KDE Wayland 会话，`XDG_SESSION_TYPE=wayland`，`WAYLAND_DISPLAY=wayland-1`）。
实现代理：shell-download。构建目录：`build-shell/`（独立于共享 `build/`、`build-baseline/` 等）。
机器：6 逻辑核，`make -j2`；测量期间其他代理的构建/测试可能并行运行（未做负载隔离，RSS/首帧为单次或小样本，供 08 受控复测）。

## 1. 改动范围

- `src/main.cpp`：单窗口 QML 外壳入口重写——异步源探测（首帧不联网）、`render.json` 低占用软件渲染开关、`--measure-startup` 改为 QML 首帧口径（`QQuickWindow::frameSwapped`）、QML 加载失败明确报错退出（不再回落 Widgets Home）、`--quit-after`/`--measure-restore` 保留、经典 Home 过渡桥与引导登录/退出清理接线保留；新增仅验证用参数 `--start-page <page>`、`--verify-download <ms>`、`--verify-download-version <id>`、`--verify-install <ms>`（正常启动不读取）。
- `src/appcontroller.h/.cpp`（仅增量）：`Q_INVOKABLE void navigate(const QString &page)` + `navigationRequested(QString)`；`Q_PROPERTY QString sourceStatusText` + `setSourceStatusText(QString)` + `sourceStatusChanged()`。未改关闭/退出/窗口策略逻辑。
- `qml/Main.qml`：1040×720（最小 760×560）`Kirigami.ApplicationWindow`；左侧 196px 导航（6 项，Breeze 图标、`highlightColor` 选中、`alternateBackgroundColor` 悬停、`activeFocusOnTab` + Enter/Space、`TapHandler`）；`Loader` 按需加载当前页（切走即卸载，未访问不创建；引导显示期间不加载主界面页面）；加载中 `BusyIndicator`；加载失败/页面缺失显示「页面尚未就绪」占位（首页含「打开经典界面」「重新运行首次运行引导」，其他页含「返回首页」）；`onClosing → app.requestClose()` + `QuitConfirmDialog` 复用；引导全窗口呈现、`settings.onboardingRequested`（typeof 守卫）触发重开；`app.navigationRequested → navigate`；测试/排障用 `pageSourceOverride`。
- `qml/pages/DownloadPage.qml`（新，HMCL 式）：顶部标题/搜索/清空/下载源胶囊/「查看安装进度|结果」；自动安装卡片（最新正式版/最新快照 + 加载器族 + 安装 + 清单摘要 + 阻止原因）；手动安装两栏（版本分区 `ListView`：可折叠分区头、正式版/快照/预发布/候选/Alpha/Beta/愚人节标签、日期、最新标记、选中高亮、键盘 Enter/Space；搜索跨全分区、命中自动展开、无结果空态与清空；右详情：版本信息、Java 要求、加载器族+构建、OptiFine 发行版/本地包/兼容/指导/官网链接、安装清单分组与汇总、未知项提示、gated/错误/加载态、底部安装/刷新清单）；其他下载四张占位卡片（模组可跳模组页，其余「即将提供」）。
- `qml/dialogs/InstallConfirmDialog.qml`（新）：`objectName: installConfirmDialog`；版本与类型、下载源与策略、安装位置、加载器、OptiFine、Java、预计下载/可复用、内容分组摘要；「取消」「开始安装」（调用 `downloads.install()` 并打开进度）。
- `qml/dialogs/InstallProgressDialog.qml`（新）：`objectName: installProgressDialog`；标题「正在安装 <版本>」；阶段、`ProgressBar`（0..1，含在途字节）、字节/文件计数、当前文件（elide middle）、来源统计；取消；已取消（保留断点 + 关闭/继续安装）；失败（原因 + 恢复操作 + 逐暂停文件「选择本地补件…」/「仅为此文件换源」+ 仅元数据换源 + 关闭/重试安装）；完成（摘要 + 启动游戏/返回）；安装中关闭不取消；进度只由控制器属性/信号驱动，无轮询、无 QML 定时器。
- 引导页迁移：`qml/pages/{JavaPage,AppearancePage,DownloadPage,LoginPage,FinishPage}.qml` → `qml/onboarding/`（内容不变）；`qml/OnboardingWizard.qml` 步骤路径改为 `onboarding/*.qml`；删除旧根 `qml/HomePage.qml`；`qml/qml.qrc` 登记新文件（含其他代理加入的 pages/dialogs）。
- `tests/tst_qmlshell.cpp` + `tests/qmlshell.pro` 重写（套件名 `qmlshell`，offscreen，`QT += widgets` 以验证经典 Home 过渡桥；链接 AppController/WindowPolicy/Onboarding/DownloadController/下载引擎与目录核心）。
- 未改 `src/downloadcontroller.*`、`src/versionlistmodel.*`、`src/installgroups.*`、`src/versiontypes.*`、`src/download*`、`src/install*`、其他代理的控制器/页面；`launcher.pro` 与 `scripts/check.sh` 无需改动（qmlshell 行与下载域源码已由前序工单登记）。

## 2. 构建与测试

```sh
mkdir -p build-shell/app && qmake6 -o build-shell/app/Makefile launcher.pro CONFIG+=release && make -s -C build-shell/app -j2
mkdir -p build-shell/qmlshell && qmake6 -o build-shell/qmlshell/Makefile tests/qmlshell.pro CONFIG+=release && make -s -C build-shell/qmlshell -j2
cd build-shell/qmlshell && QT_QPA_PLATFORM=offscreen ./tst_qmlshell
mkdir -p build-shell/quit && qmake6 -o build-shell/quit/Makefile tests/quit.pro CONFIG+=release && make -s -C build-shell/quit -j2
cd build-shell/quit && QT_QPA_PLATFORM=offscreen ./tst_quit
/usr/lib/qt6/bin/qmllint qml/Main.qml qml/OnboardingWizard.qml qml/QuitConfirmDialog.qml qml/onboarding/*.qml qml/pages/*.qml qml/dialogs/*.qml
```

结果：

- 应用构建：成功（`build-shell/app/laoqijun-minecraft-launcher`，5,277,408 B，release）。仅有既有告警（`InstallSetup::forgeInstaller` 聚合初始化、`QtConcurrent::run` nodiscard）。
- `tst_qmlshell`：**10 passed, 0 failed**（3.4 s）。用例：`shellNavigationAndLazyLoading`（启动页/6 导航/按需加载与切走卸载/真实鼠标点击导航/`app.navigate` 与未知页忽略/返回重建）、`placeholderForMissingPageShowsClassicAndOnboardingActions`（占位、打开经典界面并隐藏 QML 窗口、`hideClassic` 恢复、占位重开引导、非首页占位返回）、`quitDialogFlow`（`onClosing`→确认弹窗→取消/继续、直接 `requestClose/cancelClose`、任务说明与取消/detach/退出、退出中不再拦截）、`onboardingShownAndReopened`（引导显示隐藏导航/完成回首页/`settings.onboardingRequested` 重载重开）、`downloadPageVersionListSearchAndManifest`（分区头与数量、默认仅正式版展开、点击折叠/展开、Alpha/Beta/愚人节/预发布/候选标签、搜索自动展开与空态、清空恢复折叠、选中切换预览错误态、1.20.1 详情、Fabric 后五组清单与汇总/未知项、其他下载占位与模组跳转）、`downloadPageLoaderAndOptiFineSelection`（自动版本与加载器联动、Fabric 族/构建刷新、OptiFine 选择/缺包阻止/本地包核对/清除、latestSnapshot↔latestRelease）、`installConfirmProgressCancelAndResume`（安装→确认框内容→取消回到详情→再确认→进度条/在途文本/当前文件→取消保留 `.part`+`.meta` 且目标未发布→继续安装从 offset>0 续传并成功→结果摘要/启动入口/关闭后从「查看安装结果」重开）、`installFailureRecoveryAndLaunchHome`（校验损坏两轮失败→原因/恢复操作/重试→成功→「启动游戏」`app.navigate("home")` 回首页）。安装类用例走真实 `DownloadController::installVersion`/下载引擎，仅网络取数为假 `CatalogFetch`/`DownloadFetch`；取消场景 `fetch` 收到 offset>0 的续传。
- `tst_quit`（复测 Main.qml 关闭兼容）：**16 passed, 0 failed**（含 `qmlMainWindowCloseShowsQuitConfirmDialog`、`qmlMainWindowCloseSkipsDialogWhenConfirmationDisabled`）。
- `qmllint`（Qt 6.12.1 自带 `/usr/lib/qt6/bin/qmllint`，非 PATH 上的旧 `qmllint 1.0`）：全部 QML **0 errors**、退出码 0。警告：全仓 143 条（其他代理页面 100 条；我的文件 43 条：Main 18、DownloadPage 10、OnboardingWizard 13（迁移文件原有）、onboarding/AppearancePage 2（原有）、QuitConfirmDialog/onboarding 其他/两个安装对话框 0）。新警告均为 QML 上下文属性 `typeof` 守卫的 unqualified access 与 `var` 提升提示，无缺失 import/绑定循环/类型错误。

## 3. 真实 KDE Wayland 会话冒烟

环境：临时 `HOME`/`XDG_*`（复制真实 `~/.config/kdeglobals` 与 `kdedefaults/kdeglobals`；预置 `~/.local/share/Local Launcher/setup.json`：`completed=true`、`appearance=system`、`downloadSourceMode=0`、`proxyMode=0`、`schema=2`），不触碰本机真实配置；应用数据目录 `$T/.local/share/Local Launcher/`（`source.json`、`proxy.json`、`mirror-probe.json`、`render.json`、`game/`）。真实 Wayland 合成器，无 offscreen。

### 3.1 启动不阻塞与真实下载页（在线）

```sh
BIN=build-shell/app/laoqijun-minecraft-launcher
env HOME=$T ... "$BIN" --start-page download --verify-download 9000
```

原始输出（首次运行，自动模式无缓存；默认最新正式版）：

```
source probe: preferred 官方源 at 5280.90 ms
verify-download: catalogLoaded=1 catalogError= versions=936 visible=936 selected=26.4.1 previewReady=1 previewError= gated=0 installReady=1 groups=3 summary=预计下载 584.8 MB · 已可复用 0 B · 1 项大小未知 loader=无（只安装原版） java=复用本机 Java 27.0.1.1
quit: aboutToQuit at 9324.85 ms
```

`mirror-probe.json`：`{"results":[{"elapsedMs":548,"ok":true,"source":"official"},{"elapsedMs":4627,"ok":true,"source":"bmclapi"}],"schema":1,...}`。首帧前无任何网络请求；源探测在首帧后后台线程完成（约 2.0–5.3 s，取决于网络），完成后更新首选来源并重下发 `DownloadController`/经典 Home 配置。

### 3.2 真实清单中选 1.20.1 并预览安装清单

```sh
env ... "$BIN" --start-page download --verify-download-version 1.20.1 --verify-download 12000
```

```
source probe: preferred 官方源 at 2175.93 ms
verify-download: catalogLoaded=1 catalogError= versions=936 visible=936 selected=1.20.1 previewReady=1 previewError= gated=0 installReady=1 groups=3 summary=预计下载 702.1 MB · 已可复用 0 B · 1 项大小未知 loader=无（只安装原版） java=复用本机 Java 27.0.1.1
quit: aboutToQuit at 13080.25 ms
```

说明：真实 1.20.1 预览就绪且可安装（`installReady=1`）；空 `gameRoot` 下无可复用内容，故清单为游戏本体/游戏资源/运行环境三组；`已可复用` 与 `附加组件（可选）` 在空时由控制器不输出（`tst_qmlshell` 用 Fabric + 预置复用目录验证五组渲染）。

### 3.3 真实 1.20.1 安装 → 5 s 后取消（保留断点）

```sh
env ... "$BIN" --start-page download --verify-download-version 1.20.1 --verify-install 5000 --quit-after 80000
```

```
verify-install: started=1 version=1.20.1
source probe: preferred 官方源 at 2012.48 ms
verify-install: progress phase=正在下载并校验游戏文件并准备 Java 运行时（首选来源：官方源） value=0.077 files=48/3632 bytes=18801484 inFlight=37707081 current=assets/objects/af/af96f55a90eaf11b327f1b5f8834a051027dc506 source=官方源 46 个，复用 2 个
verify-install: state=cancelled summary=已取消，可续传 status=已取消，可续传：已完成 48/3632 个文件；再次安装会从断点继续，已校验内容会复用。 error=
verify-install: gameRoot=/tmp/shell-wayland/install/.local/share/Local Launcher/game partExists=1 partBytes=23028853 resultFiles=3632 downloaded=46 reused=2
quit: aboutToQuit at 6688.43 ms
```

`rc=0`，总耗时 6,798 ms（含启动、真实清单、1.20.1 预览、安装 5 s、取消与退出）；无 stderr。断点文件（节选）：`libraries/it/unimi/dsi/fastutil/8.5.9/fastutil-8.5.9.jar.part` 19,342,465 B、`libraries/org/lwjgl/lwjgl/3.3.1/lwjgl-3.3.1.jar.part` 589,824 B + `.meta`、`lwjgl-opengl` 786,432 B + `.meta`、`datafixerupper` `.part.meta` 等；证明取消后 `.part`/`.part.meta` 保留、目标未发布（`partExists=1`）。

说明：真实网络下未跑完整 1.20.1 安装到完成（约 585–702 MB）；完成/续传路径由 `tst_qmlshell`（真实下载引擎 + 假网络）覆盖，真实网络仅验证启动安装与取消保留断点；`download-engine` 的真实安装基准见 `docs/evidence/download-engine-benchmark.md`（若有更新以该文件为准）。

### 3.4 低占用模式（render.json 软件渲染）与 RSS

`render.json`：`{"schema":1,"lowFootprint":true}`（与 `SettingsController` 读写约定一致：应用数据目录 `render.json`、`schema=1`、默认 false）。

- 启动日志：`render: low-footprint software rendering enabled (render.json)`（在创建首个 `QQuickWindow` 前调用 `QQuickWindow::setGraphicsApi(QSGRendererInterface::Software)`）。
- 真实 Wayland，启动后约 7–8 s 单次采样的 `VmRSS`（`ps -o rss=`，KiB）：

| 页面/渲染 | 本次 RSS | 基线（2026-12-25，`qml-rewrite-validation.md`） | 说明 |
| --- | --- | --- | --- |
| 首页空闲 · 硬件渲染（默认） | 243,812 | 223,946 | +8.9%；单样本、并行代理负载，未达「不劣于基线」严格线 |
| 首页空闲 · 软件渲染（低占用） | 109,920 | 94,220（软件基线）/ 223,946（硬件基线） | 低于 179,157（-20% 线）；较软件基线 +16.7%（同量级） |
| 下载页（真实 1.20.1 预览后）· 硬件 | 259,356 | — | 载入真实 936 版本清单与预览，非首页空闲 |
| 下载页（真实 1.20.1 预览后）· 软件 | 121,288 | — | 同上；软件模式显著低于硬件 |

结论：低占用模式达到「较硬件基线 -20%」验收线（约 -55% 相对本次硬件、-51% 相对基线硬件）；硬件默认空闲 RSS 本次高于基线约 9%（单样本 + 机器并行负载 + 新首页 QML 由 05 提供 31 KB），建议 08 在受控空闲环境复测；软件基线 +16.7% 需在 08 对照说明。

### 3.5 首帧（`--measure-startup`，QML 首帧口径）

**口径变化**：旧 `--measure-startup` 跳过 QML、测 Widgets Home 首个 `QEvent::Paint`（基线 144.20 ms）；本实现改为加载 QML 外壳并在首个 `QQuickWindow::frameSwapped`（首个内容帧提交）打印 `first frame: N ms` 后退出，计时从进入 `main()` 前开始（含 Qt 初始化、QML/Kirigami 加载与首帧渲染），不含同步网络探测（探测在首帧后后台线程）。因此与基线对照应使用「正常启动 QML 首帧热态 351.3 ms」，而不是 144 ms；冷启动与旧「正常启动首次空缓存 2.2–3.4 s」对照。`--measure-restore` 保留原经典 Home 恢复测量语义（不加载 QML）。

两次独立测试（当前最终二进制；每次 `timeout 40`，`rc=0`，stderr 为空；`first frame` 与 `aboutToQuit` 间隔约 20 ms）：

- 空 `T_HOME`（未复制 kdeglobals）：1040.02 / 630.69 ms（第一次）；1236.23 / 714.11 ms（第二次，新 T_HOME）。
- 复制 kdeglobals 的同一 `T_HOME`：
  - 第 1 次（首次使用该 T_HOME，含 Qt/字体现缓存建立）：632.13 / 734.57 ms
  - 后续稳态 10 次：345.23、352.55、357.90、387.92、388.06、377.34、374.28、388.80、382.68、384.07 ms
  - 稳态 10 次中位 **380.01 ms**（均值 373.88 ms，范围 345.23–388.80 ms）。

对照：基线正常启动 QML 首帧热态中位 351.3 ms（n=5）→ 本次 +8.2%（中位）；冷启动（空缓存）0.63–1.24 s vs 基线 2.2–3.4 s（同步源探测约 1.8 s 已移出首帧路径）；首次使用新 T_HOME 约 0.63–0.73 s。热态略慢于基线的可能原因：新首页 HomePage（05 提供，31 KB QML）比旧页复杂、真实机器上其他代理并行构建/测试负载、`QQuickWindow` 首帧定义（frameSwapped vs 协议级 attach）差异；未做进一步归因，交 08 同机受控复测。

### 3.6 `--quit-after` 退出与残留

- 真实下载页/安装取消（3.3）：`aboutToQuit` 后正常退出，无残留进程。
- 无 verify、空缓存、`--quit-after 3000`：`requestClose at 3347.32 ms`、`confirmClose at 3350.52 ms`、`aboutToQuit at 3350.65 ms`；后台源探测仍在途 → aboutToQuit 有界等待（150 ms）后 `quit: background work still running at aboutToQuit, forcing exit`，总耗时 3,536 ms，`rc=0`，`pgrep` 无残留。
- 硬件渲染下载页 `--quit-after 12000`：`aboutToQuit at 12820.94 ms`、`confirmClose returned at 12879.51 ms`，`rc=0`，无强制退出日志。
- 软件渲染下载页 `--quit-after 12000`：`aboutToQuit at 11843.92 ms` 后同样有界等待并强制退出，`rc=0`（探测在途时 150 ms 兜底）。

### 3.7 截图（未取得，记录限制）

尝试 `spectacle -b -n -f -o ...`（超时 20 s 未产出文件）、`spectacle -n -f/-a -o ...`、ImageMagick `import -window root ...`（报 `missing an image filename`）与 `ffmpeg -f x11grab`（仅得到 4.8 KB 的 X11 根窗口图像，Wayland 会话无实际内容）均未取得可用窗口截图；沙箱内 `/tmp` 每次调用为独立 tmpfs，外部截图文件也不保留。因此**未做人工视觉检查**；主题/布局仅由真实 Wayland 启动无 QML 报错、offscreen 交互测试（`tst_qmlshell`）与 QML 使用 `Kirigami.Theme`/Breeze 图标名（已核对 go-home、download、view-list-details、plugins、user-identity、configure、arrow-right/down、edit-clear、view-refresh、applications-games、applications-system、dialog-warning/error、folder-download、package-x-generic、folder、video-display 存在于 `/usr/share/icons/breeze*`）间接验证。真实会话视觉残留风险见第 5 节。

## 4. 页面/对话框 objectName 与所需控制器接口（供主代理集成）

- `Main.qml`：`appWindow`、`sidebar`、`nav-{home,download,instances,mods,accounts,settings}`、`pageLoader`、`pagePlaceholder`（`placeholderTitle`/`placeholderText`/`openClassicButton`/`reopenOnboardingButton`/`placeholderBackButton`）、`onboardingLoader`、`onboardingPage`、`quitConfirmDialog`（复用现有）。属性：`currentNav`（默认 `home`）、`navigate(page)`、`startOnboarding()`、`pageSourceOverride`（测试/排障）。
- `pages/DownloadPage.qml`：`page-download`；`searchField`/`clearSearchButton`/`sourceStatusPill`/`sourceStatusLabel`/`showProgressButton`；`autoInstallCard`/`autoVersionCombo`/`autoVersionInfoLabel`/`autoLoaderCombo`/`autoLoaderStatusLabel`/`autoInstallButton`/`autoSummaryLabel`/`autoBlockedLabel`；`versionList`（`versionHeader_<partition>`、`versionRow_<id>`、`versionHeaderLabel_*`、`versionRowLabel_*`、`versionTagLabel_*`、`versionDateLabel_*`、`versionLatestLabel_*`、`versionEmptyState`/`emptyStateLabel`/`emptyClearSearchButton`）；`detailScroll`/`detailEmptyState`/`detailContent`/`detailVersionTitle`/`detailTagBadge`/`detailLatestReleaseBadge`/`detailLatestSnapshotBadge`/`detailMetaLabel`/`detailJavaLabel`/`previewLoadingRow`/`previewGatedCard`/`previewGateErrorLabel`/`recoverMetadataButton`/`retryPreviewButton`/`previewErrorCard`/`previewErrorLabel`/`retryPreviewErrorButton`；`loaderSection`/`loaderStatusLabel`/`loaderFamilyCombo`/`loaderBuildCombo`/`loaderErrorLabel`；`optiFineSection`/`optiFineCombo`/`optiFineSummaryLabel`/`chooseOptiFinePackageButton`/`optiFineStatusLabel`/`optiFineCompatLabel`/`optiFinePackageLabel`/`optiFineGuidanceLabel`/`optiFinePageUrlLabel`/`clearOptiFinePackageButton`；`manifestSection`/`manifestSummaryLabel`/`unknownItemsLabel`/`manifestGroup_<key>`/`manifestGroupTitle_<key>`/`manifestItemName_<key>`/`installBlockedLabel`/`installButton`/`refreshManifestButton`；`otherDownloadsSection`/`otherDownload_<key>`/`otherDownloadName_<key>`/`otherDownloadHint_<key>`；`installConfirmDialog`、`installProgressDialog`。函数：`navigate` 无关；页面内 `activateRow`/`toggleSection`/`chooseVersion`/`clearSearch`/`openInstallConfirm`/`openProgress`（供 QML 内部与测试调用）。
- `InstallConfirmDialog`：`installConfirmDialog`、`installConfirmTitle`、`confirmVersionLabel`、`confirmSourcePolicyLabel`、`confirmOptiFineLabel`、`confirmSummaryLabel`、`confirmGroup_<key>`、`confirmErrorLabel`、`cancelInstallConfirmButton`、`confirmInstallButton`。
- `InstallProgressDialog`：`installProgressDialog`、`installProgressTitle`、`progressPhaseLabel`、`installProgressBar`、`progressTextLabel`、`progressCurrentFileLabel`、`progressSourceSummaryLabel`、`installStatusTextLabel`、`progressCancelledMessage`、`installErrorLabel`、`installRecoveryActionsLabel`、`recoverMetadataInstallButton`、`recoverLocalButton`/`recoverOtherSourceButton`（每个暂停文件）、`installSuccessLabel`/`installSummaryTextLabel`、`cancelInstallButton`/`closeProgressButton`/`retryInstallButton`/`launchGameButton`、`progressErrorLabel`。
- 所需控制器接口：`DownloadController` 现有属性/方法已满足（见 `docs/evidence/download-domain-api.md`）。**未发现缺失**；仅在 `src/appcontroller.h` 增量两个 API（`navigate/navigationRequested`、`sourceStatusText/setSourceStatusText`）。

## 5. main.cpp 集成接线点（供后续接入）

- 上下文属性当前注入：`app`（AppController）、`downloads`（DownloadController）、`launcher`（OnboardingController）、`kdeColorScheme`、`needsOnboarding`。待 05/06 接入：`instances`、`importer`、`accounts`、`settings`、`mods`（`src/main.cpp` 中 `qmlEngine->rootContext()->setContextProperty("downloads", ...)` 之后有注释标出集成点；Main.qml 与各页均用 `typeof` 守卫）。
- 设置页重开引导：Main.qml 已监听 `settings.onboardingRequested`；集成时在 main.cpp `setContextProperty("settings", &settingsController)` 即可生效；经典 Home 的 `HomeController::onboardingRequested` 已由 main 连接到同一显示引导逻辑。
- 下载源变更（06 设置页保存 source.json 后）：`AppController::setSourceStatusText(...)` 更新胶囊；`DownloadController::setCatalogSetup/setInstallSetup` 重新下发策略（本实现的后台探测完成时即如此）；`SettingsController` 集成后可复用 `sourceStatusText` 计算。
- 经典 Home 移除（07）：`main.cpp` 中 `Home window` 及 `setClassicWindow/setDetachHandler/setGameRunningProvider/setCatalogSetup/setInstallSetup/setImportSetup/setModDependencySetup/setAccountSelectionHandler/setMicrosoftAuthSetup/setWindowIntentHandler` 与 `HomeController` 接线、`--measure-restore` 分支可整体删除；Main.qml 首页占位「打开经典界面」按钮与 `AppController::showClassic/hideClassic` 随之清理；QML 加载失败兜底改为 QML 错误页（当前 `qCritical` + 退出码 2）。

## 6. 未完成 / 风险

1. 真实网络下未完成 1.20.1 全量安装（仅启动安装 + 5 s 取消保留断点，3.3）；真实网络续传/完成依赖引擎与 `download-engine` 基准证据；UI 完成/失败恢复路径由 `tst_qmlshell` 真实引擎 + 假网络覆盖。
2. 截图未取得（3.7），真实会话视觉/主题仅间接验证；建议 08/09 在可控桌面会话补截图并人工确认 Breeze 图标、配色、密度与窄窗口（760×560）布局。
3. 首帧热态中位 380.0 ms 略高于基线 351.3 ms（+8.2%），冷启动 0.63–1.24 s（首测 1.04–1.24 s 略高于 1 s，第二组 0.63–0.71 s）；RSS 为单样本且机器并行负载，硬件空闲 243,812 KiB 高于基线 223,946 KiB（+8.9%）；建议 08 同机受控复测并归因（新首页体量、首帧口径、负载）。软件渲染 109,920 KiB 满足 -20% 验收线。
4. `qmllint` 0 errors 但仍有 unqualified access/`var` 提升警告（我的新文件 Main 18、DownloadPage 10；全仓 143，其他代理页面为主）；未加 `pragma ComponentBehavior: Bound` + required 属性来消警告（Repeater 与 `typeof` 上下文守卫的既有写法；如需零警告可在 07 统一处理）。
5. 其他页面（Home/Instances/Accounts/Mods/Settings）由其他代理并行提供：`tst_qmlshell` 对非下载页只要求「真实页面或友好占位」；真实会话只自动导航到下载页，未逐页视觉检查；`HomePage` 当前可加载但无 `instances` 控制器（显示空态），集成后需回归。
6. `--start-page`/`--verify-download`/`--verify-download-version`/`--verify-install` 为仅验证用参数（正常启动不读取，不影响用户路径）；09 收口时可保留（便于复现）或移入单独验证入口，已在 evidence 记录。
7. 未验证 `--measure-restore`（保留原经典 Home 路径，未在本轮改动其语义）；未做 Windows/macOS（沿用非本机仅交叉编译）。

