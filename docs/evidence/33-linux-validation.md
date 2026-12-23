# 工单 33 准备性实测：Linux AMD64 的 Java 16 / 21 / 25 组合

**状态截至 2026-12-22。** 本文只记录 board task-49 的准备性实测：在 Linux AMD64 上用实际 `launcher-cli` 从 Mojang 官方源下载 Java 16、21、25 运行时与对应代表版本，完成安装、校验，并在私有 Xvfb 上进入可交互主菜单。正式工单 33 仍受工单 31 阻塞，且本机没有 Linux ARM64 设备；本文不把工单 33 标为完成，Linux ARM64、Windows/macOS 与真实桌面窗口管理语义仍未验证。

## 结论摘要

| 游戏版本 | 游戏声明的 Java（组件） | 实际使用运行时 | 安装/校验 | 进入主菜单 | 点击 Singleplayer 后 |
| --- | --- | --- | --- | --- | --- |
| 1.17.1（release） | 16（`java-runtime-alpha`） | 16.0.1，x86_64 | 通过 | 是 | 打开 Create New World |
| 1.21.11（release） | 21（`java-runtime-delta`） | 21.0.13.1，x86_64 | 通过 | 是 | 打开 Create New World |
| 26.4.1（release） | 25（`java-runtime-epsilon`） | 25.0.5.1，x86_64 | 通过 | 是 | 打开 Create New World |

- 三个运行时都由官方 `all.json` 对应的 Mojang 运行时清单下载，安装到本工作树 `build/t33/java16`、`java21`、`java25`；`bin/java -version`、`release` 与 ELF 头均确认版本与 x86-64 架构。
- 三个版本的文件来自官方源，安装、`--verify` 与真实启动都走与界面相同的 `installVersion` / `checkLocalGame` / `GameLauncher` 应用接口。
- 修复：26.4.1 首次安装被误判缺少 `org.lwjgl:lwjgl-vulkan:3.4.3-mojang` 的 Linux 原生库；已在 `src/gameruntime.cpp` 收窄原生库族的缺项判断，并按 TDD 增加 `tst_gameruntime` 用例（见下）。
- 最终复跑在合并当前集成后的提交 `162d1d8`（集成 `31e9fbe`，含修复 `8250e8c`）上进行；覆盖基线的原始修复提交是 `8250e8c`。

## 环境、隔离与来源

- 发行环境：Linux AMD64（CachyOS，`uname -a`：`Linux cachyos-x8664 7.3.9-1-cachyos ... x86_64`），Qt 6.12.1（`qmake6`），6 核 CPU，16 GB 内存；宿主为 KDE Wayland 会话，带 NVIDIA 驱动，但测试只使用软件渲染。
- 显示：私有 Xvfb 26.1.0 二进制由父级工单 17 验证环境提供（`build/worktrees/ticket-17-validation/build/xvfb/usr/bin/Xvfb`），独立显示 `:84`，`-screen 0 1280x1000x24 -nolisten tcp -auth <独立 Xauthority>`，Mesa llvmpipe（OpenGL 4.6 / Mesa 26.3.2，GLX 可用），无音频设备（`ALSOFT_DRIVERS=null`）。
- 隔离：工作树 `build/worktrees/ticket-33`（分支 `ticket-33`）。游戏、运行时、缓存、实例、日志和截图全部位于工作树内被 `.gitignore` 忽略的 `build/t33/`；仓库只保留本文与 6 张选定截图。未修改系统 Java（`/usr/lib/jvm/java-27-openjdk` 留在原处且未被使用）、系统目录或 `~/.minecraft`；所有实例都在 `build/t33/game/instances/<名称>`。
- 来源与复用：只使用 Mojang 官方源（`piston-meta.mojang.com`、`piston-data.mojang.com`、`libraries.minecraft.net`、`resources.download.minecraft.net`、`launchermeta.mojang.com`）；没有使用 BMCLAPI、第三方镜像或其他外部服务。共享资产只读复用根工作区 `build/real-test/game`（工单 05/06 的 1.20.1 安装）作为 `--reuse-root`；三个版本安装到同一个启动器管理的游戏目录 `build/t33/game`，因此 26.4.1 复用了 1.21.11 的资产对象，没有重复下载已有内容。
- 选样与元数据核对：读取根工作区冻结清单 `tests/fixtures/catalog/version_manifest_v2.json` 与 `build/spec-evidence/full-catalog/catalog-index.json` / `cache/versions/*.json`，确认 `1.17.1` 为 release、声明 `javaVersion.majorVersion=16 / component=java-runtime-alpha`、资产索引 `1.17`；`1.21.11` 为 release、Java 21 / `java-runtime-delta`、资产索引 `29`；`26.4.1` 是冻结清单的 latest release、Java 25 / `java-runtime-epsilon`、资产索引 `36`。`build/spec-evidence/full-catalog/aux-assets-java/java-runtimes-summary.json` 与 `all.json` 记录 linux 下 alpha=16.0.1、delta=21.0.13.1、epsilon=25.0.5.1，与本次实际下载一致。
- 系统 Java 27 未参与：安装日志的 Java 行显示“来源：复用”，目录都是本次 `build/t33/javaXX` 下的托管运行时；启动命令行使用 `javaXX/java-runtime-…-linux/bin/java`，不是 `/usr/lib/jvm/java-27-openjdk`。
- 启动期间的显示/目录约束由 `build/t33/run-launch.sh`（忽略目录中的本地脚本）封装：每次启动在单个 bash 作业内创建显示、启动 `launcher-cli`、等待窗口、截屏、XTEST 点击、等待退出并清理自己创建的进程。详见“约束与已知问题”。
- 根窗口截图后按窗口几何裁切：Xvfb 下 `import -window <GLX 窗口>` 的像素缓存不是完整前台帧（1.17.1 首次窗口抓图只剩背景与图标）；最终截图用 `import -window root` 加 `convert -crop <宽x高+X+Y>`，窗口内容、标题和点击结果均可见。

