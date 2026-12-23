# 工单 29 · Forge 与 Fabric 双实例隔离证据

**结论截至 2026-12-22。** 在 Linux AMD64 上用真实 Minecraft 1.20.1、Forge 47.4.32 与 Fabric Loader 0.20.1 建立两套独立实例：用真实 `local-launcher` 首页分别启动，两套都进入可交互的标题界面，并各自加载自己的标记模组、配置、测试世界目录与日志；修改或删除其中一套（删除在可丢弃副本上进行）后，另一套的文件指纹、共享游戏文件与 Java 不变，且保留的实例能在**没有网络接口**的命名空间中从首页再次进入主菜单。真实产物全部在已忽略的 `build/worktrees/ticket-29/build/t29-real/`，仓库只保留本文与截图。

## 环境与隔离

- Linux AMD64（`7.3.9-1-cachyos` 内核，Qt 6.12.1），无 Windows/macOS/ARM64 设备参与。
- 游戏根 `build/worktrees/ticket-29/build/t29-real/game`：Minecraft 1.20.1 + `1.20.1-forge-47.4.32` + `fabric-loader-0.20.1-1.20.1`，校验后 3742 个文件 / 797.3 MB（`launcher-cli --verify` 两个版本均「校验通过」，并分别提示安装包含 Forge 47.4.32 / Fabric Loader 0.20.1）。
- 只读复用已有安装：基础文件用硬链接来自工单 22 的 `build/ticket22-real/game` 与工单 20 的 `build/worktrees/ticket-20/build/fabric-test/game`（原目录不写入）；随后由本分支 `launcher-cli` 的 `installVersion` 重新核对/物化。Fabric 安装输出 `3641 个文件（下载 0、复用 3641）`；Forge 用官方安装器重新安装（见下）。
- 实例数据与应用设置全部指向本作业私有目录：`HOME=t29-real/home`、`XDG_DATA_HOME=t29-real/data`（`data/Local Launcher/instances.json`）、`XDG_CONFIG_HOME=t29-real/config`、`XDG_CACHE_HOME=t29-real/cachehome`；未读写用户真实实例、系统 Java 或桌面设置。
- 显示：工单 17 验证过的私有 Xvfb 二进制 `build/worktrees/ticket-17-validation/build/xvfb/start-xvfb.sh :86 -screen 0 1280x1024x24 -nolisten tcp`（Mesa/llvmpipe，`QT_QPA_PLATFORM=xcb`，`-u WAYLAND_DISPLAY`）；每次捕获在独立 `:86` 上启动自己的 Xvfb、启动器与游戏，结束后只回收本作业的 PID，不占用共享桌面显示。`/tmp` 与进程名空间由执行环境隔离，未发现其他 Xvfb。
- 最终集成：根集成点 `60961e5`（含 OptiFine、旧版、锁定来源、恢复、窗口验证等）合入为 `5b81e1f`，`76516d8`（仅改 `tests/tst_home.cpp` 的模态对话框应答）合入为 `b0dc5bb`，最终根集成点 `d33396e`（LiteLoader）合入为 `98584d2`（本分支最终提交 `98584d2`，其后仅追加文档记录）。真实启动截图与离线运行都在**合并后**的 `local-launcher`/`launcher-cli` 上重新采集：正常启动为 `evidence/home-merged-*.png`、`game-window-merged-*.png`；最终二进制上的断网启动为 `game-window-offline-*-final.png`；首页新增「下载源」行后窗口为 898×1024，启动按钮坐标改为 `(792,976)`，引导 Continue 仍为 `(637,713)`。两个版本在最终合并后的 CLI 上 `--verify` 均通过。
- 两个实例与共享 Java：
  - 共享 Java：`build/real-test/java/java-runtime-gamma-linux/bin/java`（Mojang Java 17.0.21.1，SHA1 `ebe76df3d21ca37534d2e18f6b3d7d7c088ea2c9`），两套实例 `javaExecutable` 相同，启动与首页检查都复用它。
  - Forge 安装器使用的 Java：`build/ticket22-real/java/jdk-17.0.21.1+2/bin/java`（Temurin 17，自带经典 zlib；SHA1 `7eb07f0056a12d921afdd841a98047f202ff58e2`），只用于官方安装器（工单 22 已记录 zlib-ng 运行时会令安装器校验失败）。

