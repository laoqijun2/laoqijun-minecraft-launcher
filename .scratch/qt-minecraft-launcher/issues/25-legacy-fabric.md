# 25: 安装 Legacy Fabric

**What to build:** 玩家在受支持的历史版本上选择 Legacy Fabric，查看所需的运行环境并一次完成安装和启动准备。

**Blocked by:** 14

**Status:** ready-for-agent

**规格关联** 用户故事 16、24 · B03

- [x] 依据 Legacy Fabric 自身支持的游戏版本和依赖给出可用组合，清单清楚标明所选历史游戏版本和加载器。
- [x] 确认后自动补齐所需文件，启动时使用该游戏版本适用的 Java、资源和旧版启动规则。
- [x] 通过统一入口验证受支持、不受支持和缺失依赖三种情况。无法完成时保留玩家数据和可用的旧实例。
- [x] 选取有配套发行版的历史版本实际进入游戏，记录 Legacy Fabric 生效证据、版本及平台信息。

## Comments

### 实现（2026-12-22）

- 适配器 `src/legacyfabricmeta.cpp` 只读取 Legacy Fabric 官方 Meta：
  `https://meta.legacyfabric.net/v2/versions/loader/<游戏版本>`、单构建信息与 `profile/json`。
  2026-12-22 实测 1.12.2 返回 76 个条目（只有 0.20.1 稳定），1.20.1 返回 HTTP 400 + `[]`；
  适配器把 400/404/空列表都说明为「Legacy Fabric 没有适用于 Minecraft … 的发行版」，
  不回落现代 Fabric Meta，也不把现代 Fabric 的配置当成 Legacy Fabric。
- 构建与层核对：加载器工件保持官方发布的 `net.fabricmc:fabric-loader:<构建>`，但构建信息、
  profile 与依赖必须引用 `net.legacyfabric:intermediary:<游戏版本>`；出现
  `net.fabricmc:intermediary`、缺少 Legacy 映射、`inheritsFrom`/主类与官方信息不符、
  依赖地址不在 `maven.fabricmc.net` / `maven.legacyfabric.net` 内、或缺少有效 SHA1 时，
  在写入任何加载器文件前失败。缺失的 SHA1 从对应官方 Maven 的 `.sha1` 取得
  （`maven.legacyfabric.net` 由官方 302 跳转到 `repo.legacyfabric.net`）。
- 原生库：Legacy Fabric 的 profile 用 `natives` 映射 + 仓库地址声明 LWJGL 2 兼容原生库
  （没有 `downloads`）；`legacy::nativeArtifactPath` 与 `gameruntime` 按目标平台 classifier
  推导 `…-natives-linux.jar` 等文件，安装器下载并校验它，启动时只解压到实例
  `.launcher/natives/<版本>-<架构>/`，不进入 classpath。
- 同族替换：`versionmeta` 合并 `inheritsFrom` 时加载器层依赖排在前、同族
  （`group:artifact`）条目替换下层旧条目；1.12.2 原版 LWJGL 2 `2.9.4-nightly-20150209`
  被 `2.9.4+legacyfabric.18` 替换，`a:b:1` 等无关依赖保留。加载器识别改为按映射判断：
  含 `net.legacyfabric:intermediary` 报「Legacy Fabric」，现代 Fabric 控制组仍报
  「Fabric Loader」。
- 旧版启动：1.12.2 沿用旧 `minecraftArguments`、旧资源布局、Java 8（`jre-legacy`）与
  旧版启动路径；层 `inheritsFrom` 继承原版，主类 `KnotClient`，启动器补齐
  `-Djava.library.path`、品牌/版本与 `-cp`，原版 jar 仍来自 `versions/1.12.2/1.12.2.jar`。
