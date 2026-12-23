# 工单 21：Quilt 安装与实机启动

2026-12-22 在 Linux AMD64（CachyOS，内核 `7.3.9-1-cachyos`，Qt 6.12.1）上，用实际 `launcher-cli` 从官方 Quilt Meta 与 Quilt/Fabric Maven 安装 Minecraft 1.20.1 + Quilt Loader 0.24.0，并在 Xvfb 虚拟显示器上进入游戏主菜单。安装、恢复与启动都走与界面相同的 `installVersion` / `checkLocalGame` / `GameLauncher` 应用接口。

## 验收环境与隔离

- 真实游戏与 Java 只读复用 `build/real-test/game`（工单 05/06 安装的 1.20.1）和 `build/real-test/java`（Mojang `java-runtime-gamma` 17.0.21.1，Microsoft OpenJDK `17.0.21.1+2-LTS`）。安装目标、缓存、实例与日志都在本分支的 `build/quilt-test/`、`build/worktrees/ticket-21/build/quilt-test/`（`build/` 已忽略），不写入 `build/real-test`，也不触碰用户桌面。
- Xvfb 使用工单 17 验证过的解包二进制 `build/worktrees/ticket-17-validation/build/xvfb/usr/bin/Xvfb`，独立显示 `:93`（`-screen 0 1280x720x24 -nolisten tcp`），独立 authority 文件 `build/quilt-test/xvfb-auth`，Mesa/llvmpipe 软件渲染。Xvfb 与游戏进程在同一次 bash 调用中启动、截图、退出；游戏窗口按窗口标题 `Minecraft 1.20.1` 定位后只用 `import -window <id>` 抓目标窗口。
- 离线身份 `Steve`；未安装模组、QSL 或 Fabric API；未改动系统 Java、系统目录或用户桌面。

## 上游取数与来源核对（2026-12-22 实测）

| 地址 | 结果 |
| --- | --- |
| `https://meta.quiltmc.org/v3/versions/loader/1.20.1` | HTTP 200，313 个构建；稳定版 54 个，最新稳定版 **0.30.2**，另有 `0.31.0-beta.9` 等预发布版 |
| `https://meta.quiltmc.org/v3/versions/loader/1.20.1/0.24.0` | HTTP 200；`loader.version=0.24.0`、`launcherMeta.min_java_version=8`，含 loader 与 hashed 的 SHA1/大小 |
| `https://meta.quiltmc.org/v3/versions/loader/1.20.1/0.24.0/profile/json` | HTTP 200；`id=quilt-loader-0.24.0-1.20.1`、`inheritsFrom=1.20.1`、`mainClass=org.quiltmc.loader.impl.launch.knot.KnotClient`、14 个依赖库 |
| `https://meta.quiltmc.org/v3/versions/loader/1.8.9` | HTTP 404 `not_found`：未收录的游戏版本按「没有适用发行版」说明原因 |
| `https://bmclapi2.bangbang93.com/quilt-meta/v3/versions/loader/1.20.1` | HTTP 404 `COMMON_NO_SUCH_OBJECT`（`未找到quilt meta`） |
| `https://bmclapi2.bangbang93.com/maven/org/quiltmc/quilt-loader/0.24.0/quilt-loader-0.24.0.jar.sha1` | HTTP 404 `Not Found` |
| `https://bmclapi2.bangbang93.com/maven/net/fabricmc/intermediary/1.20.1/intermediary-1.20.1.jar.sha1` | HTTP 404 `Not Found` |

`0.24.0` 的 14 个依赖库来自 Quilt 官方 Maven（`maven.quiltmc.org/repository/release/`，4 个：quilt-json5、quilt-config、quilt-loader、hashed）与 Fabric 官方 Maven（`maven.fabricmc.net/`，10 个：tiny-mappings-parser、sponge-mixin、tiny-remapper、access-widener、asm 系列 5 个、intermediary）。

内容标识来源与核对：

