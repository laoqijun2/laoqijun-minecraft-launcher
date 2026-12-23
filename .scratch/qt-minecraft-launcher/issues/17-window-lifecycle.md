# 17: 窗口策略与脱敏诊断

**What to build:** 玩家可以保持启动器原样、启动成功后隐藏并在游戏结束时恢复，或成功后完全退出。初始化失败时始终能看到原因和安全可复制的诊断信息。

**Blocked by:** 02

**Status:** ready-for-agent

**规格关联** 用户故事 48、49、50、51、52 · C04、C05

- [x] 默认窗口保持原样。仅有 Java 进程创建信号时，三种设置都保留窗口，直到取得对应游戏已开始运行的可信信号。
- [x] 隐藏模式在游戏正常结束或崩溃后恢复窗口。完全退出模式不留启动器进程，游戏可独立继续运行。
- [x] 启动成功前退出时，三种设置都保留可操作的窗口，显示原因、恢复建议及日志。用虚构访问令牌、刷新令牌和登录凭据验证显示、记录与复制均已脱敏。
- [x] 从统一入口控制进程事件顺序验证每条路径，再在实际 Qt 应用上检查窗口可见性和两个进程的存续情况。

## Comments

### 接缝设计

窗口决策与 Qt 窗口动作分开：`src/windowpolicy.h` 的 `WindowPolicy` 是普通 C++ 类（不依赖 QObject），由启动阶段事件驱动，只发出 `WindowIntent`。`Home` 持有它，并把启动器的阶段事件转成策略事件；应用在执行窗口动作前必须通过 `Home::setWindowIntentHandler()` 注入处理入口。真实启动器在 `src/main.cpp` 注入执行端（隐藏 / 显示并置前 / 退出），测试注入同一个入口记录意图序列，因此测试进程不会真的隐藏窗口或退出应用。

偏好由 `WindowSettings` 保存到 `QStandardPaths::AppDataLocation` 下的 `window.json`；文件缺失、内容损坏或偏好标识未知时回到「保持原样」。界面测试把 HOME 与 `XDG_DATA_HOME` 指向临时目录。

### 意图与动作对应

| 启动阶段事件 | 保持原样（默认） | 隐藏后恢复 | 完全退出 |
| --- | --- | --- | --- |
| 创建 Java 进程（Preparing/Starting，仅有进程创建信号） | `Keep` | `Keep` | `Keep` |
| 取得游戏已开始运行的可信信号（Running） | `Keep` | `Hide` | `Quit`（Home 先交出游戏进程再交应用退出） |
| 游戏正常结束或崩溃（Exited，对应上一条运行信号） | `Keep` | `Restore` | `Keep`（启动器保持退出状态） |
| 启动成功前失败，含提前退出（Failed） | `Keep` | `Keep` | `Keep` |

`main.cpp` 的动作：`Keep` 不做事；`Hide` 隐藏启动器窗口；`Restore` 显示并置前；`Quit` 结束启动器（游戏进程此前已由 `GameLauncher::detach()` 交由系统）。窗口已隐藏时收到失败信号会 `Restore`，保证窗口可操作。

### 脱敏规则

`redactSecrets()`（`src/launch.h`）把访问令牌、刷新令牌和登录凭据替换为 `[已隐藏]`，覆盖键值形式（`accessToken=…`、`"refresh_token": "…"`、`client_secret=…`、`passwd=…`、`credential=…`）、命令行形式（`--accessToken …`）以及认证头（`Authorization: …`、`Bearer …`）。规则幂等，普通日志行（玩家名、路径、异常栈）保持原样。

三处输出使用同一规则：界面（失败原因、详情窗口、复制诊断）、磁盘日志、启动失败的日志片段。日志按整行缓冲后再脱敏写盘，避免令牌被输出块的边界切断而漏掉。

### 顺带修复