## 官方 Java 运行时（Linux x86_64）

命令（每个运行时单独执行）：

```sh
./build/cli/launcher-cli --install-java java-runtime-alpha --major 16 --java-root build/t33/java16
./build/cli/launcher-cli --install-java java-runtime-delta --major 21 --java-root build/t33/java21
./build/cli/launcher-cli --install-java java-runtime-epsilon --major 25 --java-root build/t33/java25
```

| Java | 组件 | 版本 | 文件数 | 大小 | 用时 | 可执行文件 | `bin/java -version` 摘要 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 16 | `java-runtime-alpha` | 16.0.1 | 134 | 99.8 MB | 33.8 s | `build/t33/java16/java-runtime-alpha-linux/bin/java` | `openjdk version "16.0.1" 2021-04-20`，Microsoft-22300（build 16.0.1+9） |
| 21 | `java-runtime-delta` | 21.0.13.1 | 137 | 104.6 MB | 22.7 s | `build/t33/java21/java-runtime-delta-linux/bin/java` | `openjdk version "21.0.13.1" 2026-11-17 LTS`，Microsoft-16142594（build 21.0.13.1+2-LTS） |
| 25 | `java-runtime-epsilon` | 25.0.5.1 | 148 | 110.5 MB | 24.6 s | `build/t33/java25/java-runtime-epsilon-linux/bin/java` | `openjdk version "25.0.5.1" 2026-11-17 LTS`，Microsoft-16142607（build 25.0.5.1+2-LTS） |

- 三者均为 `ELF 64-bit LSB pie executable, x86-64`；`release` 的 `JAVA_VERSION` 与上表一致，未声明 `OS_ARCH`，架构由可执行文件头核验。
- 三次 `--install-java` 都是 0 复用、全部从官方运行时清单声明的地址下载；日志在 `build/t33/logs/install-java-{16,21,25}.log`。

## 版本安装与校验

命令：

```sh
# 依次执行；java-root 按版本对应 java16 / java21 / java25
./build/cli/launcher-cli --install 1.17.1 \
  --game-root build/t33/game --cache build/t33/cache \
  --java-root build/t33/java16 \
  --reuse-root /path/to/minecraft-launcher/build/real-test/game
./build/cli/launcher-cli --install 1.21.11 \
  --game-root build/t33/game --cache build/t33/cache \
  --java-root build/t33/java21 \
  --reuse-root /path/to/minecraft-launcher/build/real-test/game
./build/cli/launcher-cli --install 26.4.1 \
  --game-root build/t33/game --cache build/t33/cache \
  --java-root build/t33/java25 \
  --reuse-root /path/to/minecraft-launcher/build/real-test/game
```

