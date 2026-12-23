# 15: 启动远古 Alpha 和 Beta

**What to build:** 玩家可以按官方清单中的历史标识安装并启动远古 Alpha 与 Beta，遇到设备或历史资源限制时能判断缺项。

**Blocked by:** 14

**Status:** ready-for-agent

**规格关联** 用户故事 5、6、31、57 · A02

- [x] 分别选择一款清单内远古 Alpha 和 Beta，预览保留其原始标识，按版本实际需要准备 Java、资源、原生库和启动方式。
- [x] 两类代表版本均能从独立实例发起启动，历史资源的处理不改变现代实例的内容。
- [x] 模拟必要文件失效或本机没有可用运行环境，指出具体缺项并保留已取得的有效内容，不误报启动成功。
- [x] 从统一入口重复上述检查并记录可复现的版本及平台信息。验证游戏可交互时才能将相应组合标为已实测。


## Comments

### 实现（2026-12-22）

- 代表版本：官方清单 `a1.2.6`（`old_alpha`，元数据 SHA1 `1c888e4d8aed380db25aeb3835f5918297bb5e3a`）与 `b1.7.3`（`old_beta`，SHA1 `44f6969326bd45aa00dcd3c4ca3a7c05ebb24c04`），都使用 `pre-1.6` 资源索引（SHA1 `3d8e55480977e32acd9844e545177e69a52f594b`）、`net.minecraft.launchwrapper.Launch` 主类、`${auth_player_name} ${auth_session} --gameDir ${game_directory} --assetsDir ${game_assets}` 与 Java 8（`jre-legacy`）。`tests/fixtures/catalog/b1.7.3.json` 是按官方响应原样保存的元数据夹具（仅调整字段顺序与格式），`a1.2.6.json` 沿用既有夹具。
- 选择与预览：版本列表的「远古 Alpha / 远古 Beta」筛选、原始标识（`a1.2.6`、`b1.7.3`）与 Java 8 预览使用既有 `previewVersion` 路径；`tst_catalog` 用官方夹具核对两版本的类型、标识、客户端大小、9 个依赖库、pre-1.6 索引与 `map_to_resources` 说明；`tst_home` 驱动真实版本浏览器筛选并核对标题、类型与 Java 8 预览。
- 安装/检查：复用 14 的旧启动参数、classifier 原生库与 Java 兜底路径。官方描述已声明 Java 8，因此按「版本声明使用 Java 8」处理（不误标成 2013 年无声明兜底）。`tst_install` 用官方 `a1.2.6` / `b1.7.3` 描述构建安装计划：480 项（1 版本描述 + 1 客户端 + 9 依赖库 + 1 资源索引 + 468 个去重后的资源对象），重复的 `jinput-platform` classifier 不重复安装；`tst_readiness` 用同形状样例核对 Java 8、`map_to_resources`、缺原生库/资源对象/客户端、只有 Java 17 与元数据缺失/截断时的具体缺项，且校验不改动已取得的有效文件。
- 启动方式：继续使用 14 的旧参数、`-cp`、`-Djava.library.path=`、classifier 原生库解压与 `map_to_resources` 资源映射。
- 远古版本独立实例（`src/legacy.*`、`src/launch.cpp`）：`pre-1.6` 版本忽略 `--gameDir`，把存档/配置写到默认 home 下的 `.minecraft`（macOS 为 `Library/Application Support/minecraft`，Windows 读 `%APPDATA%`；Mojira MCL-1394 / MCL-3577）。本机 home 只读时 b1.7.3 原会报 `The working directory could not be created: ~/.minecraft`。`legacy::usesPre16Assets` 识别这类版本后，启动器把进程的 `-Duser.home`、`HOME` 与 `APPDATA` 指向实例内 `.launcher/legacy-home`，并让 `.minecraft`（以及 macOS 默认目录）指向实例根目录，使 `options.txt`、`saves`、`stats`、资源等落在各自实例内；链接建立失败（如无权限 Windows）时回落为实例内真实目录，仍与其他实例隔离。1.12.2/1.6.4/13w41a 等非 pre-1.6 版本不改写 home。
- 运行信号（`src/launch.cpp`）：旧格式版本不再用 `Setting user:`/`LWJGL Version` 等前置行触发 Running。依据 14 的 1.12.2/1.6.4/13w41a 日志与本工单 Alpha/Beta 实机日志，确认这些版本在窗口/输入与资源初始化之后都会输出 `Starting up SoundSystem...`，因此旧版只认该初始化后信号；未知旧版没有命中时保守按启动失败（带日志片段）报告，不会先报运行成功再触发隐藏/退出。现代 1.20.1 的 `textures/atlas/blocks.png-atlas` 规则保持不变。`tst_launch` 覆盖：前置行后初始化失败不出现 Running/Exited；`Starting up SoundSystem...` 触发 Running；缺启动参数时在创建 Java 进程前指出缺项。
- 启动信号边界：`Starting up SoundSystem...` 早于主菜单完全交互约数秒，属于「已开始初始化并进入运行」的保守信号；可交互性由实机截图与点击后界面变化单独确认。

