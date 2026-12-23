# 33: Linux 双架构实测

**What to build:** Linux AMD64 和 ARM64 玩家能使用原生 Qt 启动器准备并启动游戏。重点核验 ARM64 缺少官方运行时或原生库时的实际恢复路径。

**Blocked by:** 31

**Status:** ready-for-agent

**规格关联** 用户故事 1、2、29、30、31、58、59 · A07 · ADR 0002

**验证口径（2026-12-22 用户指示）：** 非本机架构/系统只做编译验证，不做运行测试。**Linux AMD64 已实测**（Java 16/21/25 分别运行 1.17.1/1.21.11/26.4.1，进入主菜单并点击 Singleplayer 打开 Create New World，见 Comments 与 [33-linux-validation.md](../../../docs/evidence/33-linux-validation.md)）；**Linux ARM64 已完成真实交叉编译**（未运行，见下）。以下四项实机/运行验收框保持未勾（Linux ARM64 运行、兼容库/转译实机与组件实机均未做），不用编译结果代替运行结果。

**编译验收（按 2026-12-22 用户指示已勾选；仅编译、未运行）**

- [x] Linux ARM64：真实交叉编译并链接成功（GCC 16.2.0 / binutils 2.47 / glibc 2.44 + Qt 6.12.1 `linux_gcc_arm64`；GUI 2,959,696 B / CLI 2,273,400 B，AArch64 PIE 解释器 `/lib/ld-linux-aarch64.so.1`；见 [Linux ARM64 交叉编译记录](../../../docs/evidence/cross-compile-linux-arm64.md) 与 `scripts/cross-build-linux-arm64.sh`）。**未运行**。
- 编译项未覆盖/仍待：Linux ARM64 运行、窗口/启动/游戏与 ARM64 缺包兼容库/转译实机；测试套件交叉编译；目标 Qt 库/插件/系统库加载验证。编译结果不替代 33 的实机验收项。

- [ ] 在两种 Linux 架构上分别核对启动器运行架构。按工单 31 的样例覆盖不同代 Java、远古版、新旧正式版、快照及可取得的本地实验版，记录从安装到进入可交互界面的实际情况。
- [ ] 对 Linux ARM64 的缺包样例，验证合适的本机 Java、经验证的兼容原生库和缺项提示。只有设备确实支持时才试用整套 x64 转译，失败后保留实例。
- [ ] 在可用组合中加入已实现的加载器或 OptiFine 样例并核实已生效。记录发行环境、处理器、Java、游戏库、组件及启动方式，区分方案检查和实际进入游戏。
- [ ] 分组合回填实机证据，修复启动器适配问题后复测。设备不可用、图形环境不足或失败原因未明确时记录现场并保留待验证状态。

## Comments

### 准备性实测：Linux AMD64 的 Java 16/21/25 代际（task-49，2026-12-22）

- **范围**：在独立工作树 `build/worktrees/ticket-33` 用实际 `launcher-cli` 下载官方 Mojang 运行时与版本文件，安装、校验并在私有 Xvfb :84（llvmpipe、无音频、离线 Steve）启动以下组合到可交互主菜单：

  | 游戏版本 | Java（官方组件） | 结果 |
  | --- | --- | --- |
  | 1.17.1 | 16.0.1（`java-runtime-alpha`） | 进入主菜单；点击 Singleplayer 打开 Create New World |
  | 1.21.11 | 21.0.13.1（`java-runtime-delta`） | 进入主菜单；点击 Singleplayer 打开 Create New World |
  | 26.4.1 | 25.0.5.1（`java-runtime-epsilon`） | 进入主菜单；点击 Singleplayer 打开 Create New World |

- **修复**：26.4.1 首次安装被 `selectLibraries` 判为缺少 `org.lwjgl:lwjgl-vulkan:3.4.3-mojang` 的 Linux 原生库。该库族只有 macOS MoltenVK 原生库，Linux/Windows 使用系统 Vulkan 驱动；已把「漏列本平台分类器」的缺项判断收窄为跨平台原生库族，并先写失败测试再修复（`tst_gameruntime` 22 项）。
- **约束**：26.4.1 在 Xvfb 下 Vulkan 后端不可用（`VK_ERROR_INITIALIZATION_FAILED`），回退 OpenGL 4.6/llvmpipe；SDL 需 `SDL_VIDEODRIVER=x11`、`SDL_VIDEO_FORCE_EGL=1` 并清除 `WAYLAND_DISPLAY` 才会落在 :84（否则会使用宿主 Wayland）。1.17.1 的 LWJGL 3.2.2 无法从含非 ASCII 字符的路径加载 `libglfw.so`（`Could not initialize class org.lwjgl.glfw.GLFW`），本次经 ASCII 只读链接运行；若玩家把游戏目录设为含中文等路径，1.17.1 仍需另行适配。26.4.1 的 `arguments.default-user-jvm` 当前未被读取，游戏仍能进入主菜单；如需应用这些 JVM 调优参数另开适配。
- **未覆盖（保持开放）**：Linux ARM64 真机（本机无设备，task-43 仍待验证）；Windows/macOS；真实桌面窗口管理语义；本任务不重复运行远古版、实验版与加载器组合，沿用已有实机证据。
- **证据**：完整命令、逐项数据、日志原文与截图见 `docs/evidence/33-linux-validation.md`。正式工单 33 的 Linux ARM64 缺包/兼容库/转译项不因本准备性实测勾选。
- **补录 31 台账**：`1.17.1`（Java 16）、`1.21.11`（Java 21）、`26.4.1`（Java 25）的 Linux AMD64 记录已按精确匹配补录进 `docs/evidence/31-compat-evidence.json` 并写入最终报告（19 条台账、已实测 9、待验证 4,737）；只改变原版矩阵的 Linux AMD64 三行，不改变 ARM64/Windows/macOS 的待验证状态。