## 安装两套加载器（共享同一游戏根）

```sh
cd build/worktrees/ticket-29
T29=$PWD/build/t29-real

# Fabric 0.20.1：从工单 20 的已安装层只读复用（联网取官方 meta 核对发行版）
./build/cli/launcher-cli --install 1.20.1 --loader fabric:0.20.1 \
  --game-root $T29/game --cache $T29/cache \
  --reuse-root /path/to/minecraft-launcher/build/worktrees/ticket-20/build/fabric-test/game \
  --java-root /path/to/minecraft-launcher/build/real-test/java
# → 安装完成：3641 个文件（下载 0、复用 3641）· 用时 11.3 s
#   加载器：Fabric Loader 0.20.1（配置 fabric-loader-0.20.1-1.20.1，9 个文件）

# Forge 47.4.32：原版文件复用 ticket-22；官方安装器在隔离暂存目录真实运行
./build/cli/launcher-cli --install 1.20.1 --loader forge:47.4.32 \
  --game-root $T29/game --cache $T29/cache \
  --reuse-root /path/to/minecraft-launcher/build/ticket22-real/game \
  --java-root /path/to/minecraft-launcher/build/real-test/java \
  --system-java /path/to/minecraft-launcher/build/ticket22-real/java/jdk-17.0.21.1+2/bin/java
# → 安装完成：3633 个文件（下载 0、复用 3632）· 用时 63.4 s
#   加载器：Forge 47.4.32（配置 1.20.1-forge-47.4.32，1 个文件）
#   实际来源：复用 3632 个；官方安装器退出码 0，Forge 1.20.1-47.4.32 已安装
```

原始输出：`t29-real/install-fabric.log`、`t29-real/install-forge.log`。官方安装器 jar 已在 `game/.launcher/cache`（来自工单 22 的缓存）并通过 `.sha1` 核对，所以「下载 0」指未重复下载原版和安装器 jar；安装器仍真实执行并在 63.4 s 内下载其处理器依赖，随后由启动器核对产物并发布。最终 `--verify`：

```
校验 /.../t29-real/game/versions/1.20.1-forge-47.4.32（Java：.../jdk-17.0.21.1+2/bin/java）
安装目录：3742 个文件 · 797.3 MB
版本：1.20.1 · Java：17.0.21.1
游戏运行架构：x86_64（原生）
  提示：安装包含 Forge 47.4.32（配置 1.20.1-forge-47.4.32）
校验通过：客户端、依赖库、资源与日志配置与版本描述一致。
```

同样的 Forge 启动验证对 Mojang 运行时也通过（`--verify 1.20.1-forge-47.4.32 --java .../java-runtime-gamma-linux/bin/java`）。

> 联调中发现并修复：Forge 47.4.32 的版本描述写出空 `logging: {}`，合并时覆盖了原版的 `logging.client.file`，导致 `--verify` 报「日志配置文件名无效」、首页也会拒绝 Forge 实例。`mcmeta::mergeLayer` 现在忽略空/null 的 `logging`，保留原版日志配置；`detectLoader` 现在从 `net.minecraftforge:fmlloader`/`forge` 识别 `Forge 47.4.32`（此前 Forge 实例在首页与实例名里显示成原版）。对应回归在 `tests/tst_isolation.cpp`。

## 两套新实例与各自专属内容

通过公开的 `InstanceStore` 应用接口（`t29-real/harness/instances-tool`，只调用 `create/select/remove/list`，不直接改 `instances.json`）建立：

| 实例 | id | 版本目录 | 实例专属内容 |
| --- | --- | --- | --- |
| Forge 创造 | `1-20-1-forge` | `game/versions/1.20.1-forge-47.4.32` | `mods/t29forgemarker-1.0.0.jar`（真实 Forge `@Mod` 模组）、`mods/forge-extra.txt`、`config/t29forge.toml`、`saves/T29ForgeWorld/level.dat` |
| Fabric 生存 | `1-20-1-fabric` | `game/versions/fabric-loader-0.20.1-1.20.1` | `mods/t29fabricmarker-1.0.0.jar`（`fabric.mod.json` 模组）、`mods/fabric-extra.txt`、`config/t29fabric.toml`、`saves/T29FabricWorld/level.dat` |