| 版本 | 安装文件数 | 下载 / 复用 | 总计 | 下载字节 | 用时 | 客户端 | 依赖库（含原生） | 资源对象 | 日志配置 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 1.17.1 | 3,080 | 302 / 2,778 | 399.1 MB | 125.5 MB | 58.4 s | 1 项 18.6 MB | 44 项 48.4 MB | 3,032 项 331.8 MB（复用 2,775） | 888 B（复用） |
| 1.21.11 | 4,657 | 4,459 / 198 | 526.0 MB | 424.8 MB | 588.6 s | 1 项 29.7 MB | 60 项 61.1 MB（复用 3） | 4,593 项 434.6 MB（复用 193） | 1.0 KB |
| 26.4.1 | 5,474 | 937 / 4,537 | 584.9 MB | 161.4 MB | 145.5 s | 1 项 40.7 MB | 66 项 80.7 MB（复用 7） | 5,404 项 462.9 MB（复用 4,527） | 1.0 KB（复用） |

- 来源汇总：1.17.1 为“官方源 302 个，复用 2778 个”；1.21.11 为“官方源 4459 个，复用 198 个”；26.4.1 为“官方源 937 个，复用 4537 个”。没有换源、没有向未授权来源请求。
- 安装日志的 Java 行：1.17.1 → `Java：16.0.1（…/build/t33/java16/java-runtime-alpha-linux，来源：复用）`；1.21.11 → `Java：21.0.13.1（…/build/t33/java21/java-runtime-delta-linux，来源：复用）`；26.4.1 → `Java：25.0.5.1（…/build/t33/java25/java-runtime-epsilon-linux，来源：复用）`。
- `--verify` 在合并集成的构建上复跑（`build/t33/logs/verify-merged-*.log`），三份输出均包含：

```
版本：<版本> · Java：<版本>
游戏运行架构：x86_64（原生）
  提示：游戏运行架构：本机 x86_64 原生（Java 与原生库齐备）
校验通过：客户端、依赖库、资源与日志配置与版本描述一致。
```

  由于三个版本共用一个游戏目录，校验输出中的“安装目录：8721 个文件 · 1.1 GB”是整个 `build/t33/game` 的总量，不是单个版本的文件数；单版本数量见上表。

### 26.4.1 第一次安装失败与修复

修复前 `--install 26.4.1` 在读取版本描述与资源索引后立即失败（未写入游戏文件）：

```
错误：没有可用的游戏运行架构：缺少 linux/x86_64 原生库：org.lwjgl:lwjgl-vulkan:3.4.3-mojang
```

原因：26.4.1 的版本描述里 `org.lwjgl:lwjgl-vulkan:3.4.3-mojang` 有适用于所有平台的基础 jar，但原生 jar 只有 `natives-macos` 与 `natives-macos-arm64`（macOS 的 MoltenVK）。Linux/Windows 使用系统 Vulkan 驱动，本来就不带该库族的原生 jar。`selectLibraries` 原来的“基础 jar 适用于本平台且该库族存在任意原生变体 → 视为本平台缺项”推断把这种 macOS 专用原生库误判为 Linux 缺项。

修复（`src/gameruntime.cpp`）：按库族记录声明了原生变体的平台集合；只有同一库族在 **两个或更多平台** 提供原生库时，才把“本平台分类器缺失”当作官方漏列的缺项。只有 macOS 原生变体的库族在其他平台不再判缺项；已有“macOS/Windows 有变体、Linux 分类器被移除则报缺项”的行为保持不变。全量 936 个冻结描述扫描中，受影响的仅是含 `lwjgl-vulkan` 的 55 个 26.2–26.4.1 描述（含快照与预发布），其余原生库族判断没有变化。

TDD：先加入 `tests/tst_gameruntime.cpp::macosOnlyNativeFamilyIsNotRequiredOnOtherPlatforms`（构造 `lwjgl-vulkan` 仅 macOS 原生库的元数据），修复前失败 `linuxSelection.nativesComplete()`（报 `org.lwjgl:lwjgl-vulkan:3.4.3-mojang`）；修复后通过。用例同时断言：