### 交叉编译：Linux ARM64（task-56，2026-12-22，仅编译）

- **范围与口径**：按用户最新指示，**非本机架构/系统只做编译验证，不做运行测试**。本机为 Linux AMD64（CachyOS x86_64，Qt 6.12.1），没有 ARM64 设备，未使用 qemu/转译层/模拟器；本次只真实交叉编译启动器，**没有在 ARM64 上运行**，因此不声称任何 ARM64 运行/实机结果，也不勾选本工单中要求实机验证的复选框。
- **结果**：在独立工作树 `build/worktrees/cross-linux-arm`（分支 `cross-linux-arm`，基于集成点 `b1cd45f`）用 Arch aarch64 交叉工具链（GCC 16.2.0 / binutils 2.47 / glibc 2.44 / linux-api-headers 7.0）与 Qt 官方 `linux_gcc_arm64` 6.12.1 包（qtbase/qtsvg + ICU 73.2），以主机 Qt 6.12.1 `moc`/`rcc` + aarch64 `g++` 编译并链接，产出真实 AArch64 ELF：
  - `build/cross-linux-arm/local-launcher`（GUI）：2,959,696 字节，SHA256 `e1c4ef5563fdd52c46b0883b186ca3d8b788588ff296fcb31252e1911ee83e9f`
  - `build/cross-linux-arm/launcher-cli`（CLI）：2,273,400 字节，SHA256 `77801813ad1e8cd2c60258c4967b3387ff5c364966c3b06aa09868c6ed0ee9d8`
  - 二者均为 `ELF 64-bit LSB pie executable, ARM aarch64`，解释器 `/lib/ld-linux-aarch64.so.1`；`readelf -d` 仅依赖 Qt 模块与基础运行库（GUI：Widgets/Gui/Core/Network/Concurrent/Svg；CLI：Core/Network/Concurrent）。产物在忽略的 `build/` 中，不提交。
- **源码改动**：无。`src/`、`tools/`、`launcher.pro`、`tests/` 与 `b1cd45f` 相同，交叉编译无需平台适配补丁；需要处理的只是构建环境问题（主机 `/usr/bin/moc` 为 Qt 5、Qt 包 7z 符号链接警告、Qt 远程文件名、ICU 位于 `qt/` 根目录、`cc1plus` 的 `-B`、交叉 sysroot 缺桌面系统库时的 `-Wl,--allow-shlib-undefined` 等），均写入可复现脚本。
- **Linux AMD64 保持/回归**：本分支未改源码，既有 Linux AMD64 实测（task-49 的 1.17.1/1.21.11/26.4.1 + Java 16/21/25）保持；并在本工作树用主机 Qt 6.12.1 重新构建 AMD64 GUI/CLI 并运行 `scripts/check.sh` 全量 28 套件：**28/28 通过，610 项通过、0 失败、1 跳过**（`tst_importzip::realExperimentalZipRun` 需真实实验版包）。首次全量运行与交叉编译并发时 `tst_importzip::duplicateImportFailureAndCancelKeepPreparedInstance()` 失败一次，单独重跑 3/3 通过、无并发负载的完整重跑通过，属负载下的间歇现象，未改源码/测试。
- **边界与未完成项**：ARM64 产物未运行、未在 ARM64 上打开窗口或启动游戏；ARM64 运行所需 Qt 6.12.1 库/平台插件/系统库（`libEGL`、`libGL`、`libX11`、`libxkbcommon`、`libglib-2.0`、`libzstd`、`libz`、`libfreetype`、`libfontconfig`、`libdbus-1`、`libbrotlidec` 等，glibc ≥ 2.38 供 Qt 库）未部署验证；工单 19 的 ARM64 缺包/兼容原生库/整套 x64 转译路径仍待 ARM64 实机；Windows（task-55/task-42）与 macOS（task-57/task-44）仍待。未改 `docs/spec-status.md`。
- **证据与复现**：完整环境、固定 SHA256 的下载包、关键命令、产物校验与依赖边界见 `docs/evidence/cross-compile-linux-arm64.md`；脚本 `scripts/cross-build-linux-arm64.sh`（从零下载/解压/编译复验通过，产物 SHA256 与首次构建一致）。忽略目录中的清单与日志：`build/cross-linux-arm/build-manifest.txt`、`cross-build-fresh.log`、`host-check-rerun.log`。
