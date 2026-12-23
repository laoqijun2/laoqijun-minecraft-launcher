# 14: 启动旧版正式版和快照

**What to build:** 玩家在同一版本列表中选择使用旧启动参数或历史资源规则的正式版与快照，系统按该版本要求准备并启动游戏。

**Blocked by:** 06

**Status:** ready-for-agent

**规格关联** 用户故事 3、4、6、26、57 · A02

- [x] 从官方清单选择代表性旧版正式版和快照，包括特殊版本标识，能预览、获取并准备各自的历史资源与原生库。
- [x] 用 1.12.2 等旧格式样例验证启动所需的参数、资源和 Java。另覆盖缺少 Java 声明的旧版本，有依据时匹配运行时，依据不足时提示缺项。
- [x] 老版本和现代版本可以交替启动，选择旧版不会覆盖现代实例的运行环境及配置。
- [x] 通过统一入口重放旧版、旧快照与现代版样例，核实实际启动的版本及资源可用性。对尚未进入游戏的组合保留待验证状态。

## Comments

### 实现（2026-12-22）

- 旧版元数据事实集中在 `src/legacy.h/.cpp`，只读版本描述，不重复现代/继承逻辑：`usesLegacyArguments`（`minecraftArguments` 字符串）、`splitArguments`（引号感知拆分）、`nativeClassifier`/`nativeDownload`（旧式 `natives` 映射 + `downloads.classifiers`，展开 `${arch}`：x86_64→64、x86→32，其他架构不猜）、`libraryArtifactPath`（artifact 优先，旧 classifier 原生库不误算成缺失 artifact，加载器层仍走 Maven 坐标）、`virtualAssets`/`mappedResources`、`javaFallback`。
- 启动（`src/launch.cpp`）：1.13 前描述没有 `arguments.jvm` 时补齐 `-Djava.library.path`、启动器品牌/版本与 `-cp`；`minecraftArguments` 按空白拆分后逐项展开 `${auth_player_name}`、`${version_name}`、`${game_directory}`、`${assets_root}`、`${assets_index_name}`、`${auth_uuid}`、`${auth_session}`、`${game_assets}`、`${user_properties}` 等；旧 classifier 原生库解压到实例 `.launcher/natives/<版本>/`；资源索引带 `virtual` 时把对象按索引名建立到 `assets/virtual/<索引>/`，带 `map_to_resources` 时建立到实例自己的 `resources/`；现代 `arguments` 与继承版本走原有路径（继承由工单 20 的 `mcmeta::resolveVersion` 提供，客户端 jar 取 `baseDirectory/baseId`）。
- 检查（`src/readiness.cpp`）：接受旧启动参数；核对客户端、artifact 依赖库、classifier 原生库、日志配置、资源索引与对象；旧资源布局给出“启动时建立目录”的明确提示；`id` 缺失/不安全仍报错。
- 安装（`src/install.cpp`、`src/catalog.cpp`）：安装清单与预览使用同一份 Java 兜底依据；classifier 的 `${arch}` 参与下载项选择；无法适用于本机架构的旧原生库单独说明；安装结果保留清单说明，玩家在完成页面也能看到。
- Java 兜底依据（唯一入口 `legacy::javaFallback`，工单 07 的 `readJavaRequirement` 已接入）：扫描官方清单全部 936 条记录，缺少 `javaVersion` 的只有 18 个版本（1.6、1.6.1–1.6.4 与 13w24a–13w38c，发布时间 2013-06-13 至 2013-09-20），全部使用 `minecraftArguments`；Mojang 启动器在清单开始提供 `javaVersion` 之前按默认 `jre-legacy`（Java 8）运行这些版本（[启动器元数据说明](https://wikivg.fentanylsolutions.org/index.php?oldid=54366&title=Launching_the_game)：「Once the Electron-based launcher released, the version manifest embedded a javaVersion key」）。代码与界面把这条路径标成“未声明、兼容兜底”，不当作版本声明的硬性要求。
- 界面：首页“安装 / 检查 / 启动”入口与命令行工具不需要为旧版单独分流；工单 11 的实例隔离、工单 17 的窗口策略沿用同一套流程。

### 测试

`./scripts/check.sh` 全绿 15 套件（含集成分支带来的 gameruntime/auth/loader 套件）：readiness 37、gameruntime 21、catalog 12、launch 19、download 29、java 20、install 28、zip 11、accounts 8、auth 24、window 13、instances 14、import 13、layers 6、home 47，合计 302 项。本工单新增/更新的定向用例：

- `tst_launch`：旧 `minecraftArguments` + classifier 原生库 + 缺失 artifact 不误报；`virtual` 资源布局建立 `assets/virtual/legacy/`；`map_to_resources` 建立实例 `resources/`。
- `tst_readiness`：1.12.2 旧格式可就绪；缺少 `javaVersion` 的 1.6.4 用兜底 Java 8 就绪且提示“未声明/兼容兜底”；只有 Java 17 时仍报需要 Java 8；缺少 classifier 原生库与 virtual 布局提示。
- `tst_install`：旧格式安装清单给出 Java 8 兜底说明、`${arch}` classifier 选入下载项、复用系统 Java 8、缺少 Java 8 且不允许下载时说明缺项。
- `tst_catalog`：1.6.4 预览显示 Java 8 兜底说明；本地 `legacy.json`（官方 109634 字节，SHA1 一致，带 `virtual`）预览报告旧布局与资源对象数。
- `tst_java`：07 的 `readJavaRequirement` 对 2013 年旧格式返回 Java 8 兜底、`declared=false`；无 `minecraftArguments` 的无声明描述仍不猜测。
- `tst_home`：`legacyAndModernVersionsLaunchAlternatelyWithoutSharingState`——同一首页先用现代版本启动，再切旧版（Java 8）启动，最后切回现代版；核对游戏收到的版本/资源参数、两个实例各自的目录，以及现代实例的 `saves/mods/config` 与旧版实例的存档在交替启动后保持原样。

### 实机证据（本机 Linux AMD64，2026-12-22，官方源）

统一入口 `tools/launcher-cli`（与界面共用安装/Java/检查/启动模块）；游戏数据、Java、日志与实例全部写本工作树忽略目录 `build/legacy/`，父级 `build/real-test` 只作为只读复用来源。

| 版本 | 安装 | 校验 | 实际启动 |
| --- | --- | --- | --- |
| 1.12.2（旧格式正式版） | 首次 1329 文件 / 172.4 MB；复用 1048、下载 281（65.4 MB，87.9 s）；下载 Java 8 `jre-legacy` 8u202。合并 gameruntime 后再次安装全部复用（0 下载、1329 项） | 通过；提示旧版启动参数与“本机 x86_64 原生” | Java 1.8.0_202；合并后最终代码复跑 4.5 s 运行信号；窗口 `WM_NAME="Minecraft 1.12.2"`、`WM_STATE=Normal`；截图确认主菜单（Singleplayer / Multiplayer / Options / Quit Game，左下 `Minecraft 1.12.2`） |
| 1.6.4（无 `javaVersion`，`virtual` 旧资源） | 617 文件 / 117.6 MB；复用 529、下载 88（16.0 MB，19.0 s）；复用 Java 8；合并后复跑全部复用 | 通过；提示“未声明 → 兼容兜底 Java 8（jre-legacy）”与 `assets/virtual/legacy/` 旧布局 | Java 1.8.0_202；合并后最终代码复跑 3.8 s 运行信号；窗口 `WM_NAME="Minecraft 1.6.4"`、`WM_STATE=Normal`；截图确认主菜单（左下 `Minecraft 1.6.4`） |
| 13w41a（旧快照，`virtual` 旧资源） | 624 文件 / 122.4 MB；复用 615、下载 9（9.8 MB，7.5 s）；复用 Java 8；合并后复跑全部复用 | 通过；提示旧版启动参数与 `virtual` 布局 | Java 1.8.0_202；合并后最终代码复跑 1.4 s 运行信号；窗口 `WM_NAME="Minecraft 13w41a"`、`WM_STATE=Normal`、`_NET_WM_STATE_FOCUSED`；截图确认主菜单（左下 `Minecraft 13w41a`） |
| 1.20.1（现代版本，交替回归） | 3632 文件 / 701.9 MB；全部只读复用父级已校验文件，下载 0 B，37.8 s | 通过；Java 17.0.21.1 | 在旧版之后启动；26.6 s 运行信号（软件渲染）；窗口 `WM_NAME="Minecraft* 1.20.1"`；截图确认辅助功能引导界面（旧版/现代交替启动不互相影响） |

- 1.12.2 的真实日志行：`Setting user: Steve` → `LWJGL Version: 2.9.4` → `Reloading ResourceManager: Default` → `OpenAL initialized.`/`Sound engine started` → `Created: 1024x512 textures-atlas`；1.6.4：`Setting user: Steve` → `LWJGL Version: 2.9.0` → `Reloading ResourceManager: Default` → `OpenAL initialized.`。现有运行信号在旧版上偏早（`Setting user`/`LWJGL Version` 在窗口前出现），本工单只记录事实，启动成功语义的收口留给工单 17；截图与窗口状态作为“已进入主菜单”的补充证据。
- 环境限制：软件渲染（llvmpipe）、`ALSOFT_DRIVERS=null`、离线身份下 Realms 授权失败与 `Narrator` 缺 flite 属预期，不影响进入主菜单。
- 与工单 19 的架构选择合并时补了一个旧版兼容点：少数旧描述给 macOS 专用条目也写了 `natives.linux` 映射（例如 1.12.2 的 lwjgl-platform 2.9.2-nightly、1.6.4 的 2.9.1-nightly-debug3）。官方启动器按 rules 跳过这些条目；`gameruntime::selectLibraries` 现在只在规则允许目标平台时把该库族计入必需项，缺少 classifier 文件的旧条目直接跳过，不再误报“缺少 linux/x86_64 原生库”。
- 证据文件（未提交，位于 gitignore 的 `build/legacy/evidence/`）：最终代码的 `1.12.2final*-window.png`、`1.6.4final-window.png`、`13w41afinal-window.png`、`1.20.1alt-window.png`，以及早期 `1.12.2-window.png`/`1.6.4b-window.png`/`13w41a-window.png` 和对应 `*.xprop`/日志。

### 待验证与边界

- 特殊版本标识：`3D Shareware v1.34` 只通过录制官方描述做预览/计划覆盖（`tst_catalog`），未在本工单安装或启动；它使用现代 `arguments` 与 Java 8，属现代格式组合。
- 其余 15 个缺少 `javaVersion` 的 2013 版版本（1.6–1.6.3、13w24a–13w38c）与 1.5.2 等 `map_to_resources` 旧版本只通过自动化样例验证规则；本机未逐个实机启动，保持待验证。
- 未覆盖 Windows/macOS、ARM64 原生或转译组合（分别属工单 32/34/19/29）；`extract.exclude` 的 `META-INF/` 由既有解压器统一跳过，其他 exclude 规则未使用。
- 继承版本（Forge/Fabric 等加载器层）由工单 20 的 `mcmeta::resolveVersion` 提供；本工单只保证旧参数语义作用在合并后的元数据上，加载器组合的实机启动归工单 20/22。

### 提交（ticket-14 分支）

- `b713c28` 旧版启动参数、classifier 原生库与旧资源布局的实现与测试。
- `4b3ccb3` 旧版安装说明、测试夹具与套件接线。
- `ffd9ee3` 合并 `spec/qt-launcher`@`c9078dc`，并把 `legacy::javaFallback` 接入工单 07 的 `readJavaRequirement`。
- `16d4a2c` 合并 `spec/qt-launcher`@`820c665`（18/19 与 loader 基础），旧版语义挂到 `gameruntime` 的统一运行架构计划上。
- `3dd2103` 旧版 classifier 在 rules/natives 不一致时的选择修正（macOS 专用条目不再误报 Linux 缺项）。
- 最终代码的定向验证：`./scripts/check.sh` 15 套件 302 项全绿；官方源 CLI 复核 1.12.2/1.6.4/13w41a/1.20.1 全部“校验通过”；1.12.2、1.6.4、13w41a 均用合并后的最终二进制实机进入主菜单，1.20.1 在旧版之后启动到辅助功能引导界面。

### 给合并代理的接线记录（工单 07/20）

- 工单 07 的 `readJavaRequirement` 已在本分支接入 `legacy::javaFallback`：`javaVersion.majorVersion < 1` 时，若 `legacy::javaFallback(description).applicable` 为真，填入 `major=8`、`component=jre-legacy`、`declared=false`、`basis` 并返回 true；否则维持原“无法确定”错误。
- 工单 20 的继承解析：本分支先 cherry-pick `c88864e`（提交 `8a592e0`），再合并 `spec/qt-launcher`（`c9078dc` → 合并提交 `ffd9ee3`；`820c665` → 合并提交 `16d4a2c`）；launch/readiness 使用 `mcmeta::resolveVersion`，旧版语义只消费合并后的 `QJsonObject`，不重复 resolver；`tests/layers.pro` 保留 `legacy.cpp` 链接。`8a592e0` 与 `c88864e` 内容等价（cherry-pick），merger 不要重复接线。
- 工单 19 的 `gameruntime::selectLibraries` 已接入 `launch.cpp` 的 library 循环、`readiness.cpp` 的 `FileCheck::dependencies()`、`install.cpp` 的 `buildInstallPlan()` library 循环；旧格式 classifier 由同一次选择产出，`${arch}` 按 `plan.gameArchitecture` 展开。launch 只把带 artifact 的现代 natives 放进 classpath，旧 classifier 原生库仅解压，与官方启动器一致。
