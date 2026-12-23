# 工单 25 · Legacy Fabric 实机证据

2026-12-22 在 Linux AMD64（CachyOS，内核 `7.3.9-1-cachyos`，Qt 6.12.1）上，用实际
`launcher-cli` 从 Legacy Fabric 官方 Meta 与官方 Maven 安装 Minecraft 1.12.2 +
Legacy Fabric（Fabric Loader 0.20.1，Legacy 映射 `net.legacyfabric:intermediary:1.12.2`），
并在独立 Xvfb 显示器上进入主菜单、点击「Singleplayer」进入选择世界界面。安装、校验与启动
都走与界面相同的 `installVersion` / `checkLocalGame` / `GameLauncher` 应用接口。

## 环境与隔离

- 系统：Linux 7.3.9-1-cachyos x86_64；软件渲染（Mesa llvmpipe），无音频设备；
  Xvfb 版本 26.1.0（从工单 17 验证过的解包二进制
  `build/worktrees/ticket-17-validation/build/xvfb/usr/bin/Xvfb` 启动，未安装系统包）。
- 显示器：独立 `:89`，`-screen 0 1280x1000x24 -nolisten tcp`；本机没有 `xauth`，
  因此未使用 authority 文件（独立显示器、无窗口管理器、不占用用户 `:0`）。
  `LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe MESA_LOADER_DRIVER_OVERRIDE=swrast
  __GLX_VENDOR_LIBRARY_NAME=mesa __EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json`。
- 只读复用：Java 8 来自工单 14 的 `build/worktrees/ticket-14/build/legacy/java/jre-legacy-linux`
  （`1.8.0_202`）；1.12.2 原版文件来自 `build/worktrees/ticket-14/build/legacy/game`。
  本次安装目标、缓存、实例、日志与截图都在本工作树 gitignore 的
  `build/real-legacyfabric/`，未改写工单 14 的目录，仓库不包含任何 Mojang/Legacy Fabric
  文件、Java 运行时或加载器 jar。
- 存档隔离：实例目录为 `build/real-legacyfabric/instance`，`saves/`、`mods/`、`config/`
  与 `logs/` 都在实例自己的目录；主菜单点击只进入空世界列表，没有创建或改写世界。

## 官方 Meta 与来源核对（2026-12-22）

| 请求 | 结果 |
| --- | --- |
| `GET https://meta.legacyfabric.net/v2/versions/loader/1.12.2` | HTTP 200，252 393 字节，76 个条目；只有 `0.20.1` 标记为稳定版 |
| `GET .../loader/1.12.2/0.20.1` | HTTP 200；`loader.maven = net.fabricmc:fabric-loader:0.20.1`，`intermediary.maven = net.legacyfabric:intermediary:1.12.2`，`launcherMeta.min_java_version = 8` |
| `GET .../loader/1.12.2/0.20.1/profile/json` | HTTP 200；`id = fabric-loader-0.20.1-1.12.2`，`inheritsFrom = 1.12.2`，`mainClass = net.fabricmc.loader.impl.launch.knot.KnotClient`，11 个依赖库 |
| `GET .../loader/1.20.1`（不受支持） | HTTP 400，响应体 `[]`；适配器按「Legacy Fabric 没有适用于 Minecraft 1.20.1 的发行版」说明，不回落现代 Fabric |
| `maven.legacyfabric.net` 依赖 | 官方 302 跳转到 `https://repo.legacyfabric.net/legacyfabric/...`；适配器只接受 `maven.legacyfabric.net` / `maven.fabricmc.net` 两个官方 Maven 主机，HTTP 层按安全重定向跟随 |
| BMCLAPI（`/maven/net/legacyfabric/...`、`/maven/org/lwjgl/lwjgl/...`） | 均为 404；Legacy Fabric 的加载器与依赖类别声明为仅官方源，锁定 BMCLAPI 时按缺项处理并保留锁定 |

profile 与官方 Maven 的实际内容：

- `net.fabricmc:fabric-loader:0.20.1`（`maven.fabricmc.net`，SHA1 `7c7f9831…03296`）
- `net.legacyfabric:intermediary:1.12.2`（`maven.legacyfabric.net`，SHA1 `373243ac…d260`）
- `org.lwjgl.lwjgl:lwjgl:2.9.4+legacyfabric.18`、`lwjgl_util`（SHA1 `79f6fff1…b38e`、`867f59f4…e9c0`）
- `org.lwjgl.lwjgl:lwjgl-platform:2.9.4+legacyfabric.18`：profile 只给 `natives` 映射与仓库地址、没有 `downloads`；按目标平台 classifier 得到 `natives-linux` 的 `…-natives-linux.jar`（SHA1 `6ed724df…3835`），只解压不进 classpath
- 其余 6 个依赖（`org.ow2.asm:*:9.10.1` 与 `net.fabricmc:sponge-mixin:0.17.5+mixin.0.8.7`）的 SHA1 与大小内联在 profile 中