### 测试

本分支在合入最新集成（含 14/17/19/20/22 等）后，定向套件：`catalog 13`、`launch 27`、`readiness 40`、`install 32`、`java 20`、`layers 8`、`home 52`，全部通过。新增/更新用例：

- `tst_catalog::previewsAlphaAndBetaWithOfficialMetadataAndMappedResources`：官方 a1.2.6/b1.7.3 预览保留标识、类型、Java 8、客户端大小、9 个依赖库、pre-1.6 索引、资源对象数与 `map_to_resources` 说明。
- `tst_home::catalogOffersAlphaAndBetaProfilesWithTheirOriginalIds`：真实版本浏览器按 `old_alpha`/`old_beta` 筛选并选择 a1.2.6/b1.7.3，核对标题、类型与 Java 8 预览。
- `tst_readiness::alphaAndBetaVersionsAreReadyWithJava8AndMappedResources`、`alphaBetaMissingFilesAndRuntimeAreDiagnosedWithValidContentKept`：Java 8/映射资源就绪；缺原生库、缺资源对象、只有 Java 17、元数据缺失/截断的具体缺项与有效文件保留。
- `tst_install::officialAlphaAndBetaPlansKeepLegacyIdentityAndJava8`：官方两版本的计划条目（480/468/9 去重）；`alphaInstallWithoutJava8KeepsVerifiedGameFiles`：只有 Java 17 且禁止下载时指出 `Java 8` 缺项，并保留已校验的客户端、索引与资源对象。
- `tst_launch`：`legacyPreludeAloneThenFailureIsNotReportedAsRunning`、`legacyInitializationSignalCountsAsRunning`、`alphaAndBetaProfilesUseOfficialArgumentsAndIsolatedHome`（a1.2.6/b1.7.3 官方参数、classpath、`-Duser.home` 与实例内 `.minecraft` 重定向、`APPDATA`/`HOME`）、`pre16InstancesKeepSeparateResourcesAndHome`、`legacyMetadataWithoutLaunchArgumentsFailsBeforeStartingJava`；既有 1.12.2/13w41a/1.5.2 用例改用实机确认的旧版信号并核对 1.12.2 不改写 home。

### 实机证据（本机 Linux AMD64 CachyOS 7.3.9，x86_64，Qt 6.12.1，2026-12-22）

统一入口：`build/cli/launcher-cli`（与界面共用安装/Java/检查/启动模块）。游戏文件、Java、实例、日志与截图都写入本工作树忽略目录 `build/t15/`；Java 8 与复用文件只读来自 `build/worktrees/ticket-14/build/legacy/{java,game}`；游戏根目录为 `build/t15/alpha-game`、`build/t15/beta-game`；隔离显示为 `:92` 上的 `Xvfb`（`build/worktrees/ticket-17-validation/build/xvfb/usr/bin/Xvfb`，同一次 bash 作业内启停，无系统安装）。

| 版本 | 安装 | 校验 | 实际启动（Xvfb :92） |
| --- | --- | --- | --- |
| a1.2.6 | 首次 480 文件 / 47.3 MB（下载 46、复用 434、下载 19.5 MB / 15.3 s，官方源）；最终二进制重跑全部复用 480 个 | 通过；提示旧版启动参数、`map_to_resources` 与 x86_64 原生；Java 1.8.0_202 | 运行信号 +10.3 s；窗口 `WM_NAME="Minecraft"`、子窗口 `Minecraft Minecraft Alpha v1.2.6`；菜单截图确认 Singleplayer / Multiplayer / Mods and Texture Packs / Options；用 XTest 点击 Singleplayer 后进入 `Select world` 界面（证明可交互） |
| b1.7.3 | 首次 480 文件 / 47.6 MB（下载 46、复用 434、下载 19.8 MB / 10.5 s，官方源）；最终二进制重跑全部复用 480 个 | 通过；同上，客户端大小 1465375 B；Java 1.8.0_202 | 运行信号 +8.5 s；子窗口 `Minecraft Minecraft Beta 1.7.3`；菜单截图确认 Singleplayer / Multiplayer / Mods and Texture Packs / Options... / Quit Game；点击 Singleplayer 后进入 `Select World`（Play Selected World / Create New World，证明可交互） |