- Linux x86_64：原生库完整，`lwjgl-vulkan` 基础 jar 在 classpath，不选入任何 `lwjgl-vulkan` 原生 jar；
- macOS arm64：仍需要并选中 `lwjgl-vulkan-3.4.3-mojang-natives-macos-arm64.jar`；
- Linux arm64：仍报告 7 个 LWJGL 库族缺项，但不把只有 macOS 原生库的 `lwjgl-vulkan` 算作 Linux 缺项。

修复后重新安装 26.4.1 成功（上表数据），`--verify` 通过；本任务没有其他源码修改。

## 实机启动（合并集成后复跑）

每次启动都由 `build/t33/run-launch.sh` 在单个 bash 作业内完成；窗口为请求的 1024×600、离线玩家 `Steve`，游戏在取得运行信号后由 `--wait` 停止（退出码 143），未人工关窗。三个版本的最终截图、日志、窗口属性与点击记录都在合并集成的 CLI 上重新抓取。

| 版本 | 窗口标题（`WM_NAME` / `_NET_WM_NAME`）与 `_NET_WM_PID` | 窗口几何（根坐标） | 运行信号 | 停止 | 启动器 / 游戏内存 | XTEST 点击（窗口内） | 点击后界面 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 1.17.1 | `Minecraft 1.17.1`，PID 29 | 1024×600+128+212，已映射 | 23.9 s | 54.2 s | 6.2 MB / 2267.2 MB | (512, 265) | Create New World |
| 1.21.11 | `Minecraft 1.21.11`，PID 30 | 1024×600+128+212，已映射 | 14.7 s | 45.4 s | 17.6 MB / 1091.7 MB | (512, 265) | Create New World（Game / World / More 标签） |
| 26.4.1 | `Minecraft 26.4.1`，PID 33 | 1024×600+128+212，已映射 | 17.8 s | 53.3 s | 12.6 MB / 1238.4 MB | (512, 265) | Create New World（Game / World / More 标签） |

窗口属性由 `xprop -id <窗口> -notype WM_NAME WM_STATE _NET_WM_NAME _NET_WM_PID` 与 python-xlib 查询（`build/t33/evidence/<版本>/window-main.*`）确认。26.4.1 还会先创建一个 320×480、`map_state=0` 的隐藏窗口 `Minecraft - RenderPearl OpenGL Hidden Utility Window`；脚本按“已映射且非隐藏工具窗口”选中真正的 `Minecraft 26.4.1`（0x200038）。

- 首次启动引导：1.21.11 与 26.4.1 第一次启动出现“Welcome to Minecraft!”辅助功能引导（1.21.11 Continue 在窗口内约 (512, 570)，26.4.1 约 (512, 568)）；点击 Continue 后进入主菜单，游戏随后写入 `onboardAccessibility:false`。上表最终启动因此直接进入主菜单并点击 Singleplayer。1.17.1 没有该引导，直接进入主菜单。
- 1.17.1 无存档时点击 Singleplayer 打开旧式单页“Create New World”；1.21.11 与 26.4.1 则打开带 Game / World / More 标签的新界面。三种结果都证明主菜单可交互；未创建世界、未进入世界。

日志关键行（完整日志在忽略目录 `build/t33/evidence/<版本>/latest.log`）：

1.17.1：

```
[14:38:13] [Render thread/INFO]: Setting user: Steve
[14:38:13] [Render thread/INFO]: Backend library: LWJGL version 3.2.2 build 10
[14:38:27] [Render thread/INFO]: OpenAL initialized.
[14:38:27] [Render thread/INFO]: Sound engine started
[14:38:28] [Render thread/INFO]: Created: 1024x1024x4 minecraft:textures/atlas/blocks.png-atlas
```

1.21.11：

```
[14:39:19] [Render thread/INFO]: Setting user: Steve
[14:39:19] [Render thread/INFO]: Backend library: LWJGL version 3.3.3+5
[14:39:24] [Render thread/INFO]: OpenAL initialized on device No Output
[14:39:24] [Render thread/INFO]: Sound engine started
[14:39:24] [Render thread/INFO]: Created: 2048x2048x4 minecraft:textures/atlas/blocks.png-atlas
```

26.4.1：

