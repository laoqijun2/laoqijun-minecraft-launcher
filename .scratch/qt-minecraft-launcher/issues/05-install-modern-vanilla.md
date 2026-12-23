# 05: 从官方源安装现代原版

**What to build:** 已有兼容 Java 的玩家从官方清单选择现代原版，预览一次、确认一次即可完成下载、校验和安装，然后从首页进入游戏。

**Blocked by:** 02, 04

**Status:** ready-for-agent

**规格关联** 用户故事 3、4、6、23、24、26、39 · A01、A02

- [x] 按所选版本和本机条件准备客户端、资源索引、资源、依赖库及原生库。安装清单标明 Java 和可复用项，预计下载量扣除已验证内容。
- [x] 确认后显示实际来源与进度，完成后得到独立可启动的实例。取消预览时没有新实例生效。
- [x] 按现代版本声明处理条件启动参数。游戏从新实例进入可交互界面，已有实例及存档不受影响。
- [x] 从统一入口覆盖现代正式版、快照及特殊标识样例。模拟损坏文件，验证安装不会被标成成功，重试后可以启动。

## Comments

### 实现（2026-12-21）

- 下载引擎 `src/download.h/.cpp`：按文件下载、SHA1 与大小校验、`.part` 断点续传（服务端支持 Range 时续传，忽略 Range 时从头重下）、并发上限（默认 4）、逐文件重试、控制线程周期进度回调。校验失败的内容不会发布成目标文件。`src/downloadfetch.cpp` 是真实 Qt Network 实现；测试注入 `DownloadFetch`，不联网。
- 安装模块 `src/install.h/.cpp`：读取版本描述与资源索引，列出版本描述、客户端、按平台/架构规则筛选的依赖库与原生库、资源索引、资源对象、日志配置；确认前给出分类数量、大小、可复用项与预计下载量。版本描述与资源索引先写入 `versions/<id>/<id>.json` 与 `assets/indexes/<id>.json`，其余文件交给下载引擎按 SHA1 校验。目标目录中已校验的文件复用；现有游戏目录中的文件可只读链接/复制复用。失败时整次安装不会标成成功，已校验文件保留供重试。
- 安装到启动器管理的目录（`QStandardPaths::AppDataLocation/game`），不写原游戏目录；界面入口为首页「安装」与版本浏览器中的「安装此版本」，确认清单显示来源、位置、预计下载量与可复用内容，窗口与首页提示行显示进度和实际来源。安装完成后首页把游戏目录指向新版本，按现有检查流程确认并准备独立实例。
- 来源：默认官方源，`LAUNCHER_SOURCE=bmclapi`（或 CLI `--source`）切换到 BMCLAPI（资源 `/assets/<两位>/<hash>`、依赖库 `/maven/<path>`、其余路径同官方）。自动换源、锁定来源属工单 08/09，本工单未实现。

### 测试

`tests/tst_download.cpp`（16 项）覆盖下载/校验/复用/续传/并发/重试/进度/选源/非法路径；`tests/tst_install.cpp`（15 项）覆盖安装清单、可复用与预计下载量、落盘、第二次安装零下载、损坏文件只重下、失败不标成功、Java 复用/下载/不可用；`tst_home` 新增首页安装入口的完整界面流程（确认、进度与来源、安装目录、自动接续检查与实例）。`./scripts/check.sh` 全绿：12 套件 178 项（合并集成分支后）。

### 真实下载与启动证据（本机 Linux AMD64）

- 代码：`tools/launcher-cli`（与界面共用同一套模块），命令见 README「命令行工具」。
- 真实安装 1.20.1（官方源，2026-12-21）：3632 个文件、701.9 MB；其中客户端 1 项 22.0 MB、依赖库 51 项 55.3 MB、资源索引 1 项 403.6 KB、资源对象 3577 项 624.2 MB、日志配置 1 项 888 B、版本描述 1 项 34.2 KB。首次下载 3630 个文件 / 701.5 MB，用时 783.8 s；版本描述与资源索引先落盘，故计为复用 2。
- 复用：第二次安装 3632 个文件全部复用、下载 0 B、用时 11.0 s；第二次准备同一 Java 运行时 0 下载、0.3 s。
- 校验：`launcher-cli --verify` 用现有检查流程核对客户端、依赖库、资源索引/对象与日志配置的 SHA1，输出「校验通过」，安装目录 3632 个文件 / 701.9 MB。
- 真实启动：用下载的 Java 17（java-runtime-gamma 17.0.21.1，134 个原始文件 / 95.8 MB）以离线身份 Steve 启动 1.20.1，`LIBGL_ALWAYS_SOFTWARE=1`、`ALSOFT_DRIVERS=null`、`DISPLAY=:0`、`--width 854 --height 480`。启动 6.9 s 后出现运行信号；游戏窗口 `WM_NAME="Minecraft 1.20.1"`、`WM_STATE=Normal`、`_NET_WM_STATE_FOCUSED`；日志出现 `Setting user: Steve`、`Backend library: LWJGL version 3.3.1 build 7`、`OpenAL initialized on device No Output`、`Sound engine started`、`Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas`、`Reloading ResourceManager: vanilla`；进程存活 60 s 以上后由工具停止（退出码 143，运行约 68 s）。点击辅助功能引导的 Continue 后进入主菜单（Singleplayer / Multiplayer / Minecraft Realms / Options / Quit Game，左下 `Minecraft 1.20.1`），截图保存于 `build/real-test/main-menu.png` 与 `onboarding.png`（build/ 已 gitignore，未提交）。
- 非致命问题（环境限制）：离线身份下 `Failed to verify authentication` / Realms 授权失败属预期；`Narrator: Not Available` 因缺少 flite 原生库；软件渲染 llvmpipe 无 GPU 加速。没有出现 GLFW、OpenGL 或致命异常。
- 内存（运行期间）：启动器约 11–15 MB，游戏约 1.17–1.36 GB（Java 17 + G1 默认堆，包含资源加载峰值）。
- 未做实机验证的部分：快照与带空格/特殊标识的版本只通过官方清单与预览夹具覆盖，实机安装与启动仅 1.20.1；损坏文件模拟由自动化测试覆盖，未在真实下载中人为破坏文件。工单 05 验收框据此勾选。

### 未完成项

逐文件自动换源（08）、锁定来源的缺项暂停/本地文件/临时换源（09）、断点恢复的完整交互（10）、微软登录（16）、模组加载器安装（20+）。