- 共享入口：复用 `installVersion` / `checkLocalGame` / `GameLauncher`、`--loader legacyfabric[:构建]`、
  版本浏览器的加载器下拉与预览/确认/取消流程；`Legacy Fabric API` 在预览与确认清单里单独
  说明为前置库（不随加载器安装，工单 26）。下载来源把 `Legacy Fabric Loader` /
  `Legacy Fabric 依赖库` 标为仅官方源（BMCLAPI 的 `/maven/net/legacyfabric/...` 与
  `/maven/org/lwjgl/lwjgl/...` 均 404）；自动模式只解析到官方 Maven，锁定 BMCLAPI 时按
  缺项处理，不改用其他来源。
- 复用 09/10 契约（集成点 `60961e59`）：Meta/Maven 元数据经 `policyLoaderFetch` /
  `downloadMetadata` 取数，锁定 BMCLAPI 时列表、构建信息、profile 与 `.sha1` 在发出任何
  官方请求前被拦下并给出 gated 说明；只有玩家授权 `--allow-metadata-source-switch` /
  预览的元数据临时换源后才请求官方。加载器依赖通过 `LoaderInstallContext` 的
  `DownloadSourcePolicy`、`DownloadOptions`（本地补件、单文件临时换源）与新的
  `DownloadFetch`（`DownloadResume`/`DownloadResponse`，可续传）走共享下载引擎；锁定
  BMCLAPI 时 Legacy Fabric 依赖暂停并保留已校验文件，其他文件与后续安装仍遵守锁定。
  `loaderMetadataCategory` 识别 `legacyfabric.net` 为「Legacy Fabric 加载器元数据」。

### 测试

定向用例全部通过（`-j1` 构建）：

- `tst_legacyfabric` 23 项（`tests/fixtures/legacyfabric/` 为 2026-12-22 录制的真实 1.12.2
  Meta/Maven 响应）：发行版 76 条/推荐 0.20.1/Java 8；404、HTTP 400 与空列表的不支持说明；
  取数失败与缓存回落；真实 profile 的 11 个依赖、来源、校验值、LWJGL classifier 与
  5 个 `.sha1`；可复用统计；默认/显式构建；错误父版本/主类/加载器/映射/非官方 Maven/
  缺 SHA1 被拒；现代 Fabric 映射在构建信息、profile 与依赖三处均被拒；同族 LWJGL 替换、
  Legacy Fabric 识别与现代 Fabric 控制组；BMCLAPI 只解析到官方发布方；锁定 BMCLAPI 时
  元数据不发出官方请求并 gated、授权后可用；锁定 BMCLAPI 时依赖文件全部暂停且不请求
  官方 Maven；安装与第二次零下载；下载失败保留原版、不写层、不报告成功且重试仍用
  0.20.1；就绪证据与缺库失败；旧版启动主类/参数/类路径/natives；预览与实例隔离。
- `tst_home` 57 项（含新增 2 项）：1.12.2 + Legacy Fabric 0.20.1 的下拉、预览、确认、取消
  （取消不写文件）；无适用发行版时保留选择且原版仍可安装；有发行版但配置取不到时预览说明
  原因、保留已选构建并禁用安装。
- 合入最新集成 `60961e59`（含 27、13、17、09/10 等）后 `./scripts/check.sh --quick`
  在 21 个套件上全绿：477 项通过、1 项真实材料用例默认跳过——readiness 37、gameruntime 21、
  catalog 15、launch 23、download 45、java 22、install 37、zip 11、accounts 8、auth 24、
  window 13、instances 14、import 13、importzip 16（1 跳过）、layers 8、quilt 22、
  legacyfabric 23、fabric 22、forge 24、optifine 22、home 57。

### 实机证据（Linux AMD64，2026-12-22）

完整记录与截图见 [`docs/evidence/25-legacy-fabric.md`](../../../docs/evidence/25-legacy-fabric.md)：
系统 Linux 7.3.9-1-cachyos x86_64；软件渲染 llvmpipe；Xvfb 26.1.0（工单 17 验证过的解包
二进制）独立显示 `:89`、`-nolisten tcp`；只读复用 14 的 Java 8（`1.8.0_202`）与 1.12.2
原版文件，产物与实例都在本工作树 gitignore 的 `build/real-legacyfabric/`，存档在实例目录。