```
[14:40:17] [Render thread/INFO]: Setting user: Steve
[14:40:17] [Render thread/INFO]: Backend library: LWJGL version 3.4.3+4
[14:40:18] [Render thread/ERROR]: Failed to create backend Vulkan
[14:40:18] [Render thread/INFO]: Using graphics backend OpenGL, using drivers: 4.6 (Core Profile) Mesa 26.3.2-arch3.3
[14:40:18] [Render thread/INFO]: Using graphics device: llvmpipe (LLVM 23.1.7, 256 bits) (Mesa)
[14:40:18] [Render thread/INFO]: Created window using SDL video driver: x11
[14:40:22] [Render thread/INFO]: OpenAL initialized on device No Output
[14:40:22] [Render thread/INFO]: Sound engine started
[14:40:23] [Render thread/INFO]: Created: 2048x2048x4 minecraft:textures/atlas/blocks.png-atlas
```

启动命令行（`build/t33/evidence/<版本>/game-cmdline.txt`）使用对应的 Java 16/21/25 可执行文件、主类 `net.minecraft.client.main.Main`、`--version <版本>`、`--assetIndex 1.17/29/36`、`--assetsDir`、`--gameDir` 与 `--width 1024 --height 600`。26.4.1 的命令行还包含版本描述中的 `-XX:StackShadowPages=32`、`--enable-native-access=ALL-UNNAMED`、`--add-exports java.base/jdk.internal.misc=ALL-UNNAMED`，以及按新布局生成的 `-Djava.library.path=…/natives/26.4.1-x86_64/java`、`-Dorg.lwjgl.system.SharedLibraryExtractPath=…/lwjgl`、`-Dio.netty.native.workdir=…/netty`、`-Djna.tmpdir=…/jna`。

### 截图

1.17.1（Java 16.0.1）主菜单与点击 Singleplayer 后的界面：

![Minecraft 1.17.1 主菜单](linux-1.17.1-java16-main-menu.png)

![Minecraft 1.17.1 Create New World](linux-1.17.1-java16-create-world.png)

1.21.11（Java 21.0.13.1）主菜单与点击 Singleplayer 后的界面：

![Minecraft 1.21.11 主菜单](linux-1.21.11-java21-main-menu.png)

![Minecraft 1.21.11 Create New World](linux-1.21.11-java21-create-world.png)

26.4.1（Java 25.0.5.1）主菜单与点击 Singleplayer 后的界面：

![Minecraft 26.4.1 主菜单](linux-26.4.1-java25-main-menu.png)

![Minecraft 26.4.1 Create New World](linux-26.4.1-java25-create-world.png)

## 约束与已知问题