- `org.quiltmc:quilt-loader:0.24.0`：Quilt 构建信息声明 `sha1=4871568efbf6714774904c97b438d2b2bb7f4eba`、`file_size=1835091`；官方 Maven 的 `.sha1` 文件值相同。
- `org.quiltmc:hashed:1.20.1`：构建信息声明 `sha1=2348b0ec7955c354ecb49f700b8a7b3f78e65a75`、`file_size=798778`；官方 Maven 的 `.sha1` 文件值相同。
- 其余 12 个依赖在构建信息中没有哈希，安装器向各自官方 Maven 的 `<jar>.sha1` 取 40 位十六进制值；`net.fabricmc:intermediary:1.20.1` 为 `97d0bff94981e37bd7a4362deee53c9a84e3fb21`。缺少或无效 `.sha1` 时构建解析直接失败，不把未校验内容放进游戏。
- 安装配置只接受 `https://maven.quiltmc.org/` 与 `https://maven.fabricmc.net/` 两个允许的官方 Maven；`inheritsFrom`、主类（与构建信息 `mainClass.client` 比对）、`org.quiltmc:quilt-loader:<构建>` 与 `org.quiltmc:hashed:<游戏版本>` 坐标缺一不可。

以上响应已录制为 `tests/fixtures/quilt/`（列表裁剪为 6 个代表构建，完整构建信息与 profile 保留原文）。

## 真实安装（一次确认、按允许来源）

```sh
cd build/worktrees/ticket-21
./build/cli/launcher-cli --install 1.20.1 --loader quilt:0.24.0 \
  --game-root build/quilt-test/game --cache build/quilt-test/cache \
  --reuse-root /path/to/minecraft-launcher/build/real-test/game \
  --java-root /path/to/minecraft-launcher/build/real-test/java
```

输出摘要（`build/quilt-test/install.log`）：

```
  客户端：1 项 · 22.0 MB · 可复用 1
  依赖库与原生库：51 项 · 55.3 MB · 可复用 51
  资源索引：1 项 · 403.6 KB · 可复用 1
  资源对象：3577 项 · 624.2 MB · 可复用 3577
  日志配置：1 项 · 888 B · 可复用 1
  Quilt 依赖库：13 项 · 780.1 KB · 可复用 0
  Quilt Loader：1 项 · 1.8 MB · 可复用 0
  加载器描述：1 项 · 2.2 KB · 可复用 0
安装完成：3647 个文件（下载 15、复用 3632）· 总计 707.2 MB · 下载 5.3 MB · 用时 21.3 s
实际来源：官方源 14 个，复用 3632 个
版本目录：.../build/quilt-test/game/versions/quilt-loader-0.24.0-1.20.1
加载器：Quilt Loader 0.24.0（配置 quilt-loader-0.24.0-1.20.1，15 个文件）
Java：17.0.21.1（.../build/real-test/java/java-runtime-gamma-linux，来源：复用）
  说明：另有 1 个加载器版本描述由启动器写入，不计入下载来源
  说明：Quilt Loader 0.24.0（来自官方 meta.quiltmc.org）
  说明：Quilt 依赖库来自 Quilt 与 Fabric 官方 Maven（maven.quiltmc.org、maven.fabricmc.net）；BMCLAPI 未镜像 Quilt Meta 与这些 Maven，Quilt 资源只从发布方的官方来源取得，不经过镜像改写。
  说明：Quilt Loader 与 hashed 的内容标识来自 Quilt 官方构建信息；其余依赖的内容标识来自对应官方 Maven 的 .sha1 文件。
  说明：Quilt 标准库（QSL）、Fabric API 等模组前置库不随 Quilt Loader 安装；需要它们的模组会在依赖补齐时单独判断（工单 26）。
```

- 15 = 14 个依赖库 + 1 个本地写入的版本层描述；14 个网络下载全部来自官方 Quilt/Fabric Maven，未向 BMCLAPI 发出请求。
- 第二次安装全部复用：`下载 0、复用 3647`（测试断言与 CLI 行为一致）。

### 缺项后的恢复（真实文件）

