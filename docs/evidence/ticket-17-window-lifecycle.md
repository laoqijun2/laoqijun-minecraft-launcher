# 工单 17：真实窗口可见性与进程存续验收

2026-12-22 在 Linux AMD64（CachyOS，Qt 6.12.1）上，用实际 `local-launcher` 进程核对三种窗口偏好下的真实窗口映射、启动器进程与游戏进程。合成进程覆盖全部正常/崩溃/启动前失败路径；真实 Minecraft 1.20.1 覆盖三种偏好的正常关闭与崩溃路径。

## 验收环境与隔离

- 本会话无法创建嵌套合成器：sandbox 隐藏 `/dev/dri`，`kwin_wayland --virtual` 报 `Found no render device!` 后退出；系统未安装 Xvfb。
- 从 Arch 官方包解包 `xorg-server-xvfb 26.1.0-4` 到 `build/xvfb/`（工作区产物，不安装系统包、不改系统目录）。Xvfb 以 Mesa/llvmpipe 提供 GLX：`Xvfb :99 -screen 0 1280x1000x24 -nolisten tcp`。
- 启动器与游戏都在独立显示 `:99` 上运行，`HOME`、`XDG_*` 指向工作区隔离目录；不触碰用户 `:0` 桌面上的其他窗口。真实场景串行执行，只清理本场景自己创建的进程与窗口。
- 真实游戏来自 `build/real-test/`（工单 05/06 安装的 1.20.1 与 Java 17.0.21.1，作为只读基线），游戏实例目录写在隔离的 `XDG_DATA_HOME` 下。
- 驱动方式：AT-SPI 读取真实 Qt 控件并触发「开始检查 / 启动游戏」等动作，用 `EditableText` 写入路径；没有向用户窗口注入指针或键盘。窗口动作仍由 `src/main.cpp` 注入的真实处理器执行（hide/show/raise/activate/quit）。
- 观察方式：python-xlib 按 `_NET_WM_PID` 与 `_NET_WM_NAME` 关联进程与窗口，读取 `XGetWindowAttributes().map_state`；截图只用 `import -window <id>` 抓目标窗口，不做全屏截取。Xvfb 没有窗口管理器，因此没有 `_NET_CLIENT_LIST`，窗口从根窗口子树枚举。

## 合成进程：九条路径

假 Java（现代 `arguments` 版本）按阶段输出日志：`Setting user:` → `Backend library:` → `Reloading ResourceManager:` → 图集 `Created: …textures/atlas/blocks.png-atlas`，随后正常退出、`kill -9` 自崩溃，或在早期行之后立即 `exit 1`。

| 场景 | 偏好 | 窗口映射 | 进程与结果 |
| --- | --- | --- | --- |
| keep-normal | 保持原样 | 启动器全程 `IsViewable` | 游戏 pid 正常退出；徽标「游戏运行中」→「游戏已退出」 |
| keep-crash | 保持原样 | 启动器全程 `IsViewable` | 取得运行信号后 `kill -9`；按「游戏已退出」报告 |
| hide-normal | 隐藏后恢复 | 运行后启动器 `IsUnmapped`；游戏结束后恢复 `IsViewable` | 游戏 pid 存活；恢复窗口见截图 |
| hide-crash | 隐藏后恢复 | 同上 | 崩溃后同样恢复窗口 |
| quit-normal | 完全退出 | 启动器窗口销毁 | 启动器退出码 0；游戏进程在启动器退出 0.5 s 后仍存活 |
| quit-crash | 完全退出 | 启动器窗口销毁 | 启动器退出码 0；游戏随后自行崩溃 |
| init-fail-keep / hide / quit | 三种偏好 | 启动器始终 `IsViewable` | Java 已创建、打印 `Setting user:`/`Backend library:` 后初始化失败 → 徽标「启动失败」、进程存活、无 Hide/Quit 意图 |

启动前失败时三种偏好都保留可操作窗口（含恢复建议）：

![启动失败窗口](ticket-17-startup-failure-window.png)