两套实例记录同一 `gameRoot` 与同一共享 Java，实例目录内没有 `assets/`、`libraries/`、`versions/` 副本；Forge 实例不含 Fabric 模组/配置/世界，Fabric 实例也不含 Forge 的。测试世界是带标记文件的存档目录，用来证明跨实例不可见；未生成可进入的 Realms/单人世界。

## 真实首页与游戏启动（Xvfb :86）

每一步都启动真实 `local-launcher`（与用户相同的 `main.cpp` 接线），通过 XTEST 点击首页「启动游戏」；首页由 `instances.json` 恢复上次选择，再按所选实例检查并启动。`XDG_*`/`HOME` 全部为上述私有目录。

```sh
T29=build/worktrees/ticket-29/build/t29-real
start-xvfb :86 -screen 0 1280x1024x24 -nolisten tcp
DISPLAY=:86 QT_QPA_PLATFORM=xcb HOME=$T29/home XDG_DATA_HOME=$T29/data \
  XDG_CONFIG_HOME=$T29/config XDG_CACHE_HOME=$T29/cachehome LIBGL_ALWAYS_SOFTWARE=1 \
  ./build/app/local-launcher
# 首页就绪后点击 (792,882) 启动；首次引导点击 (637,713) Continue；截取 854x480 游戏窗口
```

### Fabric 实例（首次）

- 首页（`home-fabric1.png`）：徽标「文件检查通过」，标题区 `Minecraft 1.20.1 · Fabric Loader 0.20.1 · Java 17.0.21.1 (x86_64)`；实例下拉为 `Fabric 生存 · 1.20.1`，Java 显示「跟随检查结果 · 上次使用 Java 17.0.21.1（x86_64，启动器管理）」。
- 游戏日志 `data/Local Launcher/instances/1-20-1-fabric/logs/latest.log`：

  ```
  [11:18:41] [main/INFO]: Loading Minecraft 1.20.1 with Fabric Loader 0.20.1
  [11:18:41] [main/INFO]: Loading 5 mods:
  ...
  - t29fabricmarker 1.0.0
  [11:19:17] [Render thread/INFO]: Setting user: Player
  [11:19:21] [Render thread/INFO]: Reloading ResourceManager: vanilla
  ```

- 启动命令行（`/proc/<game pid>/cmdline`，`cmdline-fabric2.txt`）：主类 `net.fabricmc.loader.impl.launch.knot.KnotClient`，`--version fabric-loader-0.20.1-1.20.1`，`--gameDir .../instances/1-20-1-fabric`；classpath 含 `game/versions/1.20.1/1.20.1.jar` 与 `game/libraries/net/fabricmc/fabric-loader/0.20.1/fabric-loader-0.20.1.jar`。
- 游戏在 Fabric 实例目录写入 `.fabric/remappedJars`、`.fabric/processedMods`、`logs/`、`resourcepacks/`、`.launcher/natives/fabric-loader-0.20.1-1.20.1-x86_64/`；Forge 实例目录未被写入。
- 主菜单（`game-window-fabric2.png`，左下 `Minecraft 1.20.1/Fabric (Modded)`，Singleplayer / Multiplayer / Realms / Options / Quit Game）：

  ![Minecraft 1.20.1 + Fabric Loader 0.20.1 主菜单](forge-fabric-isolation-fabric-main-menu.png)

### Forge 实例（首次）

