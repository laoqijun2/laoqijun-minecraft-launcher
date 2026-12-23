# 23: 安装 NeoForge

**What to build:** 玩家根据目标游戏版本选择对应的 NeoForge 发行版，一次确认后完成安装并进入启用 NeoForge 的游戏。

**Blocked by:** 06

**Status:** ready-for-agent

**规格关联** 用户故事 14、23、24 · A01、B03

- [x] 根据 NeoForge 发布信息核对游戏版本、加载器构建和运行时要求，清单明确标出实际选择的发行版。
- [x] 已满足的 Java 与资源可以复用。确认后自动完成该发行版的客户端安装，并从对应实例启动。
- [x] 通过统一入口验证无对应发行版、安装处理失败和重试，确保失败结果不改变其他实例，也不擅自改装 Forge。
- [x] 在一个受支持的游戏版本上实际进入可交互界面，记录 NeoForge 已加载的版本、平台及运行方式。


## Comments

### 实现（2026-12-22）

- `src/neoforgemeta.*`：读取官方 NeoForge Maven（`https://maven.neoforged.net/releases/`）。1.20.1 用 `net.neoforged:forge` 的 `1.20.1-47.1.x`；1.20.2 及以后用 `net.neoforged:neoforge`，版本号前两段对应 Minecraft 次版本与补丁（`21.1.209` ↔ 1.21.1、`21.10.5` ↔ 1.21.10），26.x 第三段为 0 属于次版本、否则属于补丁版本。按版本从新到旧列出，标出推荐稳定版与最新版（含 `-alpha`/`-beta` 或 `+snapshot` 的视为测试版）；没有对应发布线的游戏版本（如 1.19.4、快照）明确报「没有适用于 Minecraft … 的发行版」。Forge 风格构建号（如 1.20.1 的 `47.4.32`）和错配版本在写入前拒绝；安装器地址逐段核对 `maven.neoforged.net/releases/net/neoforged/{forge,neoforge}/<maven>/<artifact>-<maven>-installer.jar`，不接受 Forge 或第三方主机。
- `src/neoforgeinstall.*` 与 `src/forgeinstall.*` 共用安装器暂存、产物核对与发布流程：安装器只运行在游戏目录内隔离暂存目录；版本描述（`inheritsFrom`、主类、启动参数）与全部依赖库核对通过后才发布；发布中途中断留下标记，`forgeProfileReady(..., NeoForge)`/`neoforgeProfileReady` 拒绝未完成安装。失败时原版与已有 Forge 实例保持不变，NeoForge 绝不改用 Forge 的构建、安装器或校验地址。
- 安装器校验：优先官方 `.sha1`（只向官方源请求；BMCLAPI 未同步 NeoForge 校验值）；官方 SHA1 不可达时用官方 `.asc` 与内置 NeoForged 公钥（指纹 `3E1F 0228 58F8 1600 E826 8DCC B92D 967C B16C E1EF`）经系统 GnuPG 核对安装器，通过后才运行；两者都不可用则拒绝。没有 TLS 绕过、非官方镜像或来源不明的安装器。
- 安装器声明库：运行前读取安装器内 `install_profile.json` 与 `version.json`，核对 `minecraft`、`inheritsFrom`、版本标识与所选构建严格配对；按选定来源预置全部声明库并校验 SHA1/大小，再以 `--offline` 运行安装器。来源策略（工单 09/10）对安装器、声明库、`.asc` 与元数据生效：锁定来源缺项时暂停并说明，不静默换源；`.sha1` 归为 BMCLAPI 不提供的类别。
- 来源映射：`maven.neoforged.net/releases/net/neoforged/...` → `bmclapi2.bangbang93.com/maven/net/neoforged/...`（BMCLAPI 文档给出的 NeoForge Maven 映射）；`loaderMetadataCategory` 区分 NeoForge 元数据/安装器签名/校验值；元数据取数与安装器/声明库下载分别通过 `policyLoaderFetch`/`DownloadOptions.allowSourceSwitch` 遵守工单 09/10 的 `DownloadSourcePolicy` 锁定（`.sha1` 仅官方源；锁定 BMCLAPI 时用 BMCLAPI 的 `.asc` 签名）。
- Java：安装器类加载器（Forge/NeoForge）在运行安装器前先复用/取得满足要求的 Java 运行时（1.20.1 为 Java 17，1.20.5 起为 Java 21；26.x 以版本描述为准），游戏资源仍按原流程复用；`installVersion` 把已选运行时的实际主版本传递给安装器，测试可注入运行器复现失败与重试。
- 统一入口：`loadLoaderCatalog` / `buildLoaderPlan` / `installLoaderBuild` 接入 NeoForge；版本浏览器加载器选择器同时列出 Fabric、Quilt、Forge 与 NeoForge（预览标出实际构建与 `fullId`，确认清单写明加载器，取消不写入文件）；`resolveVersion` 识别 Forge 与 NeoForge 层（1.20.1 的 `net.neoforged.fancymodloader` 也能识别为 NeoForge）。
- 测试：`tests/tst_neoforge.cpp` 16 项（配对、错配、官方地址、来源策略/锁定/缓存、安装器失败/中断/重试、声明库损坏、签名回退、统一入口与无 Forge 兜底、锁定 BMCLAPI 不越权、层识别）；`tests/tst_install.cpp` 新增统一入口安装失败→重试与 Java 门禁 2 项；`tests/tst_home.cpp` 新增界面 NeoForge 预览/确认/取消与无发行版说明 2 项；原有 Forge/Quilt/Fabric/UI 等套件回归。

