# 工单 23：NeoForge 安装与启动证据

环境：Linux x86_64（CachyOS）、Qt 6.12.1、Mesa llvmpipe 软件渲染、无音频设备。日期：2026-12-22。
产物与日志都在 `build/`（已 gitignore；仓库不含任何 Mojang、NeoForge 或 Java 文件）。

## 1. 官方来源核对（2026-12-22）

- 官方 Maven：`https://maven.neoforged.net/releases/`
  - 1.20.1 使用 `net.neoforged:forge`：`.../net/neoforged/forge/maven-metadata.xml` 列出 63 个 `1.20.1-47.1.x` 版本，最新/推荐 `1.20.1-47.1.106`；1.20.1 线是 NeoForge 作为 Forge 分支时的早期制品，安装器写出 `1.20.1-forge-47.1.106`。
  - 1.20.2 及以后使用 `net.neoforged:neoforge`：`.../net/neoforged/neoforge/maven-metadata.xml` 列出 20.2、20.4、20.6、21.0–21.11 与 26.1–26.4 等发行线；版本号前两段对应 Minecraft 次版本与补丁（`21.1.209` ↔ 1.21.1），26.x 第三段为 0 属于次版本（`26.1.0.5-beta` ↔ 26.1），否则属于补丁版本（`26.1.2.88` ↔ 26.1.2）。
- 本机网络：`maven.neoforged.net` 的 DNS 被解析到不可达地址（直连与使用公共 DoH 取到的真实 CDN 地址均在 TLS 握手/连接阶段被重置或超时），`https://maven.neoforged.net/...` 无法作为“官方直连”访问；官方 `api/maven/details/...` 列表经 BMCLAPI 的 Neoforge 代理（`/neoforge/meta/api/maven/details/...`）核实，确认版本目录实际存在，不据单次超时断言上游不可用。
- 镜像渠道：BMCLAPI 文档给出 NeoForge Maven 映射：
  - `https://maven.neoforged.net/releases/net/neoforged/forge` → `https://bmclapi2.bangbang93.com/maven/net/neoforged/forge`
  - `https://maven.neoforged.net/releases/net/neoforged/neoforge` → `https://bmclapi2.bangbang93.com/maven/net/neoforged/neoforge`
  - 实测 BMCLAPI 提供元数据、安装器 jar 与 `.asc` 签名；**不提供** `.sha1`/`.sha256`（同目录 `.sha1` 返回 404）。因此启动器优先取官方 `.sha1`，取不到时用官方 `.asc` + 内置 NeoForged 公钥（指纹 `3E1F 0228 58F8 1600 E826 8DCC B92D 967C B16C E1EF`）核对安装器；两者都没有就拒绝运行。
  - 观察到 BMCLAPI 的 `1.20.1-47.1.106` 安装器是 2024-05-28 19:32 UTC 上传的 7 836 067 B 版本（`.asc` 为 2024-05-29 签署，PGP 验签通过，SHA1 `0c00955fbd7aa6cc5f4c2ba005038be79b298605`）；官方 API 目录对同名文件报告 `contentLength` 7 846 890、mtime 2024-07-02，即镜像与官方当前目录记录存在差异。本机无法取得官方当前 `.sha1`，因此本次真实安装使用的是**官方签名有效的镜像制品**，未与官方当前 `.sha1` 做在线比对；当官方 `.sha1` 可达时，启动器以 `.sha1` 为准，镜像内容不符会被拒绝。官方 `.asc` 镜像记录沿用 2024-05-28 签名，若上游已重签，镜像路径需要刷新。

## 2. 统一入口真实安装

以下命令与结果在合入工单 09/10 来源策略/恢复改动后的代码上重跑（同一台机器；元数据、安装器、`.asc` 与 74 个库仍经 BMCLAPI 映射，官方 `.sha1` 仍不可达）。首次在合入前的代码上得到 302.7 s / 启动 54.3 s；合入后为 355.6 s / 84.4 s（含官方 `.sha1` 不可达的等待与并发负载差异）。

命令（在 `build/worktrees/ticket-23` 构建 `tools/cli.pro` 后；`build/t23-cli/launcher-cli` 与界面共用 `install`/`loader`/`launch` 模块）：

```sh
LAUNCHER_SOURCE=bmclapi ./build/t23-cli/launcher-cli --install 1.20.1 \
  --game-root .../build/ticket23-real/game \
  --reuse-root .../build/ticket22-real/game \
  --cache .../build/ticket23-real/real-cache \
  --java-root .../build/ticket22-real/java \
  --system-java .../build/ticket22-real/java/jdk-17.0.21.1+2 \
  --loader neoforge:47.1.106 --source bmclapi
```

结果（`build/ticket23-real/real-install-merged.log`）：

- 原版 1.20.1 的 3632 个文件全部只读复用（`--reuse-root` 指向工单 22 的游戏目录），下载 0 MB。
- NeoForge 元数据经 BMCLAPI 映射取得；官方 `.sha1` 不可达，`.asc` 由 BMCLAPI 提供，NeoForged 官方签名验证通过（安装器 SHA1 `0c00955f…`）；74 个安装器声明库由启动器按所选来源（BMCLAPI）预置，逐个通过安装器内 `install_profile.json`/`version.json` 声明的 SHA1 与大小校验后，以 `--offline` 运行官方安装器（退出码 0）。
- 总计：3707 个文件（下载 74、复用 3632），721.3 MB；实际来源 `BMCLAPI 74 个，复用 3632 个`；用时 355.6 s。
- 版本目录：`game/versions/1.20.1-forge-47.1.106/`（`id=1.20.1-forge-47.1.106`、`inheritsFrom=1.20.1`、主类 `cpw.mods.bootstraplauncher.BootstrapLauncher`、34 个加载器依赖）；`game/libraries/net/neoforged/` 下 7.1 MB，含 `forge-1.20.1-47.1.106-client.jar`、`-universal.jar` 与 `fancymodloader` 库；原版 `versions/1.20.1/` 未改动。
- Java：安装器与安装期运行使用工单 22 已验证的 Adoptium Temurin 17.0.21.1（本机已有，未改写系统默认）；`--system-java` 指向它。游戏启动复用启动器管理的 Mojang Java 17（`build/real-test/java/java-runtime-gamma-linux/`）。
- 关键日志摘录：