- 证据文件（未提交，位于 `build/t15/evidence/`）：`alpha-final-menu.png`、`alpha-final-after-click.png`、`alpha-final-window.xprop`、`alpha-final-title.xprop`、`beta-final-menu.png`、`beta-final-after-click.png`、`beta-final-window.xprop`、`beta-final-title.xprop`、`*-windows.txt`；安装/校验/启动/隔离日志在 `build/t15/logs/final-*`。
- 独立实例与隔离：`alpha-final`、`beta-final` 各有自己的 `resources/`、`options.txt`、`saves/`、`.launcher/natives/<版本>-x86_64` 与 `.launcher/legacy-home/.minecraft -> <实例根目录>`；游戏根目录只有 `assets/libraries/versions`，没有生成 `resources/` 或 `assets/virtual/`。再次启动 Alpha 与 Beta 前后，预置的现代实例标记 `build/t15/instances/modern-check/{saves/marker.dat,mods/marker.jar,config/marker.cfg}` 内容保持不变；同版本两个实例的 resources/home 互不影响由 `tst_launch` 覆盖。
- 缺项诊断（均为统一入口实跑，退出码 1，日志无 Running）：
  - 无 Java：`--verify` 输出「请选择有效的 Java 运行时或可执行文件」；`--launch` 输出「找不到 Java 运行时 /nonexistent/java」且不创建游戏进程。
  - 只有 Java 17：Alpha/Beta `--verify` 均输出「游戏需要 Java 8，当前为 17.0.21.1」。
  - 缺元数据：b1.7.3/a1.2.6 副本删除版本 JSON 后 `--verify` 输出「找不到版本描述，请选择 versions 下的版本文件夹」；`--launch` 输出「找不到或无法读取 .../a1.2.6.json」。
  - 缺客户端：Alpha 输出「缺少或无法读取 a1.2.6.jar」/「启动所需文件缺失：a1.2.6.jar」；Beta 输出「缺少或无法读取 b1.7.3.jar」/「启动所需文件缺失：b1.7.3.jar」。
  - 缺历史资源对象：删除 `icons/icon_16x16.png` 对应对象后，`--verify` 输出「缺少或无法读取 icons/icon_16x16.png」，`--launch` 在创建 Java 进程前输出「旧版资源对象缺失：icons/icon_16x16.png」。
  - 以上失败副本中其余已校验文件保持不变（`--verify` 报 479 个文件；客户端/索引/资源仍在），自动化的 Java 8 缺项用例也核对已下载客户端、索引与资源对象保留。
- 复现命令（工作树根目录）：
  ```sh
  ./build/cli/launcher-cli --install a1.2.6 --game-root build/t15/alpha-game \
    --reuse-root ../ticket-14/build/legacy/game --java-root ../ticket-14/build/legacy/java \
    --cache build/t15/catalog --source official
  ./build/cli/launcher-cli --verify a1.2.6 --game-root build/t15/alpha-game \
    --java ../ticket-14/build/legacy/java/jre-legacy-linux/bin/java
  ./build/t15/run-launch.sh a1.2.6 alpha-final build/t15/alpha-game alpha-final 25 427 239
  ```
  Beta 同理替换为 `b1.7.3`/`beta-game`/`beta-final`；`build/t15/run-launch.sh` 与窗口/点击脚本是未提交的隔离验证工具。

### 待验证与边界

- 本工单把 Linux AMD64 的 `a1.2.6` 与 `b1.7.3` 记为已实测（安装、校验、启动到主菜单、点击 Singleplayer 进入世界选择界面）；其余 59 个旧 Alpha/Beta 标识只通过官方清单与夹具/规则覆盖，未逐个安装启动，保持待验证。
- Windows/macOS 的 home 重定向路径（`%APPDATA%`、`Library/Application Support/minecraft`）只在代码中按平台实现，未在真实 Windows/macOS 上验证；Windows 无符号链接权限时回落到实例内真实目录的路径也未实机验证。ARM64/转译下的旧版组合未验证（属 19/32/33/34）。
- 图形界面首页点击启动 Alpha/Beta 的完整流程未单独实机验收；版本浏览器筛选与预览由 `tst_home` 驱动真实控件验证，实际启动走与首页共用的 CLI/启动模块。旧版的运行信号早于主菜单完全可交互数秒，可交互性以截图与点击结果为准。
- 离线身份下 Alpha/Beta 日志中的 `Failed to add pack.mcmeta` / `READ_ME_I_AM_VERY_IMPORTANT`、`MinecraftResources` 的 S3 请求失败、手柄枚举 NPE 与 ALSA/无音频设备为非致命项，不影响进入主菜单；截图与点击结果已确认。
- 证据截图与日志是忽略目录下的本地产物，未提交二进制文件。

### 提交（ticket-15 分支）