- **26.4.1 的 Vulkan 后端在本环境不可用**：Xvfb/llvmpipe 没有可用的 Vulkan 物理设备，日志为 `setup_loader_term_phys_devs: Failed to detect any valid GPUs`、`Failed to create backend Vulkan`（`VK_ERROR_INITIALIZATION_FAILED`），游戏自动回退到 `OpenGL` 4.6 / llvmpipe 并正常渲染。未在带可用 Vulkan 驱动的真实桌面 GPU 上验证 Vulkan 路径。
- **26.4.1 的 SDL 需要显式固定在 X11**：SDL3 默认优先 Wayland；若继承宿主 `WAYLAND_DISPLAY`，它会以 `SDL video driver: wayland` 在真实桌面创建窗口而不落在隔离的 `:84`。本次最初一次尝试因此不在隔离显示上，**已丢弃且未作为证据**；随后固定 `SDL_VIDEODRIVER=x11` 并清除 `WAYLAND_DISPLAY` / `XDG_SESSION_TYPE`。在 X11 下 SDL 的 GLX 路径又报 `Couldn't find matching GLX visual`，加 `SDL_VIDEO_FORCE_EGL=1` 后通过 EGL 使用 llvmpipe 正常创建窗口（最终日志为 `Created window using SDL video driver: x11`）。这三个环境变量是复现本次结果的条件。
- **1.17.1 在非 ASCII 路径下失败**：工作区路径含中文（`…/程序/minecraft启动器/…`）时，LWJGL 3.2.2 的 Linux 原生库加载器用 ASCII 转换路径，`libglfw.so` 打不开，游戏报 `Could not initialize class org.lwjgl.glfw.GLFW`（独立探测为 `Failed to dynamically load library: …/libglfw.so (error = null)`）。本机实测把同一目录经 ASCII 临时符号链接 `/tmp/t33-linux-b33` 暴露给游戏后正常启动；这是 LWJGL 3.2.2 的路径限制，不是版本或 Java 16 不兼容。默认应用数据目录 `~/.local/share/Local Launcher` 为 ASCII，所以默认路径不受影响；但若玩家把游戏目录设到含中文等字符的路径，1.17.1 仍需另行适配（本次未改源码）。1.21.11 与 26.4.1 也通过同一 ASCII 链接运行，非 ASCII 路径未单独验证。
- **26.4.1 的 `arguments.default-user-jvm` 尚未应用**：该版本描述新增了 `default-user-jvm`（如 `-XX:ErgoHeapSizeLimit=4G`、`-XX:MaxRAMPercentage=25`、`-XX:+UseCompactObjectHeaders`、`-XX:+AlwaysPreTouch`、`-XX:+UseStringDeduplication`、`-XX:+UseZGC` 等 JVM 调优参数）；当前启动参数只读取 `arguments.jvm` 与 `arguments.game`，命令行中没有这些参数（已验证）。游戏仍能正常进入主菜单并完成点击，但这些官方默认 JVM 参数未生效；若要完整对齐官方启动器行为，可另开适配。
- **26.4.1 的原生库布局**：版本描述把 `java.library.path` 指向 `${natives_directory}/java`，JNA/Netty/LWJGL 分别指向 `${natives_directory}/jna`、`/netty`、`/lwjgl`。当前启动器仍把原生 jar 扁平解压到 `instances/<实例>/.launcher/natives/26.4.1-x86_64/`；运行时 LWJGL 3.4.3 从 classpath 自动解压到 `lwjgl/`、JNA/Netty 建立各自工作目录，`java/` 目录未生成，但本次未见加载失败、游戏正常进入主菜单。该点没有改动源码，记录为后续版本兼容的观察项。
- **Xvfb 下的非致命日志**：离线身份导致 `Failed to verify authentication`（401）、Realms / Signaling 授权失败、`Failed to fetch user properties`；缺少 `libflite` 导致 Narrator 初始化失败；1.21.11 出现一次 `GL ERROR … 65547: X11: Standard cursor shape unavailable`（Xvfb 无标准光标）。这些都不影响进入主菜单与点击。
- **窗口语义**：Xvfb 没有窗口管理器，只验证了窗口映射、标题/几何、XTEST 点击与进程存续；隐藏/关闭/恢复等真实桌面窗口管理语义仍归工单 17 的证据范围。
- **平台与范围**：没有 Linux ARM64、Windows 或 macOS 设备；未验证 ARM64 缺包/兼容原生库/整套 x64 转译，也未在真实 GPU 桌面验证 26.4.1 的 Vulkan；未测试其他游戏版本（远古、实验版、旧正式版/快照等）或加载器/OptiFine 的新组合。本任务不重复运行这些已有实机证据：Java 8（1.12.2/1.10.2 + LiteLoader，1.6.4/13w41a 旧版）见 [`docs/evidence/24-liteloader.md`](24-liteloader.md) 与工单 14 的实机记录；Java 17 + 1.20.1 的校验/启动见 [规格实施状态](../spec-status.md) 及 [`docs/evidence/19-arm64-game-runtime.md`](19-arm64-game-runtime.md)；加载器见 [Quilt](21-quilt.md)、[Legacy Fabric](25-legacy-fabric.md)、[Forge/OptiFine 组合](28-optifine-combinations.md) 与规格状态中的 Fabric/Forge 证据；实验版 ZIP 见规格状态“实验版压缩包导入与实机启动证据”；远古 Alpha/Beta 沿用工单 15 工作树 `build/worktrees/ticket-15/build/t15/evidence/` 的既有实机记录（`alpha-final-menu.png`、`beta-final-menu.png` 及点击后的 `*-after-click.png`；该工单 task-29 仍在进行、尚未合入集成）。上述组合未在本次准备性实测中复测。
- **工单状态**：正式工单 33（Linux 双架构实测）与 board task-43 仍待工单 31 的六平台方案检查与 Linux ARM64 实机；本次只完成准备性 task-49，未勾选工单 33 的任何 ARM64/双架构完成项。三条 Linux AMD64 实测记录已补录进工单 31 最终台账（`docs/evidence/31-compat-evidence.json`，19 条）；不改变 ARM64/双架构待验证状态。

## 复现

工作树与构建（使用 `-j1` 的聚焦构建）：