安装器在写入任何文件前核对：`inheritsFrom` 等于所选历史版本、主类与构建信息一致、
profile 引用 `net.fabricmc:fabric-loader:<构建>` 与 `net.legacyfabric:intermediary:<游戏版本>`、
不出现 `net.fabricmc:intermediary`、所有依赖地址在允许的官方 Maven 内、缺失的 SHA1 必须
从官方 `.sha1` 取得且格式有效。加载器层保持官方 profile 原文写入
`versions/fabric-loader-0.20.1-1.12.2/fabric-loader-0.20.1-1.12.2.json`。

## 安装与校验

```sh
ROOT=/path/to/minecraft-launcher
cd "$ROOT/build/worktrees/ticket-25"
./build/cli/launcher-cli --install 1.12.2 \
  --game-root build/real-legacyfabric/game \
  --cache build/real-legacyfabric/cache \
  --java-root build/real-legacyfabric/java \
  --reuse-root "$ROOT/build/worktrees/ticket-14/build/legacy/game" \
  --system-java "$ROOT/build/worktrees/ticket-14/build/legacy/java/jre-legacy-linux" \
  --source official --loader legacyfabric:0.20.1
```

输出（`build/real-legacyfabric/install.log`）：

```
  依赖库：35 项 · 39.2 MB · 可复用 35
  资源对象：1290 项 · 123.4 MB · 可复用 1290
  Legacy Fabric 依赖库：10 项 · 1.8 MB · 可复用 0
  Legacy Fabric Loader：1 项 · 0 B · 可复用 0
  加载器描述：1 项 · 4.2 KB · 可复用 0
安装完成：1341 个文件（下载 12、复用 1329）· 总计 181.7 MB · 下载 9.3 MB · 用时 49.4 s
实际来源：官方源 11 个，复用 1329 个
版本目录：.../versions/fabric-loader-0.20.1-1.12.2
加载器：Legacy Fabric 0.20.1（配置 fabric-loader-0.20.1-1.12.2，12 个文件）
Java：1.8.0_202（.../jre-legacy-linux，来源：复用）
```

- 原版 1.12.2 的 1329 个文件全部只读复用，原版版本目录未被改写；新增 11 个加载器依赖
  与 1 个启动器本地写入的层描述（12 个文件）。
- 合入 `60961e59`（锁定来源/续传）后用最终二进制再次复跑同一安装（新的
  `DownloadFetch`/`DownloadResume` 契约）：`1341 个文件（下载 1、复用 1340）· 下载 0 B ·
  用时 93.7 s`，`实际来源：复用 1340 个`；层描述与版本目录不变，`--verify` 仍通过。
  用时主要是官方 Meta 与 Maven 元数据取数（含 `maven.legacyfabric.net` 的 302 跳转）。
  期间一次中间二进制重装时，该 302 跳转超过 30 s 取数守护导致
  `HTTP 302：Operation canceled`，安装未写入或破坏任何文件；重试成功并全部复用。
- 原版 1.12.2 的旧 LWJGL 2 条目（`2.9.4-nightly-20150209`）在合并启动元数据时被
  Legacy Fabric 的同族条目（`2.9.4+legacyfabric.18`）替换；`a:b:1` 等无关依赖保留。
- 说明写明：加载器工件仍是 `net.fabricmc:fabric-loader:0.20.1`（Legacy Fabric 官方发行），
  映射与 LWJGL 2 兼容库来自 `net.legacyfabric:intermediary:1.12.2` / Legacy Fabric 官方
  Maven，没有使用现代 Fabric 的 `net.fabricmc:intermediary`，也没有回落到 `meta.fabricmc.net`；
  Legacy Fabric API 是前置库，不随加载器安装。

```sh
./build/cli/launcher-cli --verify 1.12.2 \
  --game-root build/real-legacyfabric/game \
  --version-dir build/real-legacyfabric/game/versions/fabric-loader-0.20.1-1.12.2 \
  --java "$ROOT/build/worktrees/ticket-14/build/legacy/java/jre-legacy-linux/bin/java"
```

