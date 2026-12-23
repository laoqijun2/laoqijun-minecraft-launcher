# 18: 已就绪实例快速启动

**What to build:** 首页恢复上次有效的账号和游戏实例。玩家可以直接启动已就绪的实例，即使后台版本刷新仍在等待，或另一套游戏正在下载、校验和解压。

**Blocked by:** 03, 05

**Status:** ready-for-agent

**规格关联** 用户故事 46、47、54、55 · C03

- [x] 重启后优先展示本地有效选择，允许主动改选。已失效的选择需要玩家处理，避免使用错误身份或实例。
- [x] 刻意延迟版本查询，已就绪实例在查询返回前就能通过必要检查并发起启动。当前实例确实缺少的内容仍有提示。
- [x] 后台处理其他安装任务时，滚动、点击和切换实例仍有反馈。迟到的刷新结果不会覆盖玩家刚作出的选择。
- [x] 从统一入口验证等待、断网及重启场景，在真实窗口记录冷启动、再次打开、点击到游戏可交互三个时段的表现，区分首次下载与本地就绪。

## Comments

2026 年 12 月 22 日在 Linux AMD64、KDE Wayland、Qt 6.12.1（xcb 平台插件、XWayland 窗口）上验证。实现集中在 `Home`：启动时恢复上次实例、首帧后自动做必要检查、后台版本清单刷新、切实例时按实例记录重新检查；异步结果带选择代次，迟到结果直接丢弃。

### 自动化（tst_home，offscreen）

新增 8 项用例，`tst_home` 共 34 项全部通过：

- `restartRestoresTheReadyInstanceWithoutAnotherCheckClick`：重启后恢复实例、游戏目录和实例记录的 Java，自动检查通过后不点「开始检查」即可启动。
- `invalidRestoredInstanceAsksThePlayerToChooseAgain`：实例记录的游戏版本目录已删除时只提示玩家重新选择，不填入失效路径、不启用启动。
- `restoredInstanceReportsItsMissingFiles`：恢复的实例确实缺客户端时逐项提示缺项并禁用启动。
- `lateAutomaticCheckDoesNotOverwriteANewSelection`：自动检查等待期间玩家改选 Java，迟到的检查结果被丢弃，徽标/提示/启动状态保持改选后的样子。
- `choosingAnotherVersionInstanceChecksItWithoutManualPaths`：主动改选另一个游戏版本的实例时，首页填入该实例记录的目录并重新做必要检查。
- `slowVersionRefreshDoesNotDelayReadyInstance`：后台版本查询一直不返回时，已就绪实例仍完成检查并启动；查询返回后只写入清单缓存，不改写实例、目录和提示。
- `failedVersionRefreshLeavesLocalLaunchUsable`：断网导致版本刷新失败时首页不显示取数错误，本地实例照常检查和启动。
- `homepageStaysResponsiveWhileAnotherInstallRuns`：另一套安装的客户端下载被挡在后台线程时，首页按钮、版本列表滚动和实例切换仍有响应；放开后安装照常完成并把首页接续到新版本（保留工单 05 行为）。

检查接缝 `Home::setReadinessCheck` 只用于控制检查结果返回的时机，真实启动器仍用 `checkLocalGame()`；取数接缝沿用既有的 `Home::setCatalogSetup`。`tests/tst_home.cpp` 未链接网络，`tst_home` 仍可在断网环境运行。

### 实机窗口测量

方法：发布构建 `build/app/local-launcher`。应用数据目录与 HOME 指向隔离的 `build/real-evidence/`；窗口用 `QT_QPA_PLATFORM=xcb` 实际显示（XWayland），`--measure-startup` 输出进程入口到首页首帧绘制后下一轮事件处理的耗时后退出，`--measure-restore` 额外在检查结束时输出 ready/版本/Java/耗时并保留窗口。游戏文件为 read-only 复用 `build/real-test` 的真实 1.20.1 与 Java 17.0.21.1，渲染为 Mesa llvmpipe（软件渲染），游戏窗口 854×480。点击用 XTest 点击真实「启动游戏」按钮，时点取自 X 窗口出现与 `--measure-restore` 日志；标题界面截图和点击「Continue」后的画面变化作为可交互证据。

原始样本保存在 `build/worktrees/ticket-18/build/real-evidence/`（`/build/` 已忽略，保留与否由集成侧决定）。两个批次是不同时间与负载的记录，分别统计、不合并：

- 冷启动（HOME 与 XDG_DATA_HOME 为空，无本地选择，只到首页）：
  - `paint-cold.txt` 8 次，中位数 116.26 ms，范围 100.07–185.06 ms（未记录当时负载）。
  - `paint-cold-2.txt` 5 次，中位数 120.65 ms，范围 112.42–177.39 ms（load average 12.55–17.22）。
- 再次打开（恢复上次实例）：
  - `paint-reopen.txt` 8 次，中位数 143.33 ms，范围 123.96–202.33 ms（未记录当时负载）。
  - `paint-reopen-2.txt` 5 次，中位数 130.20 ms，范围 119.38–132.87 ms（load average 12.55–17.22）。
- 恢复到可启动（首帧后的必要本地检查完成，含资源文件校验）：`restore-ready.txt` 3 次，1140.94–1152.07 ms，中位数 1142.34 ms；同批首帧 115.36–126.54 ms。另有一次高负载（load average > 20）记录 5882.60 ms，作为单列异常值保留、不并入。
- 点击启动到游戏可交互：3 次真实点击，点击到游戏窗口出现 23 767 / 24 197 / 24 322 ms；其中 2 次继续记录到标题界面彩色画面出现 25 330 / 25 531 ms（另一次未测标题时点）。标题界面在 `minecraft-window-*.png`，点击「Continue」后画面变为 Mojang 加载画面（`minecraft-menu-*.png`），证明游戏画面可交互；未进入世界。这些数字包含软件渲染与当时 load average 约 12–25 的开销，未与硬件渲染比较。首次记录（03:13）有一次点击坐标算错、未命中按钮，样本作废并已修正测量脚本，不计入统计。
- 真实窗口关窗：后台版本刷新在途时关闭窗口，进程 43 ms 退出（`measure_close.py`，03:37:55 在 `build/spec-desktop.lock` 下独占桌面）。

### 关闭时中止在途版本查询（可复现的 offscreen 证据）

`build/real-evidence/quit-abort/` 用本地 QTcpServer「接受连接但永不响应」让真实 `httpFetch()` 一直等待，400 ms 后触发 `QCoreApplication::aboutToQuit`：当前实现在中止后 **4 ms** 返回（另打印 `Operation canceled`），基线实现（同一程序链接 HEAD 的 `catalogfetch.cpp`）要 **29 562 ms** 后因 `httpFetch()` 自身 30 秒守护超时才返回。因此后台版本刷新不会把关闭启动器拖到网络超时。

### 仍待验证 / 范围说明

- 「首次下载」状态只测到首页可用（空数据冷启动 100–185 ms）；本工单没有重复测量「首次下载→游戏可交互」，该路径的真实下载与启动沿用工单 05/06 的验证结果。
- 版本列表滚动只在 offscreen 自动化中验证（真实窗口未测滚动帧率或输入延迟）。
- 可交互以标题界面与一次点击后的画面变化为准，未进入世界；游戏兼容性仍按工单 31–34 的实机矩阵另行验收。
- 恢复检查的耗时随负载与页缓存变化较大（1.14 s 与 5.88 s 两个样本），本工单没有为检查加缓存或跳过校验。