- 首页（`home-forge2.png`）：徽标「文件检查通过」，标题区 `Minecraft 1.20.1 · Forge 47.4.32 · Java 17.0.21.1 (x86_64)`；实例下拉 `Forge 创造 · 1.20.1`，提示行写明 `1.20.1-forge-47.4.32`。
- 游戏日志 `data/Local Launcher/instances/1-20-1-forge/logs/latest.log`：

  ```
  [11:34:24] [main/INFO]: Found mod file t29forgemarker-1.0.0.jar of type MOD with provider {mods folder locator at .../instances/1-20-1-forge/mods}
  [11:34:31] [main/INFO]: Launching target 'forgeclient' with arguments [--version, 1.20.1-forge-47.4.32, --gameDir, .../instances/1-20-1-forge, --assetsDir, .../t29-real/game/assets, ...]
  [11:34:56] [Render thread/INFO]: Setting user: Player
  [11:35:00] [modloading-worker-0/INFO]: Forge mod loading, version 47.4.32, for MC 1.20.1 with MCP 20230612.114412
  [11:35:00] [modloading-worker-0/INFO]: MinecraftForge v47.4.32 Initialized
  [11:35:19] [Render thread/INFO]: Sound engine started
  ```

- 启动命令行（`cmdline-forge2.txt`）：主类 `cpw.mods.bootstraplauncher.BootstrapLauncher`，`-DlibraryDirectory=.../t29-real/game/libraries`，`--launchTarget forgeclient`，`--version 1.20.1-forge-47.4.32`，`--gameDir .../instances/1-20-1-forge`；classpath 含 `fmlloader-1.20.1-47.4.32.jar`、`bootstraplauncher-1.1.2.jar` 等，**不含** `versions/1.20.1/1.20.1.jar`。
- Forge 在实例目录写入游戏自己的 `config/fml.toml`、`config/forge-client.toml` 与日志；没有写进 Fabric 实例。
- 主菜单（`game-window-forge2.png`，左下 `Forge 47.4.32 / Minecraft 1.20.1 / MCP 20230612.114412 / 3 mods loaded`，含 Mods 按钮）：

  ![Minecraft 1.20.1 + Forge 47.4.32 主菜单](forge-fabric-isolation-forge-main-menu.png)

- 非致命项：离线身份下 Realms 授权失败、Narrator 缺少 `flite` 动态库，与工单 18/22 记录一致。

## 修改一套，比对另一套

修改 Forge 实例：新增 `mods/forge-modified.txt`，改写 `config/t29forge.toml` 与 `saves/T29ForgeWorld/level.dat`，新增 `saves/T29ForgeWorld/region.mca`。

- Fabric 实例 `mods/config/saves` 的内容指纹（逐文件 SHA1 列表再取 SHA1）：修改前 `b81a8852727395287cc1cb91c225d7eef1773811`，修改后仍为 `b81a8852727395287cc1cb91c225d7eef1773811`；逐文件 `diff` 为空（`fabric-files-before-modify.txt` / `fabric-files-after-modify.txt`）。
- 共享游戏根（`versions/libraries/assets` 的路径+大小清单指纹）：`989dbda749ef04b60166e0367f10305fe216bb3f` 前后一致。
- 重新打开 Fabric：真实 `local-launcher` 首页恢复 `Fabric 生存`，检查通过后再次进入主菜单（`fabric2-run.out`、`game-window-fabric2.png`）；日志仍是 `Loading Minecraft 1.20.1 with Fabric Loader 0.20.1`、`Loading 5 mods`、`t29fabricmarker 1.0.0`。Forge 的修改与新增文件没有被带到 Fabric 实例。
- 修改后的 Forge 实例指纹：`0665a3cc086acabb8a1231c6e1da1e297aefab60`；其 `config/fml.toml`、`config/forge-client.toml` 与标记模组仍在。

## 删除方向一：删除 Forge 副本

用 `InstanceStore` 从原实例复制出可丢弃副本：`Forge 副本`（`1-20-1-forge-2`）、`Fabric 副本`（`1-20-1-fabric-2`）。只删除副本，原实例 `Forge 创造`、`Fabric 生存` 不动。

```sh
instances-tool duplicate "Forge 副本" 1-20-1-forge   # 1-20-1-forge-2
instances-tool duplicate "Fabric 副本" 1-20-1-fabric # 1-20-1-fabric-2
instances-tool select 1-20-1-fabric
instances-tool delete 1-20-1-forge-2
```

