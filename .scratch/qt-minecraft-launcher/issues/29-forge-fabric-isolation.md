# 29: 验证两套模组环境互不影响

**What to build:** 让玩家在同一台电脑上长期并存两套 1.20.1 实例，分别使用 Forge 和 Fabric。修改或删除一套后，另一套仍能照常游玩。

**Blocked by:** 11, 20, 22

**Status:** ready-for-agent

**规格关联** 用户故事 10、11、12、13、14、15、60 · B02 · ADR 0001

- [x] 用独立测试数据从首页分别创建两套 1.20.1 实例。启动后核对各自加载器、模组、配置和测试世界，互相看不到对方的专属内容。
- [x] 修改其中一套并重新打开另一套，比对后者的存档、模组与配置。相同游戏资源和兼容 Java 仍可复用。
- [x] 分两次独立验证删除 Forge 或 Fabric 的情况。每次都检查剩余实例可在文件齐备时断网启动，共享内容仍在。
- [x] 将上述步骤做成可重复运行的应用接口回归场景，修复发现的串用或误删问题，并保存两套游戏实际进入可交互界面的证据。

## Comments

### 实现与修复（2026-12-22 impl-29）

分支 `ticket-29`，基于集成分支 `spec/qt-launcher` 的 `1ef5963`（合并 Forge 安装/启动）并合入 `1ef59637a8e289421d6c2551952c3bf30a9bada8` 后的集成点。提交链：

- `5dc194e`：把 Forge 接入首页安装入口（加载器下拉框列出 Forge，预览/确认说明 Forge 官方安装器、Java 17 与自带经典 zlib 的安装器运行时）；`installVersion` 在运行 Forge 官方安装器前先准备检查通过的兼容 Java（本机 → 已管理运行时 → 下载路径），并给 `InstallSetup`/`InstallRequest`/`LoaderInstallContext` 增加可注入的 `ForgeInstallerRunner` 接缝；`tools/launcher-cli --loader` 说明加入 `forge`。
- `a4bc96f`：把根集成点 `1ef59637a8e289421d6c2551952c3bf30a9bada8` 合入本分支（解决 `launcher.pro`、`src/launch.cpp` 与测试 `.pro` 的冲突）。
- `5b81e1f`：把更新的根集成点 `60961e5`（OptiFine、旧版、锁定来源、恢复、窗口验证等）合入本分支；
- `b0dc5bb`：再合入根上的 `76516d8`（仅改 `tests/tst_home.cpp` 的模态对话框应答）；把新增 Forge 界面测试的确认框也改用 `answerModal`。
- `98584d2`：合入最终根集成点 `d33396e`（LiteLoader）；解决 `src/catalogdialog.cpp`（Forge 与 LiteLoader 说明/加载器列表并存）、`src/versionmeta.cpp`（两种加载器识别并存）、`tests/forge.pro`、`tests/tst_home.cpp`（Forge 与 LiteLoader 界面测试并存）、`tools/launcher-cli.cpp` 与 README/spec-status 冲突。修复 `tests/isolation.pro` 的续行与 `RESOURCES`，并修复 `tst_isolation` 取数/下载计数列表的并发写入（堆损坏导致偶发 `double free`/挂起）。
- 合并说明（`5b81e1f`）：解决 `src/install.cpp`（把 Forge 安装器 Java 准备接入新的来源策略/暂停与恢复）、`src/catalogdialog.cpp`（Forge 加载器取数沿用元数据来源策略、Forge 确认内容与锁定/自动换源文案并存）、`src/forgeinstall.cpp` 与测试 `.pro` 冲突。
- `233ef9f`：修复 `versionmeta`：Forge 的 `net.minecraftforge:fmlloader`/`forge` 被识别为 `Forge 47.4.32`；Forge 写出的空 `logging: {}` 不再覆盖原版日志配置（此前 `--verify` 报「日志配置文件名无效」、首页拒绝 Forge 实例）；新增 `tests/tst_isolation.cpp`、`tests/tst_home.cpp` 的 `installEntryInstallsForgeThroughHome`、`scripts/check.sh` 的 `JOBS` 与 `isolation` 套件，以及 README、规格状态与证据文档/截图。

### 自动化回归（`JOBS=1 scripts/check.sh`，0 失败）

合入根集成点 `60961e5` 后 21 个套件共 458 项通过、0 失败（`76516d8` 仅改测试后 `tst_home` 单跑 56 项通过）（`tst_importzip` 另有 1 项真实材料用例按设计默认跳过）：readiness 37 · gameruntime 21 · catalog 15 · launch 23 · download 45 · java 22 · install 37 · zip 11 · accounts 8 · auth 24 · window 13 · instances 14 · import 13 · importzip 16 · layers 8 · quilt 22 · fabric 22 · forge 24 · optifine 22 · home 56 · isolation 5。完整输出：`build/worktrees/ticket-29/build/t29-real/check-merged.log`（合并前 `1ef59637` 上 19 套件 369 项的结果在 `check.log`）。