隐藏模式在游戏正常结束和崩溃后恢复窗口：

![隐藏后恢复（正常结束）](ticket-17-launcher-restored-after-hide.png)

![隐藏后恢复（崩溃）](ticket-17-launcher-restored-after-crash.png)

## 真实 Minecraft 1.20.1：六条路径

真实游戏窗口 `Minecraft 1.20.1`（854×480）在主菜单绘制完成后截图；正常结束用 `WM_DELETE_WINDOW` 关闭游戏窗口，崩溃路径对游戏 pid 发送 `SIGKILL`。

| 场景 | 游戏进程/窗口 | 启动器 | 结果 |
| --- | --- | --- | --- |
| keep-normal | pid 40，窗口 0x600008 `IsViewable` | 启动器窗口全程 `IsViewable` | 关窗后「游戏已退出」；启动器保持可用 |
| keep-crash | pid 166，窗口 0x600008 | 启动器保持 `IsViewable` | `SIGKILL` 后按「游戏已退出」报告 |
| hide-normal | pid 274，窗口 0x600008 | 运行后 `IsUnmapped`，关窗后恢复 `IsViewable` | 隐藏期间游戏主菜单可见 |
| hide-crash | pid 397，窗口 0x600008 | 运行后 `IsUnmapped`，崩溃后恢复 `IsViewable` | 恢复窗口见截图 |
| quit-normal | pid 518，窗口 0x600008 | 启动器退出码 0，窗口销毁 | 启动器退出后游戏窗口与进程仍存活 |
| quit-crash | pid 634，窗口 0x600008 | 启动器退出码 0，窗口销毁 | 启动器退出后游戏仍存活，随后自行崩溃 |

隐藏启动器后游戏主菜单可见（启动器窗口此时 `IsUnmapped`）：

![隐藏启动器后的游戏主菜单](ticket-17-game-main-menu-while-launcher-hidden.png)

完全退出模式：启动器进程已退出，游戏主菜单仍可交互：

![启动器退出后的游戏主菜单](ticket-17-game-main-menu-after-launcher-quit.png)

## 运行信号修复：早期日志不再算启动成功

验收中发现并修复：`src/launch.cpp` 原先把 `Setting user:`、`Backend library: LWJGL`、`LWJGL Version` 任一命中当作运行信号。这些行在 1.20.1 中出现在窗口/资源初始化之前；若随后初始化失败，会先报「游戏运行中」再报「游戏已退出」，隐藏模式会隐藏窗口、完全退出模式会退出启动器，违反「启动成功前失败保留窗口」。

- 现代版本（版本描述含 `arguments`）改为只认资源重载完成后创建的方块图集行 `textures/atlas/blocks.png-atlas`；此后进程退出才按游戏结束报告。
- 旧格式版本（`minecraftArguments`）暂时保持原有标记，由工单 14 用 1.12.2/1.6.4 等实机日志重新定义；本次未改旧版语义。
- TDD 用例：早期行后失败必须判 `Failed` 且不出现 `Running`/`Exited`；图集行才判 `Running`；旧格式回归用例。`tst_home` 覆盖「Java 已创建、早期行之后初始化失败」时三种偏好都不 Hide/Quit。

## 本次未验证 / 边界

- Xvfb 没有窗口管理器：窗口的映射/取消映射、进程存续已验证；任务栏、焦点与「置前」的窗口管理器语义未在该显示器验证。真实 `:0` 上另跑过一次 keep-normal（游戏窗口 0x2400008 `IsViewable`、正常关窗、启动器保持可用），隐藏/恢复的焦点行为仍未单独验收。
- 运行信号在渲染初始化（图集创建）后触发，早于主菜单可交互约数秒；「实际进入可交互界面」由上述主菜单截图单独确认。
- 只验证了 1.20.1；旧版/快照、模组加载器、Wayland 原生窗口、Windows/macOS 未在本工单验证。
- 离线身份、无音频设备等非致命日志与工单 02/05 的已知情况一致。
