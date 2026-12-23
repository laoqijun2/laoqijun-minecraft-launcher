# 22: 安装 Forge

**What to build:** 玩家选择与游戏版本匹配的 Forge 构建，确认后由启动器执行适用的安装流程，随后从该实例进入游戏。

**Blocked by:** 06

**Status:** ready-for-agent

**规格关联** 用户故事 14、23、24 · A01、B03

- [x] 按目标游戏版本列出可用 Forge 构建，说明 Java 和依赖要求。错误配对在写入前提示。
- [x] 确认清单后准备匹配的游戏文件、工具所需运行环境和依赖，自动完成所选构建的客户端安装，玩家无需另行操作安装器。
- [x] 通过统一入口模拟安装中断、必要产物缺失和重试。未完成的安装不能冒充成功，旧实例仍可用。
- [x] 在实际兼容的游戏版本上核实 Forge 构建生效并进入游戏，保留可用于 1.20.1 双实例验收的配套信息。
- [ ] 界面里的加载器选择器（工单 20 的 GUI 入口）合入后复核 Forge 的界面端到端流程；本分支已验证 loader 接缝、安装和产品启动模块。

## Comments

### 实现（2026-12-22）

- `src/forgemeta.*`：读取官方 `maven-metadata.xml`，只保留与目标游戏版本精确配对的构建（构建号从新到旧），用官方 `promotions_slim.json` 标注推荐/最新构建，并给出 Java 要求提示。安装器地址只接受 `https://maven.minecraftforge.net/net/minecraftforge/forge/<Maven 版本>/forge-<Maven 版本>-installer.jar`（主机、HTTPS、路径逐段核对）；SHA1 取自官方 `.sha1` 附件；取数失败时回落到本地缓存并如实标注；与游戏版本不配对的构建号在写入任何文件前拒绝。
- `src/forgeinstall.*`：安装器只运行在游戏目录内的隔离暂存目录（暂存目录内放原版版本描述、客户端 jar 和官方安装器要求的 `launcher_profiles.json` 标记），参数逐个传递（`java -jar <installer> --installClient <暂存目录>`，不拼命令行）。以下任一情况都判失败且不发布：安装器进程未创建/被中断/退出码非 0、没有写出唯一的新版本目录、版本描述缺 `inheritsFrom`/主类/启动参数、任一层依赖库缺失或校验不符。全部通过后才写 `.promoting` 标记并把 `versions/<配置>` 与新增 `libraries/` 发布到游戏目录，完成后删除标记；发布中断时标记保留，`forgeProfileReady` 会拒绝该配置，未完成的安装不能冒充成功。失败不动原版版本、已有实例和其他共享文件。安装器 jar 按官方 SHA1 校验后缓存复用，重试不会重复下载。
- 共享接缝：`src/loader.h` 的 `forgeLoaderCatalog` / `resolveForgeLoaderBuild` / `installForgeLoaderBuild` 接入 `loadLoaderCatalog` / `buildLoaderPlan` / `installLoaderBuild`；安装清单增加「Forge 安装器」条目（大小未知如实标注）和 Java 要求说明。
- 已由 `aa5b1a3` 修复并合入：合并后的 `launch.cpp` 对 Forge/NeoForge 的 BootstrapLauncher 配置把原版客户端 jar 移出 classpath（patched 客户端由 `-DlibraryDirectory` 读取），否则出现 `Module minecraft contains package net.minecraft.obfuscate` 的模块解析冲突；Fabric 仍保留原版 jar。
- 测试：`tests/tst_forge.cpp` 24 项离线测试（目录解析、精确配对、官方地址信任、SHA1、离线缓存、安装成功发布、安装器失败/中断/产物缺失、重试、半发布不 ready、三个共享接缝用例）；`scripts/check.sh` 纳入 `forge` 与 `layers` 套件。

### 真实安装证据（2026-12-22，Linux x86_64 / CachyOS）

- 目标：Minecraft 1.20.1，Forge 47.4.32（官方推荐构建；Maven 版本 `1.20.1-47.4.32`）。
- 安装器：`forge-1.20.1-47.4.32-installer.jar`，8 879 649 B，SHA1 `f0cc7ca229a7df939e17357ebf8078401879bd29`（与官方 `.sha1` 一致）。
- Java 前提：安装器需要自带经典 zlib 的 Java 17。使用 Mojang 运行时（本机 Linux 上链接 zlib-ng-compat）时，安装器在 processor 校验处失败：

  ```
  Processor failed, invalid outputs:
    client-1.20.1-20230612.114412-slim.jar  Expected: de86b035…  Actual: 65de7c2f…
    client-1.20.1-20230612.114412-extra.jar Expected: 8c5a95cb…  Actual: 093305ab…
  ```

  启动器如实报失败，并在错误里给出可执行前提「改用自带经典 zlib 的 Java 运行时」；没有绕过官方校验。改用 Adoptium 官方 Temurin 17.0.21.1+2 后安装器退出码 0，用时 63.8 s。
- 安装结果：`versions/1.20.1-forge-47.4.32/`（`inheritsFrom: 1.20.1`，29 个加载器依赖），`forgeProfileReady` 通过；原版 `versions/1.20.1/` 未改动，暂存目录已清理。
- 重试：另一个构建 47.4.0 先用 Mojang 运行时失败（同上），再用 Temurin 重试成功（48.5 s）；失败后 `versions/` 仍只有原版，旧实例可继续用。

### 真实启动证据（产品启动模块）

- 独立显示：Xvfb :97（17-proof 已验证的解包产物）+ Mesa llvmpipe，不占共享桌面锁，只回收本作业进程。
- 用与界面相同的启动模块 `GameLauncher` 启动 `1.20.1-forge-47.4.32`：50.2 s 报告「游戏已启动」，游戏 PID 17，命令行含 `cpw.mods.bootstraplauncher.BootstrapLauncher`、`-DlibraryDirectory=…/libraries`、`--launchTarget forgeclient`，classpath 不含原版客户端 jar（符合 Forge 的 patched 启动要求）。
- 交互证据：首次启动的辅助功能引导截图后用 XTEST 点击 Continue，2 秒后主菜单出现；左下角显示 `Forge 47.4.32 / Minecraft 1.20.1 / MCP 20230613.114413`，菜单含 `Mods` 按钮。

  ![Forge 1.20.1 主菜单](../../../docs/evidence/forge-1-20-1-main-menu.png)

  ![首次启动引导](../../../docs/evidence/forge-1-20-1-onboarding.png)

- 非致命项：离线身份下 Realms 授权失败、Narrator 不可用（缺 flite），与工单 18 的原版结论一致。

### 1.20.1 双实例验收配套信息

- 共享游戏目录 `<管理目录>/game`：原版 1.20.1 与 Forge 47.4.32 共用 `assets/`、`libraries/`。
- 原版配置 `versions/1.20.1/`；Forge 配置 `versions/1.20.1-forge-47.4.32/`（`inheritsFrom: 1.20.1`）。
- 两个实例各自拥有 `saves/`、`mods/`、`config/`；Forge 实例目录 `instance-forge-product/`，未写入原版实例目录。
- Java：游戏启动复用 Mojang `java-runtime-gamma` 17.0.21.1；安装阶段需要 Temurin 17 的经典 zlib（仅安装器前提，不是启动器改写校验）。
- 删除其中一个实例只删除其自身目录；共享游戏文件与 Java 运行时保留，另一实例仍可启动（工单 11 的隔离规则）。