- 官方 Meta：`/v2/versions/loader/1.12.2` HTTP 200（252 393 B，76 条）；0.20.1 构建信息与
  profile HTTP 200；`/loader/1.20.1` HTTP 400 + `[]`；`maven.legacyfabric.net` 302 →
  `repo.legacyfabric.net/legacyfabric/...`。
- 安装：`--loader legacyfabric:0.20.1`，1341 个文件（下载 12、复用 1329），下载 9.3 MB，
  49.4 s；Java 8 复用；版本目录 `versions/fabric-loader-0.20.1-1.12.2/`；原版目录未改写；
  清单 11 个加载器依赖 + 1 个启动器写入的层描述。实际来源「官方源 11 个，复用 1329 个」。
- 校验：`--verify --version-dir .../fabric-loader-0.20.1-1.12.2` 通过；版本 1.12.2、
  Java 1.8.0_202、游戏运行架构 x86_64 原生；提示「旧版启动参数」与
  「安装包含 Legacy Fabric 0.20.1（配置 fabric-loader-0.20.1-1.12.2）」。
- 启动：Xvfb `:89`，6.8 s 取得运行信号，进程存活（启动器 6.5 MB、游戏 427.4 MB），
  `--wait 80` 后停止（退出码 143）。命令行含 `KnotClient`、`fabric-loader-0.20.1.jar`、
  `intermediary-1.12.2.jar`、`lwjgl-2.9.4+legacyfabric.18.jar`、原版 `1.12.2.jar`、
  `-Djava.library.path=…/natives/fabric-loader-0.20.1-1.12.2-x86_64`、`-cp`；不含原版
  `lwjgl-2.9.4-nightly-20150209.jar` 与 natives 压缩包。游戏日志：`Loading Minecraft 1.12.2
  with Fabric Loader 0.20.1`、`Loading 4 mods`（fabricloader 0.20.1、mixinextras 0.5.5、
  java 8、minecraft 1.12.2）、`Setting user: Steve`、`LWJGL Version: 2.9.4+legacyfabric.17`、
  `Reloading ResourceManager: Default`、`OpenAL initialized.`、`Sound engine started`、
  `Created: 1024x512 textures-atlas`。
- 主菜单截图（左下 `Minecraft 1.12.2/Fabric`）：`docs/evidence/minecraft-1.12.2-legacyfabric-main-menu.png`；
  用 XTest 点击「Singleplayer」后进入「Select World」（Play Selected World / Create New
  World / Edit / Delete / Re-Create / Cancel），证明主菜单可交互：
  `docs/evidence/minecraft-1.12.2-legacyfabric-singleplayer.png`。
- 只读复用与隔离：14 的 `build/worktrees/ticket-14/build/legacy/{game,java}` 未改写；
  本次产物/实例/日志/截图都在 `build/real-legacyfabric/`（gitignore）；仓库不含 Mojang/
  Legacy Fabric 文件、Java 或加载器 jar。

### 待验证与边界

- 实机只覆盖 Linux AMD64、Minecraft 1.12.2、Fabric Loader 0.20.1 / Legacy 映射 1.12.2；
  1.12.2 之外的历史版本只通过列表/profile 解析与测试夹具覆盖，未实机启动，保持待验证。
- 未安装 Legacy Fabric API、未加载第三方模组；证明加载器与 Legacy 映射生效，不证明具体
  模组可用。
- 未验证 Windows、macOS、ARM64 原生/转译组合；Xvfb 无窗口管理器，真实桌面焦点/位置
  未验收。
- 首次启动的 Fabric 重映射会使主菜单出现变慢；第一次抓图停在 Mojang 启动画面，证据取
  已重映射后的第二次启动。

### 提交

- `17d25d0` 实现 Legacy Fabric 适配器、共享接线与测试。
- `87c0260` 合并当前集成 `a87a4036`（工单 14、Forge、Fabric 证据）到本分支。
- 证据文档、截图与本记录随其后的文档提交入库；最终 HEAD SHA 在回报中给出。