- `instances/1-20-1-forge-2` 目录已删除；`1-20-1-fabric-2`（Fabric 副本）、`1-20-1-forge`、`1-20-1-fabric` 目录与内容仍在（`instances-after-forge-delete.txt`）。
- 共享游戏根指纹仍为 `989dbda749ef04b60166e0367f10305fe216bb3f`；共享 Java 文件 SHA1 仍为 `ebe76df3d21ca37534d2e18f6b3d7d7c088ea2c9`；两个版本 `--verify` 都「校验通过」。
- **断网启动**：`unshare -rn` 新建只有 `lo` 且零收发的网络命名空间（`netns-fabric.txt`：`/proc/net/dev` 仅有 `lo: 0 0 0 0 ...`，`/proc/net/route` 为空），在同一命名空间内启动 Xvfb :86、真实 `local-launcher` 与游戏。首页检查通过并点击启动，Fabric 实例进入主菜单（`game-window-offline-fabric.png`）；日志仍为 `Loading Minecraft 1.20.1 with Fabric Loader 0.20.1`、`Loading 5 mods`、`t29fabricmarker 1.0.0`。首页未配置任何网络取数/下载实现也能就绪并启动。

  ![断网命名空间中从首页启动的 Fabric 实例](forge-fabric-isolation-fabric-offline.png)

## 删除方向二：删除 Fabric 副本

```sh
instances-tool select 1-20-1-forge
instances-tool delete 1-20-1-fabric-2
```

- `instances/1-20-1-fabric-2` 目录已删除；`1-20-1-forge` 与 `1-20-1-fabric` 仍在（`instances-after-both-deletes.txt`）。
- 共享指纹仍为 `989dbda749ef04b60166e0367f10305fe216bb3f`，Java SHA1 不变，两个版本 `--verify` 仍通过。
- 保留的原实例内容指纹不变：Fabric `b81a8852727395287cc1cb91c225d7eef1773811`，Forge `0665a3cc086acabb8a1231c6e1da1e297aefab60`（`snapshot-after-delete.txt`）。
- **断网启动**：同样在只有 `lo`、无路由的 `unshare -rn` 命名空间（`netns-forge.txt`）中从真实首页启动保留的 Forge 实例。Forge 的版本检查得到 `java.net.ConnectException: 网络不可达`（非致命，日志原文见 `instances/1-20-1-forge/logs/latest.log`），游戏仍到达 `Sound engine started` 并进入主菜单（`game-window-offline-forge.png`，左下 `Forge 47.4.32 / Minecraft 1.20.1 / 3 mods loaded`）；日志仍记录 `t29forgemarker-1.0.0.jar` 来自 Forge 实例的 `mods`，`--gameDir` 指向 Forge 实例。

  ![断网命名空间中从首页启动的 Forge 实例](forge-fabric-isolation-forge-offline.png)

## 可重复回归

- `tests/tst_isolation.cpp`（`tst_isolation`，5 项 = 3 个用例 + 初始化/收尾）：不联网，使用受控的官方响应夹具（含 `tests/fixtures/forge/` 的元数据/推荐构建）与受控 Forge 安装器。
  - `installsForgeAndFabricIntoOneSharedGameRoot`：从空游戏根安装 Fabric 与 Forge；第二次只下载 Forge 安装器，原版文件/资源/Java 复用；Forge 安装器收到检查通过的 Java、只在隔离暂存目录写产物；合并后 Forge 空 `logging` 不覆盖原版日志配置；两套都通过 `checkLocalGame` 并报告 Forge 47.4.32 / Fabric 0.20.1；两套实例的专属内容、共享路径与 Java 正确。
  - `modifyOneAndDeleteDuplicatesInBothDirections`：修改 Forge 后 Fabric 文件指纹与共享指纹不变；在 Forge/Fabric 可丢弃副本上分别删除，原实例与共享内容/Java 保持，剩余加载器仍可检查就绪。
  - `homeSelectsAndLaunchesEachInstanceWithItsOwnLoader`：真实 `Home` 控件恢复/切换两套实例并启动，核对标题区加载器、主类、`--version`、`--gameDir` 与 classpath（Forge 不含原版 jar、Fabric 含原版 jar 与加载器 jar）；修改 Forge 后再次从首页启动 Fabric；删除副本后保留的 Fabric、Forge 实例在**没有取数/下载实现**的首页路径下启动，并断言取数/下载计数不变。