```sh
cd /path/to/minecraft-launcher/build/worktrees/ticket-33
mkdir -p build/cli
qmake6 -o build/cli/Makefile tools/cli.pro
make -C build/cli -j1

# 官方运行时
./build/cli/launcher-cli --install-java java-runtime-alpha --major 16 --java-root build/t33/java16
./build/cli/launcher-cli --install-java java-runtime-delta --major 21 --java-root build/t33/java21
./build/cli/launcher-cli --install-java java-runtime-epsilon --major 25 --java-root build/t33/java25
```

安装、校验与测试命令见上文（`--install` / `--verify`）。启动复现的关键是 `build/t33/run-launch.sh <版本> <java 相对 build/t33 的路径> <实例名> <等待秒数> [点击窗口内 x y]`：

```sh
# 单个 bash 作业内由 run-launch.sh 完成：
# 1) ln -sfn <worktree>/build/t33 /tmp/t33-linux-b33  （ASCII 路径，供 1.17.1 的 LWJGL 3.2.2 使用）
# 2) Xvfb :84 -screen 0 1280x1000x24 -nolisten tcp -auth <scoped Xauthority> &
# 3) 清理 WAYLAND_DISPLAY、设置 SDL_VIDEODRIVER=x11 SDL_VIDEO_FORCE_EGL=1
#    LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe MESA_LOADER_DRIVER_OVERRIDE=swrast
#    ALSOFT_DRIVERS=null DISPLAY=:84 XAUTHORITY=<auth>
# 4) launcher-cli --launch <版本> --game-root /tmp/t33-linux-b33/game \
#      --version-dir /tmp/t33-linux-b33/game/versions/<版本> \
#      --instance /tmp/t33-linux-b33/game/instances/<实例> \
#      --java /tmp/t33-linux-b33/<java 相对路径> --player Steve --wait <秒> \
#      --width 1024 --height 600
# 5) 等待窗口，import -window root 后按窗口几何 convert -crop 截屏，
#    xvfb_win.py :84 click 512 265 用 XTEST 点击 Singleplayer（查看 Create New World）
```

`run-launch.sh`、`xvfb_win.py`、`mkxauth.py` 与全部运行时、游戏文件、实例、日志、截图一样位于忽略的 `build/t33/` 中，不提交；核心命令与参数已在上文列出。XTEST 点击坐标为窗口内局部坐标，由窗口几何换算为根坐标。

聚焦测试（合并集成后的构建）：

```sh
qmake6 -o build/gameruntime/Makefile tests/gameruntime.pro && make -C build/gameruntime -j1
./build/gameruntime/tst_gameruntime
# 同法运行 readiness / launch / install / layers / legacyfabric
```

## 自动化测试结果（合并集成后）

| 套件 | 结果 |
| --- | --- |
| `tst_gameruntime` | 22 项通过（含新增的 `macosOnlyNativeFamilyIsNotRequiredOnOtherPlatforms`） |
| `tst_readiness` | 37 项通过 |
| `tst_launch` | 23 项通过 |
| `tst_install` | 37 项通过 |
| `tst_layers` | 8 项通过 |
| `tst_legacyfabric` | 23 项通过 |

未运行完整 `scripts/check.sh` 全量套件；上述 6 个套件共 150 项是本修复涉及的共享选择/启动/安装/校验/层合并及集成中同一选择接缝的 Legacy Fabric 套件的聚焦回归。

## 证据文件

- 仓库保留：本文；`docs/evidence/linux-1.17.1-java16-main-menu.png`、`linux-1.17.1-java16-create-world.png`、`linux-1.21.11-java21-main-menu.png`、`linux-1.21.11-java21-create-world.png`、`linux-26.4.1-java25-main-menu.png`、`linux-26.4.1-java25-create-world.png`（6 张选定截图；没有提交任何游戏文件、运行时、日志、实例或存档）。
- 忽略目录（可现场复核，不提交）：`build/t33/evidence/<版本>/` 下的 `launch.log`、`latest.log`、`game-cmdline.txt`、`window-main.*`、`click.txt`、根窗口截图；`build/t33/logs/` 下的安装/校验/启动日志；`build/t33/game/`、`build/t33/java16|21|25/`、`build/t33/cache/`。
- 日志为离线身份，访问令牌为占位值 `0`，不含真实账号凭据；未访问或修改系统 Java 与 `~/.minecraft`。