输出（`build/real-legacyfabric/verify.log`）：

```
安装目录：1341 个文件 · 181.7 MB
版本：1.12.2 · Java：1.8.0_202
游戏运行架构：x86_64（原生）
  提示：旧版启动参数：启动器补齐 classpath、原生库路径与资源目录。
  提示：安装包含 Legacy Fabric 0.20.1（配置 fabric-loader-0.20.1-1.12.2）
校验通过：客户端、依赖库、资源与日志配置与版本描述一致。
```

## 真实启动（Xvfb :89）

`build/real-legacyfabric/run-xvfb89.sh` 在同一次调用内启动 Xvfb `:89`、运行
`launcher-cli --launch 1.12.2 --version-dir ... --java <Java 8> --instance ... --player Steve --wait 80 --width 1024 --height 600`，
等待游戏日志出现纹理图集后抓窗口并点击。命令：

```sh
DISPLAY=:89 LIBGL_ALWAYS_SOFTWARE=1 ALSOFT_DRIVERS=null \
./build/cli/launcher-cli --launch 1.12.2 \
  --game-root build/real-legacyfabric/game \
  --version-dir build/real-legacyfabric/game/versions/fabric-loader-0.20.1-1.12.2 \
  --instance build/real-legacyfabric/instance \
  --java "$ROOT/build/worktrees/ticket-14/build/legacy/java/jre-legacy-linux/bin/java" \
  --player Steve --wait 80 --width 1024 --height 600
```

启动器输出（`build/real-legacyfabric/evidence/launch.log`）：

```
[0.0] 准备中：正在准备启动参数
[0.2] 启动中：游戏进程已创建，等待运行信号
游戏运行架构：x86_64（原生）
[7.9] 运行中：游戏已启动
游戏进程 PID：22
内存：启动器 6.9 MB · 游戏 496.4 MB
等待 80 秒结束，停止游戏进程。
[88.1] 已退出：游戏已退出（代码 143）
```

实际命令行要点（完整命令行见启动器日志）：

- 主类 `net.fabricmc.loader.impl.launch.knot.KnotClient`；
- 旧版启动路径：`-Djava.library.path=.../instance/.launcher/natives/fabric-loader-0.20.1-1.12.2-x86_64`、
  `-Dminecraft.launcher.brand=local-launcher`、`-Dminecraft.launcher.version=0.1`、`-cp <classpath>`；
- classpath 含原版 `versions/1.12.2/1.12.2.jar`、`fabric-loader-0.20.1.jar`、
  `intermediary-1.12.2.jar`、`lwjgl-2.9.4+legacyfabric.18.jar` 与
  `lwjgl_util-2.9.4+legacyfabric.18.jar`；**不含**原版 `lwjgl-2.9.4-nightly-20150209.jar`，
  也不含被解压到 natives 的 `lwjgl-platform-2.9.4+legacyfabric.18-natives-linux.jar`；
- 游戏参数：`--username Steve --version fabric-loader-0.20.1-1.12.2 --gameDir .../instance
  --assetsDir .../game/assets --assetIndex 1.12 --uuid … --accessToken 0 --userType legacy
  --versionType release --width 1024 --height 600`。

游戏日志 `build/real-legacyfabric/instance/logs/latest.log` 原文：

```
[13:01:27] [main/INFO]: Loading Minecraft 1.12.2 with Fabric Loader 0.20.1
[13:01:28] [main/INFO]: Loading 4 mods:
	- fabricloader 0.20.1
	   \-- mixinextras 0.5.5
	- java 8
	- minecraft 1.12.2
[13:01:28] [main/INFO]: SpongePowered MIXIN Subsystem Version=0.8.7 Source=.../sponge-mixin-0.17.5+mixin.0.8.7.jar Service=Knot/Fabric Env=CLIENT
[13:01:31] [main/INFO]: Setting user: Steve
[13:01:34] [main/INFO]: LWJGL Version: 2.9.4+legacyfabric.17
[13:01:36] [main/INFO]: Reloading ResourceManager: Default
[13:01:40] [Sound Library Loader/INFO]: Sound engine started
[13:01:44] [main/INFO]: Created: 1024x512 textures-atlas
```

- `LWJGL Version: 2.9.4+legacyfabric.17` 与 classpath 上 `lwjgl-2.9.4+legacyfabric.18.jar`
  的 manifest `Implementation-Version: 2.9.4+legacyfabric.18` 说明实际加载的是 Legacy
  Fabric 的 LWJGL 2 兼容构建（jar 内常量报告 `.17`），不是原版 1.12.2 的 `2.9.4`。