### 真实安装与启动证据（Linux x86_64 / CachyOS，2026-12-22）

- 官方 `maven.neoforged.net` 在本机被网络阻断（DNS 解析到不可达地址；直连与真实 CDN 地址的 TLS 均被重置/超时）；元数据经 BMCLAPI 的 Neoforge 代理核实版本目录存在。BMCLAPI 文档明确映射 NeoForge Maven，本次真实安装使用该映射（未使用非官方镜像或 TLS 绕过）。
- 统一命令行入口 `--install 1.20.1 --loader neoforge:47.1.106 --source bmclapi`：原版 3632 个文件全部只读复用；官方 `.sha1` 不可达，`.asc` 由 BMCLAPI 提供并通过 NeoForged 官方 PGP 签名核对（安装器 SHA1 `0c00955fbd7aa6cc5f4c2ba005038be79b298605`）；74 个声明库按安装器内 SHA1 预置并校验后以 `--offline` 运行安装器，退出码 0。总计 3707 个文件（下载 74、复用 3632）/ 721.3 MB / 355.6 s；版本目录 `1.20.1-forge-47.1.106`，原版目录未改动。安装器使用工单 22 已证明的 Temurin 17（复用，未改系统设置）；启动复用 Mojang Java 17。
- 产品启动模块在 Xvfb :91（llvmpipe，1280×720，`-nolisten tcp`）上 84.4 s 报告运行信号，命令行含 `cpw.mods.bootstraplauncher.BootstrapLauncher`、`-DlibraryDirectory`、`--launchTarget forgeclient`、`--fml.fmlVersion 47.2.2`，classpath 不含原版 jar。游戏日志：`NeoForge mod loading, version 47.1.106, for MC 1.20.1 with MCP 20230612.114412`、`NeoForge v47.1.106 Initialized`、`Setting user: NeoForgeProduct`。XTEST 点掉首次引导后主菜单可交互（含 `Mods`），左下显示 `NeoForge 47.1.106` 与 `Minecraft 1.20.1`。截图见 `docs/evidence/neoforge-1-20-1-main-menu.png`、`docs/evidence/neoforge-1-20-1-onboarding.png`；完整记录见 [docs/evidence/23-neoforge.md](../../docs/evidence/23-neoforge.md)。
- 限制：只实机验证 Linux x86_64 / 1.20.1 / 47.1.106 / Java 17；1.20.2+、26.x 仅离线测试。BMCLAPI 的 1.20.1 安装器为 2024-05-28 签署的 7 836 067 B 版本（官方签名有效），官方 API 当前记录为 7 846 890 B/mtime 2024-07-02；本机无法取得官方当前 `.sha1`，未做在线比对，官方 `.sha1` 可达时按其拒绝不符内容。PGP 回退依赖系统 GnuPG；无 GnuPG 且无官方 `.sha1` 时拒绝安装。真实安装走统一命令行入口，界面选择/预览由离屏测试覆盖，未用真实网络逐项点击安装对话框。
