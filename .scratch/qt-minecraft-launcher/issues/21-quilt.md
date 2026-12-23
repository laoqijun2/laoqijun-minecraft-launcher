# 21: 安装 Quilt

**What to build:** 玩家为受支持的游戏版本选择 Quilt，确认包含所需运行时和依赖的清单后，能以 Quilt 身份启动该游戏实例。

**Blocked by:** 06

**Status:** ready-for-agent

**规格关联** 用户故事 15、23、24 · A01、B03

- [x] 依据 Quilt 自身的版本信息列出适用发行版，并明确所需 Java、依赖和可复用内容。无匹配时保留玩家选择并解释原因。
- [x] 一次确认后按允许的来源安装。某来源缺少 Quilt 资源时，准确指出缺项并遵守玩家的来源设置。
- [x] 从统一入口验证适配、缺包、恢复路径。恢复后启动的实例仍使用玩家选定的 Quilt 版本。
- [x] 选择一套可取得的兼容发行版实测进入游戏，记录 Quilt 加载生效的证据及平台信息。

## Comments

### 实现（2026-12-22）

- 适配器在 `src/quiltmeta.cpp`：`quiltLoaderCatalog` 读取官方 `meta.quiltmc.org/v3/versions/loader/<游戏版本>`，按版本号从新到旧排序列出 `x.y.z` 稳定版与 `-beta`/`-pre` 预发布版，推荐最新稳定版（2026-12-22 的 1.20.1 为 0.30.2），记录 `launcherMeta.min_java_version`，并在 `cache/quilt/` 缓存发行版列表、构建信息与安装配置；`resolveQuiltLoaderBuild` 读取 `/<游戏版本>/<构建>` 与 `/profile/json`，生成与 Fabric 相同的 `LoaderBuild`/`InstallPlan`，由 `loadLoaderCatalog`/`buildLoaderPlan` 按 `LoaderKind::Quilt` 分派，复用共享的 `installLoaderBuild` 与安装/实例/启动路径，没有另起安装器或第二套界面。
- 校验与来源：核对 `inheritsFrom`、主类与构建信息 `mainClass.client` 一致、profile 必须引用 `org.quiltmc:quilt-loader:<构建>` 与 `org.quiltmc:hashed:<游戏版本>`；依赖地址只接受 `https://maven.quiltmc.org/` 与 `https://maven.fabricmc.net/`。`quilt-loader` 与 `hashed` 的 SHA1/大小取自 Quilt 构建信息，其余依赖取官方 Maven 的 `.sha1` 文件，缺失/无效即失败。清单分 `Quilt Loader`、`Quilt 依赖库`、`加载器描述` 三类，并说明 QSL 与 Fabric API 等前置库不随加载器安装（工单 26）。
- 无匹配与错误：Quilt Meta 对未收录游戏版本返回 404、或列表为空时保留游戏版本选择并说明「没有适用于 Minecraft … 的发行版」；构建/配置取不到、父版本或主类不符、依赖坐标缺失、地址不在官方 Maven、缺 SHA1 时都在写入任何加载器文件前失败，不退回只装原版再当成 Quilt 成功。
- 来源设置：实测 BMCLAPI 的 `quilt-meta/v3/versions/loader/1.20.1`、`maven/org/quiltmc/quilt-loader/...jar.sha1` 与 `maven/net/fabricmc/intermediary/...jar.sha1` 均为 HTTP 404；`sourceProvidesCategory` 把 `Quilt Loader` 与 `Quilt 依赖库` 标为 BMCLAPI 不提供。自动模式即使首选 BMCLAPI 也只把 Quilt 文件解析到官方发布方（不向 BMCLAPI 发请求），实测安装汇总为「官方源 14 个，复用 3632 个」并单列本地写入的 1 个层描述；锁定 BMCLAPI 时该类别进入工单 09 的缺项暂停/恢复路径。Quilt Meta/构建信息/安装配置取数当前与 Fabric 相同直连官方发布方并缓存回落，合并 09 后是否受锁定元数据策略约束取决于共享取数接缝。
- 界面与 CLI：版本浏览器加载器下拉框同时列出 Fabric 与 Quilt 构建（`fabric|构建`、`quilt|构建`），预览/确认用共享 loader 字段并分别显示 Fabric API / QSL 前置库说明；无适用发行版时状态行保留选择并解释原因，原版仍可安装；预览失败时保留已选 Quilt 构建并禁用安装。`launcher-cli --loader quilt[:构建]` 复用既有解析与 `installVersion`，帮助文本已更新。
- 共享接缝：`versionmeta.cpp` 的 `detectLoader` 增加 `org.quiltmc:quilt-loader`，就绪证据、实例默认名与启动流程自动识别 Quilt；`LoaderInstallResult` 增加来源计数/逐文件结果，`installVersion` 把加载器下载计入实际来源与换源文件（`tst_fabric` 回归通过）。

### 测试