- `332cf86` 合入已验证的工单 14 依赖（`c434a96`），解决 `.pro`、`catalog.cpp`、`launch.cpp` 冲突。
- `7d3a5c7` 合入最新集成分支（`d0f87cc`，含 14/17/19/20/22 与 17 的现代运行信号），保留旧版/现代两套信号。
- `f63b6e8` 本工单实现、测试、官方 b1.7.3 夹具与 README 说明。
- 验证方式：先按 TDD 加入旧版前置行失败、home 重定向、官方 Alpha/Beta 预览/计划/诊断用例并观察到失败，再实现；最终重建 `build/cli`、`build/app` 并运行上述定向套件。

### 集成回归与 QA 修复（2026-12-22 下午）

- 合入最新集成 `31e9fbe`（含 09/10/24/25/27/28/35/17 等）后，全量 HomeTests 曾出现堆内存损坏（glibc `malloc(): smallbin double linked list corrupted` / `unaligned tcache chunk detected`，随后 SIGABRT 并挂起）。QA（qa-home-lifetime）定位到两处独立的真实生命周期问题：
  1. `CatalogDialog::reloadLoaders()` 的后台 worker 捕获 `this` 读取 `config.fetch/config.cache`，而版本浏览器是 `WA_DeleteOnClose`；关闭窗口时取数仍在途中会读已释放的对话框。已采用 QA 提交 `78dffee` 的值捕获修复（后台只携带 `fetch`/`cache` 副本），并合入门控回归 `closingVersionBrowserWhileLoaderFetchIsInFlightDoesNotCrash`。
  2. `Home` 成员按逆序析构，`GameLauncher launcher` 在 `failureReport`/`issues` 之后销毁；销毁首页时若游戏进程仍在收尾，`QProcess::finished -> handleFinished -> phaseChanged(Failed)` 仍会回调 `Home::showPhase` 写已释放的失败报告。已采用 QA 提交 `fbfa945`：在 `Home::~Home()` 开头 `disconnect(&launcher, nullptr, this, nullptr);`，并合入真实回归 `closingHomeWhileLaunchIsRunningDoesNotTouchDestroyedState`（先失败一次，再启动无启动标记的常驻进程，销毁首页；修复前可复现同样的 glibc abort）。
- 同时合入 QA 的安装测试等待修复 `cd5cbef`（`installEntryDownloadsManagedVersion` 等待 `installStatus` 到「已安装」后再断言库/资源文件，避免并发下载竞态）与 `76516d8` 的模态窗口等待修复。
- 测试语义保持严格：旧版成功路径的假 Java 输出真实后置标记 `Starting up SoundSystem...`（`tst_launch` 旧版成功用例与 `tst_home` 的 `fakeRuntime`），另有独立失败回归证明仅前置行不触发运行：`tst_launch::legacyPreludeAloneThenFailureIsNotReportedAsRunning`（前置 `Setting user:`/`LWJGL Version:` 后初始化失败，要求无 Running/Exited，只报 Failed）与 `tst_home::legacyPreludeOnlyFailureKeepsWindowWithoutRunning`（旧格式 1.12.2 + Java 8，三种窗口偏好下都显示「启动失败」、保留窗口、无 Hide/Quit 意图）。`legacyStartMarkers` 仍只有 `Starting up SoundSystem...`，未放宽。
- 最终全量 `./scripts/check.sh`（23 个套件）在 `48edd2c` 上通过（`build/t15/logs/check-final5.log`）：Readiness 40、GameRuntime 21、Catalog 16、Launch 28、Download 47、Java 22、Install 40、Zip 11、Accounts 8、Auth 24、Window 13、Instances 14、Import 13、ImportZip 16（1 skipped）、Layers 8、Quilt 22、LegacyFabric 23、Fabric 22、LiteLoader 18、Forge 24、OptiFine 22、Home 63、MirrorAuth 5。此前一次全量运行曾命中集成中 LiteLoader 测试的 `args.txt` 写入竞态（单独与重跑均通过），与 15 无关。HomeTests 另在合入 QA 修复后连续多次单独运行（63 项）无崩溃；去掉成功 `fakeRuntime` 的 SoundSystem 行、让 `legacyAndModern...` 走 Failed 路径的对照运行 2 次也通过（61 项），证明析构修复本身有效。
- 本工单早期实现提交 `f63b6e8` 的定向套件计数（catalog 13、launch 27、readiness 40、install 32、java 20、layers 8、home 52）为合入 31e9fbe 之前的数据；最终口径以 `48edd2c` 的 23 套件为准。
- 后续提交：`1d9c00c` 合入 78dffee；`03c56fe` 增加 Home 成功/失败运行信号回归并调整成功假 Java；`a4b9c18` 合入 cd5cbef；`c9aba64` 本分支等价 Home 析构修复（后与 QA `fbfa945` 去重）；`64b4b14` 合入 fbfa945；`0f4ba55` 合入 91a15da；`48edd2c` 合入最终集成 31e9fbe。