- 窗口：`WM_NAME = "Minecraft 1.12.2"`，几何 `1024x600+128+212`（Xvfb 无窗口管理器，
  无 `_NET_WM_PID`/`WM_STATE`）；按窗口标题定位后只用 `import -window <id>` 抓目标窗口
  （`build/real-legacyfabric/evidence/window-main.xprop`）。
- 主菜单截图左下角显示 `Minecraft 1.12.2/Fabric`，即 Legacy Fabric 生效：

  ![Minecraft 1.12.2 + Legacy Fabric 主菜单](minecraft-1.12.2-legacyfabric-main-menu.png)

- 交互验证：用 python-xlib XTest 在窗口局部坐标 `(512, 265)`（根坐标 `(640, 477)`）
  点击「Singleplayer」，画面切到「Select World」界面（`Play Selected World` /
  `Create New World` / `Edit` / `Delete` / `Re-Create` / `Cancel`），证明主菜单可交互：

  ![点击 Singleplayer 后的选择世界界面](minecraft-1.12.2-legacyfabric-singleplayer.png)

- 非致命项：离线身份出现 `Could not authorize you against Realms server`（预期）；
  `Narrator` 因缺 `fliteWrapper` 不可用（预期）；游戏由启动器在 `--wait 80` 后停止
  （退出码 143），未人工关闭窗口。

## 来源锁定与恢复（复用 09/10 契约）

加载器元数据（Meta 列表、构建信息、profile 与官方 Maven 的 `.sha1`）经
`policyLoaderFetch` / `downloadMetadata` 取数；`legacyfabric.net` 归类为「Legacy Fabric
加载器元数据」。锁定 BMCLAPI 时，这些请求在发出任何官方请求前被拦下并给出 gated
说明与「重试 / 仅为元数据临时改用官方源（需明确授权）」；只有玩家授权（命令行
`--allow-metadata-source-switch` 或预览/安装界面的授权入口）后才向发布方请求。
`Legacy Fabric Loader` / `Legacy Fabric 依赖库` 在 `sourceProvidesCategory` 中声明为
仅官方源：锁定 BMCLAPI 时依赖文件暂停、保留已校验文件，玩家可用重试、经 SHA1/大小
校验的本地补件或仅为单个文件临时换源恢复，其余文件与之后安装继续遵守锁定。
`tst_legacyfabric` 的锁定用例验证：gated 时不发任何请求、授权后成功取数、锁定且未
授权时依赖全部暂停且不请求官方 Maven（与 `tst_download` 的 09/10 用例共用契约）。

## 统一入口的三种情况

| 情况 | 自动化入口 | 本次结果 |
| --- | --- | --- |
| 受支持（1.12.2 + Legacy Fabric 0.20.1） | `loadLoaderCatalog` / `buildLoaderPlan` / `installVersion` / `previewVersion` / `checkLocalGame` / `GameLauncher`，以及版本浏览器与 `--loader legacyfabric` | 安装、校验、启动、点击主菜单实测通过；见上 |
| 不支持（如 1.20.1） | `loadLoaderCatalog` 与版本浏览器 | 官方 Meta 返回 HTTP 400 + `[]`；错误说明「Legacy Fabric 没有适用于 Minecraft 1.20.1 的发行版（Legacy Fabric Meta 未收录该游戏版本）」；界面保留原游戏版本与原版安装能力，不显示 Legacy Fabric 选项，不回落现代 Fabric |
| 缺失依赖 | `buildLoaderPlan` / `installVersion` / `previewVersion` / `checkLocalGame` / `GameLauncher` | 缺少官方 `.sha1`、构建信息或 profile 时在写入任何加载器文件前失败；下载失败时保留已安装原版、不写层描述、不报告加载器已安装，恢复后重试继续用玩家选定的 0.20.1；缺少 `fabric-loader`/`intermediary` 文件时就绪检查与启动明确报缺 |

失败保护与实例隔离由 `tst_legacyfabric` 覆盖：加载器下载失败后原版客户端与版本描述仍在、
版本目录仍指向原版且不出现层描述；补齐后重试只补缺失项；加载器层安装成功后原版与
Legacy Fabric 两个实例各自拥有 `saves/`、`mods/`、`config/`，删除一个后另一个仍可用。

## 自动化测试