取得运行信号后崩溃时，`QProcess` 会先发 `errorOccurred(Crashed)` 再发 `finished(CrashExit)`，原来会先报一次「启动失败」再报「游戏已退出」，导致隐藏模式不恢复窗口并显示错误状态。现在崩溃只按游戏结束报告一次（`tst_launch` 的 `crashAfterTheRunSignalIsReportedAsAnExit`），隐藏模式在崩溃后同样恢复窗口。

### 测试

合并集成分支（含工单 11）后 `./scripts/check.sh` 全绿，共 102 项：readiness 30、catalog 11、launch 10、accounts 8、window 13（本工单新增套件）、instances 11、home 19（本工单新增 5 项窗口相关用例）。新增 `tests/window.pro`（`tst_window`，13 项）覆盖三种偏好的意图序列、重复信号、偏好文件回读与损坏回落；`tst_launch` 增加脱敏（函数、界面片段、磁盘日志）、交出游戏进程后它仍在运行、运行后崩溃只报一次结束；`tst_home` 增加偏好重启恢复、隐藏模式在正常结束与崩溃后恢复、完全退出模式的退出时点、启动成功前失败时保留窗口并显示脱敏诊断（三种偏好各跑一次，检查窗口文本、详情窗口、剪贴板与应用数据目录中的日志文件都不含虚构令牌）。

### 真窗口与进程实测（2026-12-22）

用实际 `local-launcher` 进程在隔离显示上核对三种偏好的真实窗口映射、启动器进程与游戏进程；自动化通过 AT-SPI 操作真实控件，窗口动作仍由 `src/main.cpp` 注入的真实处理器执行。完整证据与截图见 `docs/evidence/ticket-17-window-lifecycle.md`。

- **合成进程 9 条路径**：keep/hide/quit × 正常/崩溃，加三种偏好的启动前失败，全部通过。隐藏模式运行后启动器窗口 `IsUnmapped`，游戏结束后恢复 `IsViewable`；完全退出模式启动器退出码 0、窗口销毁，假游戏进程在启动器退出后仍存活；启动前失败三种偏好都保留可操作窗口、进程存活且无 Hide/Quit 意图。
- **真实 Minecraft 1.20.1 6 条路径**：keep-normal、keep-crash、hide-normal、hide-crash、quit-normal、quit-crash 全部通过，真实游戏窗口（854×480，`WM_NAME="Minecraft 1.20.1"`）在隐藏/退出期间保持可见；正常结束用 `WM_DELETE_WINDOW` 关窗，崩溃用 `SIGKILL`。主菜单截图与窗口/PID 证据在 `docs/evidence/`。
- **环境**：Linux AMD64、Qt 6.12.1。沙箱隐藏 `/dev/dri` 无法起嵌套合成器，改为从 Arch 官方包解包 `xorg-server-xvfb 26.1.0-4` 到 `build/xvfb/`，在独立 `:99` 上用 Mesa/llvmpipe 运行；不触碰用户桌面与其他窗口。
- **运行信号修复**：`Setting user:`、`Backend library:`、`LWJGL Version` 出现在窗口/资源初始化之前，单独命中会在随后初始化失败时误报「运行中→已退出」，并让 hide/quit 提前动作。现代 `arguments` 版本改为只认图集创建行 `textures/atlas/blocks.png-atlas`；旧 `minecraftArguments` 版本暂保持原标记，等工单 14 用实机日志定义。新增 TDD 用例：早期行后失败必须判 Failed 且无 Running/Exited，图集行才判 Running，旧格式回归。合并集成分支 `aa96847` 后自动套件 15 组 293 项通过（readiness 32、gameruntime 21、catalog 11、launch 19、download 29、java 20、install 25、zip 11、accounts 8、auth 24、window 13、instances 14、import 13、layers 6、home 47）；六条真实路径在合并后的树上复跑全部通过。

仍未验证：Xvfb 无窗口管理器，任务栏、焦点与「置前」语义未在该显示器验收（真实 `:0` 上另跑过一次 keep-normal，窗口可见、正常关窗、启动器保持可用）；Wayland 原生窗口、Windows/macOS、1.20.1 之外的版本未验证；旧格式运行信号由工单 14 负责。