- `tests/tst_quilt.cpp`（22 项）配 `tests/fixtures/quilt/`（2026-12-22 抓取的真实 Quilt Meta 列表/0.24.0 与 0.30.2 构建信息和 profile/官方 Maven `.sha1`）：发行版排序与推荐 0.30.2、预发布与 Java 要求、404/空列表/取数失败原因、缓存回落；真实 profile 的 14 个依赖与具体 SHA1/大小、12 个未声明大小、可复用统计、显式 0.24.0 与默认 0.30.2；错误父版本/主类/加载器或 hashed 坐标/非官方 Maven/缺 `.sha1` 被拒；层继承与 Quilt 识别；`installVersion` 安装与原版复用、第二次零下载、下载失败不报安装成功且重试仍为 0.24.0、来源汇总包含官方 Maven 下载；就绪证据与缺库失败、启动主类/类路径/`--version`；预览与实例隔离；BMCLAPI 首选时 Quilt 文件只发往官方 Maven。
- `tests/tst_home.cpp` 新增 2 项：真实版本浏览器选择 Quilt、预览/确认/取消与不写文件；没有适用发行版时保留版本选择并解释原因、原版仍可安装；配置不可用时保留已选 Quilt 构建并禁用安装。
- 相关回归：`tst_fabric` 21、`tst_layers` 8、`tst_install` 26、`tst_download` 29；`./scripts/check.sh` 全部 17 个套件通过（合计 338 项：32+21+11+16+29+20+26+11+8+24+13+14+13+8+22+21+49）。

### 真实证据（Linux AMD64，2026-12-22）

完整记录见 [docs/evidence/21-quilt.md](../../../docs/evidence/21-quilt.md)。

- 上游核对：`/v3/versions/loader/1.20.1` HTTP 200 返回 313 个构建（最新稳定 0.30.2，预发布 0.31.0-beta.9）；`/1.20.1/0.24.0` 与 `/profile/json` HTTP 200，profile 主类 `KnotClient`、14 个依赖；1.8.9 返回 404。BMCLAPI 的 quilt-meta 与 Quilt/Fabric Maven 路径 404。
- 真实安装（CLI 统一入口，`--loader quilt:0.24.0`，只读复用 `build/real-test/game` 与 `build/real-test/java`）：3647 个文件（下载 15 = 14 个官方 Maven 依赖 + 1 个本地层描述、复用 3632），用时 21.3 s，实际来源「官方源 14 个，复用 3632 个」；`--verify` 通过，输出「安装包含 Quilt Loader 0.24.0（配置 quilt-loader-0.24.0-1.20.1）」。
- 缺项恢复：删除层描述与 `quilt-loader-0.24.0.jar` 后以同一 `--loader quilt:0.24.0` 重装，下载 2、复用 3645，仅补缺失加载器 jar 并重写层描述；恢复后仍为玩家选定的 0.24.0，`--verify` 通过。
- 真实启动（Xvfb :93，1280x720x24，llvmpipe；工单 17 的 Xvfb 二进制；独立 auth 文件；`--wait 50 --width 854 --height 480`）：7.1 s 取得运行信号，主菜单窗口 `Minecraft 1.20.1` 截图；游戏日志 `[04:46:45] Loading Minecraft 1.20.1 with Quilt Loader 0.24.0`、`Loading 4 mods` 中 `Quilt Loader | quilt_loader | 0.24.0 | Quilt`、`Plugin Types: {quilted_fabric_loader=[Fabric], quilt_loader=[Quilt, Builtin]}`、`Service=Knot/Quilt Env=CLIENT`；实际命令行主类 `org.quiltmc.loader.impl.launch.knot.KnotClient`、`--version quilt-loader-0.24.0-1.20.1`，类路径含 `quilt-loader-0.24.0.jar`、`hashed-1.20.1.jar`、`intermediary-1.20.1.jar`。

### 未验证与交接

- 实机只覆盖 Linux AMD64 + Minecraft 1.20.1 + Quilt Loader 0.24.0（原生 x86_64 Java 17，离线身份，Xvfb 软件渲染）；默认最新稳定版 0.30.2 只在夹具/单元测试中核对，未实机启动；未安装模组或 QSL/Fabric API；未测 Windows、macOS、ARM64、旧版游戏或其他 Quilt 构建。
- 「Quilt 加载生效」由 Quilt Loader 自身日志、Mod Table、Knot 主类与启动命令行确认；无第三方模组运行证据。Xvfb 无窗口管理器，窗口管理语义见工单 17；游戏在 `--wait 50` 后由启动器停止（退出码 143）。
- 锁定来源（工单 09）的 Quilt 缺项暂停/本地补件/临时换源与锁定元数据策略尚未在本分支端到端演练，需在 09 合入集成点后复验。
- 真实产物都在已忽略的 `build/quilt-test/`；证据截图在 `docs/evidence/minecraft-1-20-1-quilt-main-menu.png` 与 `docs/evidence/minecraft-1-20-1-quilt-onboarding.png`。