`tst_legacyfabric`（23 项，`tests/fixtures/legacyfabric/` 为 2026-12-22 录制的真实
Meta/Maven 响应）：发行版 76 条/推荐 0.20.1/Java 8、404 与 400 不支持原因、空列表、
取数失败与缓存回落、真实 profile 的 11 个依赖与来源、5 个 `.sha1` 校验值、
LWJGL classifier 选择、可复用统计、默认/显式构建、错误父版本/主类/加载器/映射/
非官方 Maven/缺 SHA1 被拒、现代 Fabric 映射被拒、层继承与同族替换、Legacy Fabric
识别且现代 Fabric 控制组仍识别为 Fabric Loader、BMCLAPI 只解析到官方发布方、
锁定 BMCLAPI 时元数据 gated 且零请求/授权后可用、锁定 BMCLAPI 时依赖全部暂停且
零请求、安装与第二次零下载、下载失败保留原版与重试、就绪证据与缺库失败、启动
主类/旧参数/类路径/natives、预览与实例隔离。

`tst_home` 新增两项：版本浏览器选择 1.12.2 与 Legacy Fabric 0.20.1 的预览、确认与
取消（取消不写入文件）；没有适用发行版时保留选择且原版仍可安装；有发行版但配置取不到
时预览说明原因、保留已选构建并禁用安装（不把原版成功当成 Legacy Fabric 成功）。

`tst_layers` 按新的「加载器层排在前、同族依赖由外层替换」核对合并；`tst_gameruntime`、
`tst_forge`、`tst_quilt`、`tst_fabric` 因 `gameruntime`/`loader` 接线调整补上 `legacy.cpp`
与 Legacy Fabric 适配器的链接；`scripts/check.sh` 增加 `legacyfabric` 套件。

## 边界与待验证

- 实机只验证了 Linux AMD64、Minecraft 1.12.2、Legacy Fabric（Fabric Loader 0.20.1）这一组；
  1.12.2 之外的历史版本（1.13.2、1.11.2、1.8.9、1.7.10 等，以及快照/愚人节版本）只通过
  发行版列表与 profile 解析规则覆盖，未实机启动，保持待验证。
- 没有安装 Legacy Fabric API，也没有加载第三方模组；本次证明 Legacy Fabric 加载器与
  Legacy 映射生效（Fabric Loader 日志、`Minecraft 1.12.2/Fabric`、LWJGL 兼容构建、
  旧版启动参数与资源布局），不证明具体模组可用。
- 没有验证 Windows、macOS、ARM64 原生或转译组合；也没有验证真实桌面窗口管理器下的
  焦点/位置（Xvfb 无窗口管理器）。
- 首次启动的 Fabric 重映射（`Fabric is preparing JARs on first launch`）会让主菜单出现
  变慢；本次在重映射后的启动上取证据（7.9 s 取得运行信号，约 17 s 后进入可交互主菜单），
  并在截图前等到纹理图集完成再留 15 s；若在机器繁忙时过早抓图仍可能停在 Mojang 启动
  画面。
- `maven.legacyfabric.net` 由官方 302 跳转到 `repo.legacyfabric.net`，偶发慢于 30 s 取数
  守护；一次重装因此失败且未写入任何文件，重试后全部复用。该重定向路径是官方发布方
  行为，启动器不改写为镜像地址。
- 未使用「现代 Fabric」的 Meta 或 `net.fabricmc:intermediary` 作为替代；安装器在构建信息、
  profile 或依赖里发现现代 Fabric 映射会直接拒绝。

## 复现

```sh
cd /path/to/minecraft-launcher/build/worktrees/ticket-25
qmake6 -o build/cli/Makefile tools/cli.pro && make -C build/cli -j1
# 1) 安装（见上）→ 2) 校验（见上）→ 3) Xvfb :89 启动与点击
bash build/real-legacyfabric/run-xvfb89.sh
# 证据与日志在 build/real-legacyfabric/evidence/、instance/logs/
```

- `17d25d0` 实现 Legacy Fabric 适配器、共享接线与测试。
- `87c0260` 合并 `a87a4036`（工单 14、Forge、Fabric 证据）。
- `9a4687e` 记录 1.12.2 实机证据，并把官方 Meta 的 HTTP 400 + `[]` 识别为无适用发行版。
- `4e11b78` 合并 `d6e50dd`（OptiFine 27、实验版导入 13、窗口生命周期）。
- `99ccd5d` 合并 `60961e59`（锁定来源/续传），复用 `policyLoaderFetch` /
  `downloadMetadata` 与新的 `DownloadFetch` 契约。
- 证据文档、截图与本记录随其后的文档提交入库；最终 HEAD SHA 在回报中给出。