删除已安装的 Quilt 层描述与 `quilt-loader-0.24.0.jar` 后，以同样的 `--loader quilt:0.24.0` 重跑安装：

```
安装完成：3647 个文件（下载 2、复用 3645）· 总计 707.2 MB · 下载 1.8 MB · 用时 19.0 s
实际来源：官方源 1 个，复用 3645 个
版本目录：.../build/quilt-test/game/versions/quilt-loader-0.24.0-1.20.1
加载器：Quilt Loader 0.24.0（配置 quilt-loader-0.24.0-1.20.1，15 个文件）
```

仅重新取得缺失的加载器 jar 并重新写入层描述；原版文件与其余 Quilt 依赖继续复用。恢复后的实例仍使用玩家选定的 Quilt Loader 0.24.0（不是默认最新稳定版 0.30.2）。`--verify quilt-loader-0.24.0-1.20.1` 输出：

```
安装目录：3647 个文件 · 707.2 MB
版本：1.20.1 · Java：17.0.21.1
游戏运行架构：x86_64（原生）
  提示：安装包含 Quilt Loader 0.24.0（配置 quilt-loader-0.24.0-1.20.1）
校验通过：客户端、依赖库、资源与日志配置与版本描述一致。
```

## 真实启动（Xvfb :93）

```sh
# 同一次 bash 调用内：xauth -f build/quilt-test/xvfb-auth 生成独立 cookie；
# Xvfb :93 -screen 0 1280x720x24 -nolisten tcp -auth build/quilt-test/xvfb-auth
DISPLAY=:93 XAUTHORITY=.../xvfb-auth LIBGL_ALWAYS_SOFTWARE=1 ALSOFT_DRIVERS=null \
./build/cli/launcher-cli --launch quilt-loader-0.24.0-1.20.1 \
  --game-root build/quilt-test/game \
  --version-dir build/quilt-test/game/versions/quilt-loader-0.24.0-1.20.1 \
  --instance build/quilt-test/instance-quilt \
  --java /path/to/minecraft-launcher/build/real-test/java/java-runtime-gamma-linux/bin/java \
  --player Steve --wait 50 --width 854 --height 480
```

启动器输出（`build/quilt-test/xvfb-launch.log`）：

```
[0.0] 启动中：游戏进程已创建，等待运行信号
[7.1] 运行中：游戏已启动
游戏进程 PID：25
内存：启动器 15.8 MB · 游戏 1411.2 MB
等待 50 秒结束，停止游戏进程。
[57.5] 已退出：游戏已退出（代码 143）
```

游戏实际命令行包含：

- 主类 `org.quiltmc.loader.impl.launch.knot.KnotClient`；
- `--version quilt-loader-0.24.0-1.20.1`；
- 类路径上的原版 `1.20.1.jar` 与全部 Quilt 依赖（`quilt-loader-0.24.0.jar`、`hashed-1.20.1.jar`、`intermediary-1.20.1.jar` 等），natives 解压到 `instance-quilt/.launcher/natives/quilt-loader-0.24.0-1.20.1-x86_64`。

Quilt 生效证据（`build/quilt-test/instance-quilt/logs/latest.log`）：

```
[04:46:45] [main/INFO]: Loading Minecraft 1.20.1 with Quilt Loader 0.24.0
[04:46:46] [main/INFO]: Loading 4 mods:
...
|     2 | Quilt Loader             | quilt_loader | 0.24.0  | Quilt   | 4871568efbf6714774904c97b438d2b2bb7f4eba | <user>/程序/minecraft启动器/build/worktrees/ticket-21/build/quilt-test/game/libraries/org/quiltmc/quilt-loader/0.24.0/quilt-loader-0.24.0.jar |                                             |
...
Plugin Types: {quilted_fabric_loader=[Fabric], quilt_loader=[Quilt, Builtin]}
[04:46:46] [main/INFO]: SpongePowered MIXIN Subsystem Version=0.8.5 ... Service=Knot/Quilt Env=CLIENT
```