- `tests/tst_home.cpp` 新增 `installEntryInstallsForgeThroughHome`：首页加载器下拉框列出 Forge 47.4.32，预览/确认说明 Forge 官方安装器、Java 17 与经典 zlib，确认后安装器收到检查通过的 Java、只在暂存目录写产物并发布，首页自动检查、显示 `Forge 47.4.32` 并建立 Forge 实例（`tst_home` 50 项）。
- 既有相关回归：`tst_forge` 24、`tst_instances` 14、`tst_fabric`、`tst_quilt` 22、`tst_install` 26、`tst_layers` 8 等；`JOBS=1 scripts/check.sh` 全量结果见下节。

## 全量检查

```sh
JOBS=1 scripts/check.sh
```

结果见 `build/worktrees/ticket-29/build/t29-real/check-final3.log`（合入最终根集成点 `d33396e` 后）：**22 个套件、480 项通过、0 失败，另有 1 项真实材料用例按设计默认跳过（`tst_importzip` 的 `LAUNCHER_REAL_*`）**。

```
readiness 37 · gameruntime 21 · catalog 15 · launch 23 · download 47 · java 22
install 37 · zip 11 · accounts 8 · auth 24 · window 13 · instances 14 · import 13
importzip 16（1 项真实材料默认跳过）· layers 8 · quilt 22 · fabric 22
liteloader 18 · forge 24 · optifine 22 · home 58 · isolation 5
```

> 联调中发现并修复的测试问题：`tst_isolation` 的受控取数/下载回调被并发下载线程同时写入调用记录列表，造成堆损坏（偶尔 `double free` 或挂起）。记录列表现在由互斥量保护，连续 8 次运行与完整 22 套件检查均稳定通过；`tests/isolation.pro` 也修正了被误删的续行，恢复 `RESOURCES += ../assets/art.qrc`。

## 限制与未覆盖

- 只验证 Linux AMD64、Minecraft 1.20.1、Forge 47.4.32、Fabric Loader 0.20.1，软件渲染（llvmpipe）与离线身份 `Player`；Windows/macOS/ARM64、其他加载器与其他游戏版本仍待验证。
- 两个标记模组只用于证明「运行时从各自实例的 `mods/` 发现并加载模块」；未安装真实玩法模组或 Fabric API，未进入单人世界，只到主菜单（含首次引导点击 Continue）。测试世界是带标记文件的 `saves/<名称>/level.dat` 目录，不是实际生成的世界。
- 真实验收里两套实例的创建、副本复制与删除通过公开 `InstanceStore` 接口（`instances-tool`）完成；真实首页负责恢复/检查/启动实例。首页「新建实例 / 删除实例」按钮流程由 `tst_home` 覆盖，Forge 的首页安装流程由 `tst_home` 的受控安装器覆盖；真实 Forge 安装器（Temurin 17、63.4 s）通过 `launcher-cli --loader forge:47.4.32` 走同一 `installVersion` 路径完成，没有在真实首页里用真实网络重复点一次 Forge 安装。
- 真实验收中切换实例通过「每次只让一个实例被选中并由首页恢复」完成；在同一首页窗口内点下拉框切换两套实例由 `tst_isolation` 覆盖。
- 断网启动使用私有网络命名空间（`unshare -rn`），未改动宿主机网络、防火墙或用户的网络连接；Forge 仍会在启动时尝试版本检查并记录网络不可达。
- Xvfb 无窗口管理器；合并后首页窗口为 898×1024、游戏窗口为 854×480，坐标点击依赖该固定布局。首次启动引导点击坐标与工单 17/22 相同。
- 仓库不包含任何 Mojang 文件、Java 运行时、Forge/Fabric 二进制或安装器；它们只在忽略的 `build/` 下。