- `tst_isolation`（3 个用例）：Fabric + Forge 从空游戏根安装（第二次只取安装器、复用原版与 Java；Forge 安装器只在隔离暂存目录写产物、收到检查通过的 Java）；Forge 空 `logging` 不覆盖原版；两套加载器识别与就绪；两套实例共享同一游戏根/Java、专属模组/配置/存档互不可见；修改 Forge 后 Fabric 指纹与共享指纹不变；在可丢弃副本上分别删除 Forge / Fabric，原实例与共享内容/Java 保持且剩余加载器仍就绪；真实 `Home` 控件恢复/切换两套实例并启动，核对主类、`--version`、`--gameDir` 与 classpath（Forge 不含原版 jar，Fabric 含原版 jar 与加载器 jar）；修改 Forge 后再次从首页启动 Fabric；删除副本后在没有取数/下载实现的首页路径下启动保留实例并断言网络回调计数不变。
- `tst_home` 新增 Forge 端到端界面流程：下拉框列出 Forge 47.4.32、预览/确认文案、受控安装器收到检查通过的 Java 并发布产物、首页自动检查显示 `Forge 47.4.32` 并建立 Forge 实例。
- 相关既有回归保持通过：`tst_forge` 24、`tst_instances` 14、`tst_fabric` 22、`tst_quilt` 22、`tst_install` 26、`tst_layers` 8。

### 真实验收（Linux AMD64 / Qt 6.12.1 / Xvfb `:86`）

完整记录、命令、指纹、日志原文与截图见 [docs/evidence/29-forge-fabric-isolation.md](../../../docs/evidence/29-forge-fabric-isolation.md)。

- 共享游戏根 `build/worktrees/ticket-29/build/t29-real/game`：3742 个文件 / 797.3 MB。只读复用 ticket-20 的 Fabric 层与 ticket-22 的 Forge 层后，`launcher-cli` 重新核对安装：Fabric `3641 个文件（下载 0、复用 3641）`；Forge 官方安装器经 Temurin 17 真实运行 63.4 s、退出码 0，发布 `1.20.1-forge-47.4.32` 与 29 个加载器依赖（3633 个文件、复用 3632），两个版本 `--verify` 均通过。
- 两套新实例：`Forge 创造`（`1-20-1-forge`）与 `Fabric 生存`（`1-20-1-fabric`），各有专属标记模组（真实 `@Mod` 的 Forge 模组 / `fabric.mod.json` 的 Fabric 模组）、配置与 `saves/` 测试世界目录；共享同一游戏根与 Mojang Java 17.0.21.1（SHA1 `ebe76df3…`），实例目录不含 `assets/libraries/versions` 副本。
- 真实 `local-launcher` 首页在私有 Xvfb `:86`（工单 17 验证的 Xvfb 二进制，`-nolisten tcp`，llvmpipe）分别恢复两套实例并启动进入主菜单；合并根集成点 `60961e5` 后在合并后的二进制上重跑了四组启动（Fabric/Forge 各一次正常启动 + 各一次断网启动），截图与日志已更新：
  - Fabric：`Loading Minecraft 1.20.1 with Fabric Loader 0.20.1`、`Loading 5 mods` 含 `t29fabricmarker 1.0.0`、`KnotClient` 主类、`--version fabric-loader-0.20.1-1.20.1`、`--gameDir .../instances/1-20-1-fabric`；主菜单左下 `Minecraft 1.20.1/Fabric (Modded)`；Forge 实例目录未被写入。
  - Forge：`Forge mod loading, version 47.4.32, for MC 1.20.1`、`MinecraftForge v47.4.32 Initialized`、`t29forgemarker-1.0.0.jar` 来自 Forge 实例 `mods/`、`BootstrapLauncher` 主类、`--launchTarget forgeclient`、classpath 不含原版 jar；主菜单左下 `Forge 47.4.32 / Minecraft 1.20.1 / MCP 20230612.114412 / 3 mods loaded` 并含 Mods 按钮。
- 修改 Forge 一套（新增模组、改配置、改/加测试世界文件）后，Fabric 的 `mods/config/saves` 指纹仍为 `b81a8852…`、逐文件 diff 为空，共享游戏根指纹仍为 `989dbda7…`；重新从首页启动 Fabric 仍进入主菜单。
- 在两个可丢弃副本 `Forge 副本`（`1-20-1-forge-2`）与 `Fabric 副本`（`1-20-1-fabric-2`）上分别删除：删除后副本目录消失，原实例与另一副本仍在，共享指纹与共享 Java SHA1 不变，两个版本 `--verify` 仍通过。保留的 Fabric 与 Forge 实例分别在只有 `lo`、无路由的 `unshare -rn` 网络命名空间内从真实首页进入主菜单（Forge 版本检查记录 `java.net.ConnectException: 网络不可达` 但照常进入主菜单）。
- 截图：`docs/evidence/forge-fabric-isolation-{home-forge,home-fabric,forge-main-menu,fabric-main-menu,forge-offline,fabric-offline}.png`。

### 未覆盖 / 限制

- 仅 Linux AMD64 + Minecraft 1.20.1 + Forge 47.4.32 + Fabric Loader 0.20.1，llvmpipe 软件渲染、离线身份 `Player`；Windows/macOS/ARM64、NeoForge/LiteLoader/Legacy Fabric 与其他版本仍待验证。
- 标记模组只证明从各自实例 `mods/` 发现并加载；未安装真实玩法模组或 Fabric API，只到标题界面（含点击首次引导 Continue），未进入单人世界；测试世界是带标记文件的存档目录。
- 真实验收的实例创建、副本复制/删除用公开 `InstanceStore` 接口（`tst_real` 私有的 `instances-tool` 驱动），真实首页负责恢复/检查/启动；同一首页窗口内点下拉框切换两套实例、首页新建/删除按钮与 Forge 安装器界面流程由自动化测试覆盖。真实 Forge 官方安装器通过 `launcher-cli --loader forge:47.4.32` 走同一 `installVersion` 路径，未在真实首页里用真实网络重复点一次 Forge 安装。
- 游戏二进制、Java、Forge/Fabric 文件与证据原始产物只在忽略的 `build/worktrees/ticket-29/build/t29-real/`；仓库只新增文档与截图。