（`Loading 4 mods` 列出 Minecraft、Quilt Loader、OpenJDK 64-Bit Server VM 与 Quilt Loader 内嵌的 MixinExtras；`Plugin Types` 中的 `quilted_fabric_loader` 是 Quilt 自带的 Fabric 兼容插件。未安装任何第三方模组。日志中的 `Failed to verify authentication` 与 `Error while loading the narrator`（缺 `libflite`/OpenAL 音频设备）属于离线身份、无音频环境下的已知非致命错误，与工单 02/17 记录一致。）

主菜单截图：首轮启动先出现首次运行的无障碍引导，第二次启动在实例 `options.txt` 中设置 `onboardAccessibility:false` 后直接进入主菜单。窗口标题 `Minecraft 1.20.1`，854×448 内容区（请求 854×480）：

![Minecraft 1.20.1 + Quilt Loader 0.24.0 主菜单](minecraft-1-20-1-quilt-main-menu.png)

首次启动的无障碍引导（同一窗口，游戏可交互界面）：

![Quilt 实例首次启动引导](minecraft-1-20-1-quilt-onboarding.png)

## 自动化覆盖

- `tests/tst_quilt.cpp`（22 项）：官方列表/构建/profile 夹具核对发行版排序、推荐 0.30.2、预发布与 Java 要求、404/空列表原因、缓存回落；真实 profile 的 14 个依赖与 Quilt/官方 Maven 哈希值、12 个未声明大小；可复用统计；显式 0.24.0 与默认 0.30.2；错误父版本/主类/未知依赖/非官方 Maven/缺 `.sha1` 被拒；层继承与 Quilt 识别；`installVersion` 安装+复用、失败不报安装成功且重试仍为 0.24.0、来源汇总包含官方 Maven 的 14 个下载、就绪证据与缺库失败、启动主类/类路径/`--version`、预览与实例隔离；BMCLAPI 首选时 Quilt 文件只解析到官方发布方（`sourceProvidesCategory` 对 Quilt 类别返回 false）。
- `tests/tst_home.cpp`（49 项，含 2 项 Quilt 界面用例）：驱动真实版本浏览器下拉框与预览/确认/取消；Quilt 与 Fabric 在同一加载器选择中出现；预览与确认写明 Quilt Loader 与 QSL 前置库说明；没有适用发行版时保留游戏版本选择并解释原因，原版仍可安装；Quilt 配置取不到时保留已选的 Quilt 构建并禁用安装。
- 相关：`tst_layers` 8 项、`tst_fabric` 21 项、`tst_install` 26 项、`tst_download` 29 项（含加载器类别来源规则），`scripts/check.sh` 全部 17 个套件通过。

## 未验证与边界

- 仅实机验证 Linux AMD64 + Minecraft 1.20.1 + Quilt Loader 0.24.0（原生 x86_64 Java 17）。默认最新稳定版 0.30.2 只在夹具/单元测试中核对过发行版选择与清单，未实机启动；未实测 0.31.0-beta.9 等预发布版。
- 未安装任何 Quilt 模组或 QSL/Fabric API；「Quilt 加载生效」由 Quilt Loader 自身日志、Mod Table 条目、Knot 主类与启动命令行确认，不是第三方模组的运行证据。
- 未在 Windows、macOS、ARM64 或旧版 Minecraft 上验证；BMCLAPI 的 Quilt 404 为本次本机单点实测，不代表其未来状态。
- 锁定来源（工单 09）的缺项暂停/本地补件/临时换源界面尚未合入本分支：本分支将 Quilt 加载器与依赖类别声明为 BMCLAPI 不提供（自动模式只解析到官方发布方，已测试），锁定 BMCLAPI 时由工单 09 的下载策略按缺项暂停；Quilt Meta/构建信息/安装配置的取数当前与 Fabric 相同，直连官方发布方并支持缓存回落，是否受 09 的锁定元数据策略约束取决于合并后的共享取数接缝。
- Xvfb 无窗口管理器，只验证游戏窗口内容与主菜单；真实桌面上的窗口管理语义见工单 17。游戏在 `--wait 50` 后被启动器停止（退出码 143），未人工关闭窗口。