```
安装完成：3707 个文件（下载 74、复用 3632）· 总计 721.3 MB · 下载 19.4 MB · 用时 355.6 s
实际来源：BMCLAPI 74 个，复用 3632 个
版本目录：.../build/ticket23-real/game/versions/1.20.1-forge-47.1.106
加载器：NeoForge 47.1.106（配置 1.20.1-forge-47.1.106，75 个文件）
说明：官方 SHA1 不可用；已用 NeoForged 官方 PGP 签名核对安装器（公钥 3E1F022858F81600E8268DCCB92D967CB16CE1EF，签名来自BMCLAPI；安装器 SHA1 0c00955fbd7aa6cc5f4c2ba005038be79b298605）
说明：NeoForge 安装器声明 74 个依赖库，已由启动器按所选来源预置并通过 SHA1 校验（BMCLAPI 74 个）
说明：NeoForge 1.20.1-47.1.106 已安装：版本目录 1.20.1-forge-47.1.106
说明：官方安装器来自 https://maven.neoforged.net/releases/net/neoforged/forge/1.20.1-47.1.106/forge-1.20.1-47.1.106-installer.jar，运行参数 --installClient <暂存目录> --offline
```

## 3. 真实启动与可交互界面

独立 Xvfb `:91`（使用工单 17 验证过的 `build/worktrees/ticket-17-validation/build/xvfb/usr/bin/Xvfb`，1280×720，`-nolisten tcp`，Mesa llvmpipe）；启动器产品启动模块 `GameLauncher`（命令行工具与界面共用）以离线身份 `NeoForgeProduct` 启动 `1.20.1-forge-47.1.106`，实例目录 `build/ticket23-real/instance-neoforge`（含独立 `saves/`、`mods/`、`config/`）。

- 84.4 s 报告「运行中：游戏已启动」，PID 20，内存：启动器 7.3 MB、游戏 879.8 MB。
- 命令行含 `cpw.mods.bootstraplauncher.BootstrapLauncher`、`-DlibraryDirectory=…/libraries`、`--launchTarget forgeclient`、`--fml.forgeVersion 47.1.106`、`--fml.fmlVersion 47.2.2`、`--fml.mcVersion 1.20.1`；classpath 不含原版客户端 jar。
- 游戏日志（`instance-neoforge/logs/latest.log`）：

```
ModLauncher running: args [--username, NeoForgeProduct, --version, 1.20.1-forge-47.1.106, ..., --launchTarget, forgeclient, --fml.forgeVersion, 47.1.106, --fml.fmlVersion, 47.2.2, --fml.mcVersion, 1.20.1, ...]
Found mod file "forge-1.20.1-47.1.106-universal.jar" of type MOD ...
Launching target 'forgeclient' with arguments [...]
Setting user: NeoForgeProduct
NeoForge mod loading, version 47.1.106, for MC 1.20.1 with MCP 20230612.114412
NeoForge v47.1.106 Initialized
```

- 用 XTEST 点掉首次启动的辅助功能引导后，主菜单可交互（Singleplayer / Multiplayer / Mods / Minecraft Realms / Options / Quit Game），左下角显示 `NeoForge 47.1.106` 与 `Minecraft 1.20.1`。截图：`docs/evidence/neoforge-1-20-1-main-menu.png`；首次引导截图：`docs/evidence/neoforge-1-20-1-onboarding.png`。
- 非致命项：离线身份下 Realms 授权失败、Narrator 不可用（缺 flite），与原版/Forge 结论一致。

## 4. 边界与限制

- 只实机验证了 Linux x86_64、Minecraft 1.20.1、NeoForge 47.1.106、Java 17；1.20.2 及以后、26.x 的配对与安装路径只有离线测试覆盖，未实机验证。
- NeoForge 官方 `.sha1` 不可达时的 PGP 回退依赖系统 GnuPG（`gpg`/`gpg2`）；没有 GnuPG 且官方 `.sha1` 也不可达时会拒绝安装，并提示原因。Windows/macOS 未实机验证该回退路径。
- 本次真实安装走统一命令行入口（与界面相同的 `installVersion`/加载器/启动模块）；界面加载器选择器对 NeoForge/Forge 的列出、预览、确认与不可用提示由离屏 UI 测试覆盖，未用真实网络逐项点击安装对话框。
- BMCLAPI 的 1.20.1 NeoForge 安装器与官方目录当前记录存在差异（见第 1 节）；启动器在官方 `.sha1` 可达时会按 `.sha1` 拒绝不符内容，本次仅能验证镜像制品与官方 `.asc` 签名一致。
- 锁定来源：NeoForge 元数据、`.sha1`（仅官方源）、`.asc`、安装器与依赖库都经来源策略/下载选项；锁定 BMCLAPI 时元数据/安装器/依赖库/签名走 BMCLAPI 映射，锁定官方源时只走官方。离线测试覆盖了锁定来源、缺项暂停与缓存回落；未在真实网络下复测锁定官方源（该源在本机本就不可达）。
