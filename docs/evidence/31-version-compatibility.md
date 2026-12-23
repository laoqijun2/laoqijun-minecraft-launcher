# 工单 31：全版本检查与兼容记录（六平台方案核对）

记录时间：2026-12-22（审查修复批次的最终台账见 1、2、6 节）。范围：只读、有界的六平台方案检查器、可回填的兼容证据台账与可复现命令行。本报告最初为 `task-48` 预备实现，随后在集成根 `dd680157` 上复跑；**审查修复批次在 `f519709` 之后按同一冻结输入补录工单 33/28 的实测组合并重跑，最终统计以本版为准**（证据台账 19 条、已实测 9、待验证 4,737）。仍保持未完成的部分是工单 32–34 的真机验收（ARM64/Windows/macOS）与部分待确认分类，见文末。实现与自动化在 `3211c36`、`fe6b157`；文档初稿在 `e756c74`；本批次补充 33/28 实测证据、最终台账与统计更新。没有推送、没有提交任何游戏/Java/加载器二进制。

## 1. 实际运行结论（冻结输入 + 证据台账）

复现命令（本工作树根目录）：

```sh
ROOT=/path/to/minecraft-launcher
./build/cli/launcher-cli --compat-check \
  --catalog-cache "$ROOT/build/spec-evidence/full-catalog/cache" \
  --catalog-index "$ROOT/build/spec-evidence/full-catalog/catalog-index.json" \
  --catalog-snapshot "$ROOT/build/spec-evidence/full-catalog/catalog-snapshot.json" \
  --aux-dir "$ROOT/build/spec-evidence/full-catalog/aux-assets-java" \
  --workspace-root "$ROOT" \
  --evidence docs/evidence/31-compat-evidence.json \
  --report build/spec-evidence/ticket-31/report.json \
  --now 2026-12-22T06:00:00Z
```

- 输出摘要同时保存在 `build/spec-evidence/ticket-31/summary.txt`（忽略目录）；完整报告 `report.json` 的旧基线为 32,576,740 字节 / 5,616 条记录（SHA1 `3e60f078…`），仓库不提交报告本体。
- **审查修复批次最终复跑（2026-12-22，最终集成点之后）**：补录工单 33 的 `1.17.1`/`1.21.11`/`26.4.1`（Linux AMD64，Java 16/21/25）与工单 28 的 `Forge 47.2.18 + OptiFine HD_U_I6` 组合后，以同一命令、同一冻结输入重跑 `--compat-check`：`build/spec-evidence/ticket-31/report.json` 为 **5,616 条**；报告内容包含 `inputs.evidence.path` 的台账绝对路径，因此 SHA1 随运行目录变化：审查修复工作树内为 **32,437,022 字节 / SHA1 `02248e1ce90d5e3c06a390825a315bfeb1d44464`**，最终集成根（`/path/to/minecraft-launcher`）内为 **32,436,995 字节 / SHA1 `1dce8751c86370264ce2d1bcca2020277a04b9d1`**；两份报告除该绝对路径字段外逐字节一致，各自两次独立进程运行一致；证据台账 **19 条**，精确匹配 19 条、未匹配 0 条。总状态：待验证 **4,737**、已知兼容限制 **870**、输入缺失 **0**、已实测 **9**（全部 Linux AMD64 原版；组件 54 条中 9 已实测、42 待验证、3 已知限制；清单外实验版 1 已实测、1 待验证）。与上一版（4,740 / 6）相比，`1.17.1`、`1.21.11`、`26.4.1` 的 Linux AMD64 组合由待验证转为已实测（Linux AMD64 待验证 930→927、已实测 6→9），其余目标状态与已知限制不变。
- 工单 33 的跨平台原生库族修复（仅当原生库族在 ≥2 个平台提供原生库时才把缺本平台分类器判为缺项）继续生效：`org.lwjgl:lwjgl-vulkan` 只在 macOS 声明 natives，不再算作 Linux/Windows 的缺项，因此 Windows AMD64 与 Linux AMD64 的方案可生成数各为 **936**；`native-coverage-ambiguous` 待验证原因为 **121**（剩余全部在 macOS：AMD64 119 条来自 `lwjgl-freetype:3.3.3` 的 `natives-macos-patch` 等无法识别架构后缀的分类器/`text2speech`，ARM64 2 条来自 `text2speech`）。ARM64/Windows/macOS 真机验收仍属工单 32–34，本复跑不替代。
- **官方冻结清单**：936 个版本（release 105 / snapshot 770 / old_beta 26 / old_alpha 35），清单获取时间 `2026-12-22T05:13:54Z`，完成时间 `2026-12-22T05:15:03Z`，实时复核 `2026-12-22T05:15:02Z`，latest `release=26.4.1`、`snapshot=26.4.1`。
- **输入校验**：936/936 版本描述 SHA1/JSON/id 校验通过（24,617,318 B）；58/58 唯一资源索引通过 SHA1/大小/对象表校验（20,838,263 B）；Java `all.json` 读取成功（8 个平台键、37 条运行时）；下载项声明 54,734 个 artifact、9,856 个 classifier、822 个日志配置全部有效（0 个无效）；证据台账 19 条。
- **组合完整性**：6 个目标 × 936 个版本 = **5,616 条组合记录**；唯一组合键 5,616、缺失 0、重复 0、`complete=true`；12 个含空格的官方标识原样保留。
- **实际状态**（只按当前规则与证据台账，不把未实测写成已实测）：

| 目标 | 待验证 | 已知兼容限制 | 输入缺失 | 已实测 | 方案可生成 | 需本机 Java | 官方 Java 可用 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Windows AMD64 | 936 | 0 | 0 | 0 | 936 | 0 | 936 |
| Windows ARM64 | 936 | 0 | 0 | 0 | 136 | 0 | 341 |
| Linux AMD64 | 927 | 0 | 0 | 9 | 936 | 0 | 936 |
| Linux ARM64 | 66 | 870 | 0 | 0 | 66 | 66 | 0 |
| macOS AMD64 | 936 | 0 | 0 | 0 | 817 | 0 | 936 |
| macOS ARM64 | 936 | 0 | 0 | 0 | 244 | 0 | 341 |
| **合计** | **4,737** | **870** | **0** | **9** | **3,135** | **66** | **3,490** |

- 限制代码计数（仅原版矩阵）：`native-libraries-missing=870`、`translation-unsupported=870`、`official-runtime-missing=2,126`。
- 待验证原因计数（仅原版矩阵）：`native-coverage-ambiguous=121`、`translation-unconfirmed=1,490`（`native-coverage-ambiguous` 在工单 33 修复后由 341 降为 121，见下节复跑）。
- **已实测官方原版（9）**：`1.20.1`、`1.12.2`、`1.6.4`、`13w41a`、`a1.2.6`、`b1.7.3`、`1.17.1`、`1.21.11`、`26.4.1`，全部为 `linux-amd64 / x86_64 / native`；这是证据台账里已有的 Linux AMD64 实机结果，不是本次检查新启动的游戏。
- **组件（加载器与 OptiFine）**：54 条（9 个兼容定义 × 6 目标），已实测 9（全部 Linux AMD64），待验证 42，已知兼容限制 3（基础版本 1.12.2/1.10.2 在 Linux ARM64 不可用），其余目标的实机证据仍缺。新增的 `forge-optifine` 是工单 28 的 Forge 47.2.18 + OptiFine I6 组合。
- **清单外实验版**：2 个版本单独记录（12 条目标组合）；`1.19_deep_dark_experimental_snapshot-1` 在 Linux AMD64 已实测，`1_16_combat-6` 仅预览识别、6 个目标全部待验证。官方清单计数保持 936，不被清单外样例改变。
- **代表样例**：13 个（远古 Alpha/Beta、旧/新正式版、旧/新快照、含空格特殊标识、本地实验版，覆盖 Java 8/16/17/21/25），每个样例列出六个目标中是已实测、待验证、已知限制还是输入缺失。
- 证据匹配：19 条台账记录全部精确匹配（9 原版 + 9 组件 + 1 清单外），未匹配 0。

### 1.1 输入缺失、已知兼容限制与待验证的区分

- **已知兼容限制（870，全部 Linux ARM64）**：版本描述为目标平台声明了原生库但没有 arm64 产物（旧 LWJGL 2、LWJGL 3.2.x/3.3.3、jinput、text2speech 等），Linux ARM64 没有系统级 x64 转译（工单 19），`all.json` 也没有 `linux-arm64` 平台键。每条记录给出缺少的库族与可行替代（改用 x86_64 设备/主机，或等待/提供该架构原生库/兼容库）；不把“缺官方 Java 运行时”本身当作物理不兼容。
- **缺官方运行时（2,126）**：Windows/macOS ARM64 各有 595 个版本没有官方运行时（`jre-legacy` 552 + `java-runtime-alpha` 25 个声明版本，加 18 个未声明、按工单 14/15 兜底 Java 8 的版本）；Linux ARM64 936 个版本都没有平台键。记录明确写成“用户可选择本机运行时/兼容库”的替代，只在方案确实可用时计入 `planAvailable`（Linux ARM64 的 66 个为本地 ARM64 Java + 已验证 LWJGL 3.3.1 兼容库）。
- **官方运行时覆盖**：Windows/macOS ARM64 各 341 个可用（306 个直接命中 + 35 个 `java-runtime-beta` 无 arm64 条目、按同主版本回退到 `java-runtime-gamma` 17）；x86_64 三个目标 918 个声明 + 18 个兜底全部可用。
- **待验证原因**：
  - `translation-unconfirmed=1,490`：ARM64 Windows/macOS 上旧版本确实缺少 arm64 原生库，但基线对 Windows ARM64（需 Windows 11 build ≥ 22000 的 x64 模拟）和 macOS ARM64（需已安装 Rosetta 2）的转译能力保持 `Unknown`；需要在目标设备确认转译后再定方案，或改用 x86_64 目标（Windows ARM64 800 条、macOS ARM64 690 条）。其中 Windows ARM64 136 个、macOS ARM64 244 个版本的原生库与官方运行时齐备，方案可生成，同样待实机验证。
  - `native-coverage-ambiguous=121`（工单 33 修复后；此前为 341）：统一库选择规则不再把“只有 macOS 声明 natives 的库族”当作 Linux/Windows 的必需原生库；剩余的模糊覆盖全部在 macOS，源自“无法识别架构后缀的分类器”或条件原生声明，在核对官方启动器行为或实机确认前不判成已知不兼容，保持待验证并保留精确缺项：
    - macOS AMD64 119 个：`1.20.5` … `26.1-snapshot-7` 的 117 个版本 `org.lwjgl:lwjgl-freetype:3.3.3` 只有 `natives-macos-arm64` 与 `natives-macos-patch`（后者架构后缀 `patch` 无法识别，不能直接当作 x64 原生库，也不能当作缺失），以及 `1.19.3-rc1/rc2` 的 `com.mojang:text2speech:1.13.9` 没有 macOS 原生声明；
    - macOS ARM64 2 个（同一批 `text2speech` 版本）。
    - 已随工单 33 解决：`26.2-snapshot-1` … `26.4.1` 的 `org.lwjgl:lwjgl-vulkan` 只在 macOS 声明 natives，Windows/Linux AMD64 与 ARM64 不再因此判成缺项或保留待验证原因（修复后方案可用且按 `native` 核对；未实测所以仍为待验证）；Linux ARM64 的 `lwjgl-vulkan` 相关记录与 870 个明确缺项同时出现，状态仍按已知限制计。
    - 后续建议：核对官方启动器对 `natives-macos-patch` 与 `text2speech` 条件声明的实际处理，收敛统一 `selectLibraries` 的“必需库族”判定，再以目标平台实机证据回填；本次不把 119/2 个版本写成方案可用或已知不兼容。

### 1.2 规则核对细节（来自实际解析，不是预设样例）

- **原文统计**：现代 `arguments` 587 个、旧 `minecraftArguments` 349 个（合计 936，缺参数 0）。现代参数按目标平台求值：例如 `1.20.1` 在 Linux/Windows AMD64 取到 6 个游戏参数、2 个 JVM 参数；macOS AMD64 额外命中 `osx` 与 `osx/x86_64` 两条规则（4 个 JVM 参数），macOS ARM64 只命中 `osx`（3 个）；依赖 `features` 的规则（demo、自定义分辨率、快速播放）不计入，单独记数；936 个版本没有未知占位符。旧版参数用与启动器相同的引号感知拆分。
- **Java 需求**：918 个版本声明组件与主版本，18 个未声明版本（`1.6`–`1.6.4`、`13w24a`–`13w38c`）按工单 14/15 的有据规则兜底 `jre-legacy` / Java 8，并单独标注 `declared=false` / `basis=legacy-java-fallback`；本批 Java 主版本分布（Linux AMD64 记录）：8×570（552 声明 + 18 兜底）、16×25、17×144、21×119、25×78。
- **资源索引**：`modern` 807、`virtual` 35（`legacy` 索引）、`map_to_resources` 94（`pre-1.6` 索引）。每条记录记录索引 id、声明 SHA1/大小/URL、实际 SHA1/大小、对象数/对象大小合计、布局与本地缓存来源（`url-to-local` 或 `asset-index-map`）。**没有下载资源对象本体**，只核对索引声明与对象表结构/大小合计。
- **下载项声明**：客户端、每个依赖库 artifact、旧式 classifiers 与日志配置的 `sha1/size/path/url` 逐项校验；客户端/索引/库/日志文件本体均未下载。
- **依赖库与原生库**：直接复用 `gameruntime::planGameRuntime` / `selectLibraries`（与就绪检查、安装、启动同一条规则）与 `verifiedNativeFallbacks`（工单 19 核实的 7 个 LWJGL 3.3.1 Linux ARM64 产物）；`a1.2.6`–`1.20.1` 的 66 个 Linux ARM64 版本靠这 7 个兼容库补齐，`runtimeMode=compatible-native`。旧 `natives` 映射 + `${arch}` 与旧布局走 `legacy`/`gameruntime` 同一入口。
- **特殊标识**：12 个含空格标识原样出现在清单、记录键、样例与证据中，例如 `3D Shareware v1.34`、`1.14 Pre-Release 1`。
- **来源与输入指纹**：清单 SHA1 `25d4dc261aa72ffd55db2ee31a812a27f18a4540` / SHA256 `c0109981c28bc3dca2790ebd751521c88d773b998c581f1288fe9ecb1cc093c5`；`catalog-index.json` SHA1 `b48b326617cc7dc03881f12ed7e349bf0162d5fc`、`catalog-snapshot.json` SHA1 `4ed176b65f523c894162222964bd48e908f0ebca`（两者 `matchesFrozenManifest=true`）；`url-to-local.json` SHA1 `a3889938e2ad1b1eb9414e77795b1f9e6a661a64`（59 条映射）、`asset-index-map.json` SHA1 `c7220c53cb7105b07de2205179a2b5b8a8ead4ed`、`java-runtimes-summary.json` SHA1 `979fe44a9e1ddf96ad157fdac7689516a168e1a8`、Java `all.json` SHA1 `0d928e40da1139593e5d251f289778fcb307c1c4` / SHA256 `d0794062ccedfff76e04156cec2ca9b659582dffc15b8e346ecacaba029f1d50`。完整逐条 SHA1、本地路径与证据键在完整报告的每条记录及 `inputs` 中；输入缓存与报告都在被忽略的 `build/` 下。

## 2. 证据台账与精确组合

`docs/evidence/31-compat-evidence.json`（SHA1 `faeab4b67609e3f500353e2c4fa9f9786f123ba5`、SHA256 `97a69a58676652e6483745ba0a9992479983d82028d46d5f66ea377a8c392b8f`，schema `qt-minecraft-launcher/compat-evidence/1`，19 条记录）只登记**已在目标环境进入可交互界面并核实组件**的精确组合，或带明确限制与可行替代的已知不兼容结果。组合键由 `kind`、游戏版本、组件（如有）、目标平台/架构、游戏进程架构、运行方式（`native` / `compatible-native` / `translated`）、Java 主版本与组件共同确定；同一版本的不同平台/Java/运行方式分别保存。

### 2.1 已实测官方原版（9 条；全部 Linux AMD64 / x86_64 / native）

| 版本 | Java（实际运行版本） | 实际来源方式 | 依据与可交互观察 | 证据出处 |
| --- | --- | --- | --- | --- |
| `1.20.1` | 17 / `java-runtime-gamma`（17.0.21.1） | `official` | CLI 与真实界面分别启动真实 1.20.1 + Java 17；主菜单截图，点击辅助功能引导 Continue 后菜单可交互；`--verify` 通过；工单 19 复跑 `x86_64（原生）` | 工单 02/05/06/14/18/19 Comments；`docs/spec-status.md`；`docs/evidence/19-arm64-game-runtime.md`；`minecraft-1-20-1-main-menu.png`、`minecraft-1-20-1-gui-main-menu.png`、`minecraft-1-20-1-onboarding.png` |
| `1.12.2` | 8 / `jre-legacy`（1.8.0_202） | `official` | 1329 文件 / 172.4 MB；旧参数与 classifier 原生库；Xvfb 窗口 `Minecraft 1.12.2`，截图确认主菜单 | 工单 14 Comments；`docs/spec-status.md` |
| `1.6.4` | 8 / `jre-legacy`（1.8.0_202，未声明 → 兜底） | `official` | 617 文件 / 117.6 MB；`virtual` 旧布局；窗口 `Minecraft 1.6.4`，截图确认主菜单 | 工单 14 Comments；`docs/spec-status.md` |
| `13w41a` | 8 / `jre-legacy`（1.8.0_202） | `official` | 624 文件 / 122.4 MB；`virtual` 布局；窗口 `Minecraft 13w41a`，截图确认主菜单 | 工单 14 Comments；`docs/spec-status.md` |
| `a1.2.6` | 8 / `jre-legacy`（1.8.0_202） | `official` | 480 文件 / 47.3 MB；`pre-1.6` map_to_resources 与隔离旧版 home；窗口 `Minecraft Alpha v1.2.6`，XTest 点击 Singleplayer 进入 Select world | 工单 15（候选 `f63b6e8`）Comments；未提交证据在 `build/t15/evidence/` |
| `b1.7.3` | 8 / `jre-legacy`（1.8.0_202） | `official` | 480 文件 / 47.6 MB；同 Alpha；窗口 `Minecraft Beta 1.7.3`，点击 Singleplayer 进入 Select World | 工单 15（候选 `f63b6e8`）Comments；未提交证据在 `build/t15/evidence/` |
| `1.17.1` | 16 / `java-runtime-alpha`（16.0.1） | `official` | 3,080 文件 / 399.1 MB（下载 302、复用 2,778）；Xvfb :84 启动 23.9 s 取得运行信号；截图确认主菜单，XTEST 点击 Singleplayer 打开 Create New World（未创建世界） | 工单 33 准备性实测（task-49）；`docs/evidence/33-linux-validation.md`；`linux-1.17.1-java16-*.png` |
| `1.21.11` | 21 / `java-runtime-delta`（21.0.13.1） | `official` | 4,657 文件 / 526.0 MB（下载 4,459、复用 198）；首次引导点 Continue；启动 14.7 s 取得运行信号；XTEST 点击 Singleplayer 打开 Create New World（Game / World / More，未创建世界） | 工单 33 准备性实测（task-49）；`docs/evidence/33-linux-validation.md`；`linux-1.21.11-java21-*.png` |
| `26.4.1` | 25 / `java-runtime-epsilon`（25.0.5.1） | `official` | 5,474 文件 / 584.9 MB（下载 937、复用 4,537）；Vulkan 初始化失败后回退 OpenGL/llvmpipe；启动 17.8 s 取得运行信号；点击 Singleplayer 打开 Create New World（未创建世界） | 工单 33 准备性实测（task-49）；`docs/evidence/33-linux-validation.md`；`linux-26.4.1-java25-*.png` |

### 2.2 组件（模组加载器 / OptiFine；9 条已验证，全部 Linux AMD64 / x86_64 / native）

| 组件与构建 | 游戏版本 | Java | 实际来源方式 | 组件生效证据（已进入可交互界面） | 出处 |
| --- | --- | --- | --- | --- | --- |
| Fabric Loader 0.20.1 | 1.20.1 | 17 / `java-runtime-gamma` | `official` | 日志 `Loading Minecraft 1.20.1 with Fabric Loader 0.20.1`、`Loading 4 mods`；主菜单截图；`--verify` 提示加载器 | 工单 20；`minecraft-1-20-1-fabric-main-menu.png` |
| Quilt Loader 0.24.0 | 1.20.1 | 17 / `java-runtime-gamma` | `official` | 日志 `Loading Minecraft 1.20.1 with Quilt Loader 0.24.0`、`Service=Knot/Quilt`；KnotClient 主类与类路径；主菜单截图 | 工单 21；`docs/evidence/21-quilt.md`；`minecraft-1-20-1-quilt-main-menu.png`、`...-onboarding.png` |
| Forge 47.4.32 | 1.20.1 | 17 / `java-runtime-gamma` | `official`（安装器阶段另需 Temurin 17 经典 zlib） | `BootstrapLauncher`、`--launchTarget forgeclient`；主菜单左下 `Forge 47.4.32 · Minecraft 1.20.1 · MCP 20230613.114413`、含 Mods；XTEST 点掉引导后菜单可交互 | 工单 22；`forge-1-20-1-main-menu.png`、`forge-1-20-1-onboarding.png` |
| NeoForge 47.1.106 | 1.20.1 | 17 / `java-runtime-gamma` | `bmclapi+official-pgp`（元数据/安装器/74 库经 BMCLAPI；官方 `.sha1` 不可达，安装器用 NeoForged 官方 PGP 签名核对；安装期运行用 Temurin 17.0.21.1） | 日志 `NeoForge mod loading, version 47.1.106`、`NeoForge v47.1.106 Initialized`；主菜单含 Mods、左下 `NeoForge 47.1.106` / `Minecraft 1.20.1` | 工单 23；`docs/evidence/23-neoforge.md`（根 `31e9fbe` 之后随 NeoForge 合并）；`neoforge-1-20-1-main-menu.png`、`...-onboarding.png` |
| LiteLoader 1.12.2-SNAPSHOT | 1.12.2 | 8 / `jre-legacy` | `official+bmclapi`（发布方 `dl.liteloader.com` HTTP 500；清单与 jar 经 BMCLAPI 镜像，jar MD5 与发布方 Jenkins 产物一致；1 个文件换源） | `Loading tweak class ... LiteLoaderTweaker`、`Bootstrapping LiteLoader 1.12.2`、`PREINIT/INIT/POSTINIT`；窗口 `Minecraft 1.12.2`；点击 Singleplayer 进入 Select World | 工单 24；`docs/evidence/24-liteloader.md`；`minecraft-1-12-2-liteloader-*.png` |
| LiteLoader 1.10.2（稳定版） | 1.10.2 | 8 / `jre-legacy` | `official+bmclapi`（官方 201 + BMCLAPI 1 + 本地层 1） | `Bootstrapping LiteLoader 1.10.2`、`Discovered 0 total mod(s)`；窗口 `Minecraft 1.10.2`；点击 Singleplayer 进入 Select World | 工单 24；`docs/evidence/24-liteloader.md`；`minecraft-1-10-2-liteloader-*.png` |
| Legacy Fabric 0.20.1（Fabric Loader 0.20.1 + `net.legacyfabric:intermediary:1.12.2`） | 1.12.2 | 8 / `jre-legacy` | `official` | 日志与主菜单左下 `Minecraft 1.12.2/Fabric`；实际主类 `KnotClient`、类路径含 fabric-loader 0.20.1 / intermediary 1.12.2 / lwjgl 2.9.4+legacyfabric.18；点击 Singleplayer 进入选择世界 | 工单 25；`docs/evidence/25-legacy-fabric.md`（根 `31e9fbe` 已含）；`minecraft-1.12.2-legacyfabric-*.png` |
| OptiFine HD_U_I6（`OptiFine_1.20.1_HD_U_I6`） | 1.20.1 | 17 / `java-runtime-gamma` | `local-package`（玩家从官网取得的本地包；未登记自动来源） | 官方包 SHA1 `227914ab…` 手动接续；主菜单与 Video Settings 显示 `OptiFine HD I6 Ultra`；日志 `OptiFineTweaker` / `ClassTransformer` / `OptiFine ZIP file` | 工单 27；`docs/evidence/27-optifine.md`；`27-optifine-main-menu.png`、`27-optifine-video-settings.png` |
| **Forge 47.2.18 + OptiFine HD_U_I6**（`forge-optifine` / `47.2.18+HD_U_I6`） | 1.20.1 | 17 / `java-runtime-gamma`（Forge 安装器用 Temurin 17.0.21.1） | `official + local-package`（Forge 安装器与依赖来自官方 Maven；OptiFine 为玩家本地包） | 官方 Forge 47.2.18 安装器安装版本目录；官方 OptiFine 安装器在隔离目录生成 6,638,739 B 库（SHA1 `7e880974…`）并放入实例 `mods/`，原存档与无关模组保留；Xvfb :87 启动后主菜单显示 `Forge 47.2.18` / `2 mods loaded`，**XTEST 点击 Options → Video Settings** 显示 `OptiFine HD I6 Ultra`；日志 `OptiFineTransformationService.onLoad`、`OptiFine ZIP file` 指向实例 mods、`Base resource not found` 为 0 | 工单 28；`docs/evidence/28-optifine-combinations.md`；`28-forge-optifine-main-menu.png`、`28-forge-optifine-video-settings.png` |

- 组件记录的 `version` 是兼容的游戏版本、`component` 是组件族/名称/构建；`evidence.build` 记录实际核实的构建标签。每个已实测组件在其它 5 个目标上仍是 `pending-verification`（`component-evidence-missing`，`planAvailable=false`，离线官方原版清单不含加载器依赖/安装器/启动行为）；Linux ARM64 上基础版本 1.12.2/1.10.2 的 3 个组件组合继承基础版本的 `known-limitation`。只有 `1.10.2` 原版本身仍待验证，但 `1.10.2 + LiteLoader 1.10.2` 是已实测的精确组合。`forge-optifine` 是独立精确组合，不与单纯 Forge 或独立 OptiFine 互相替代；其其它 5 个目标均待验证。
- **没有**伪造 NeoForge/Legacy Fabric/OptiFine 的其它平台或版本实测：对应组合明确列为待验证；这些组件的其它游戏版本不在本次离线兼容定义表中（由各自官方发行信息与工单 26/28 处理）。

### 2.3 清单外实验版（单独记录，不改变官方计数）

- `1.19_deep_dark_experimental_snapshot-1`（`catalog-external`，Linux AMD64 / x86_64 / native，Java 17 / `java-runtime-gamma`，`official`）：官方 ZIP `1_19_deep_dark_experimental_snapshot-1.zip`（7,717 B，仅版本描述）由工单 13 导入，按包内声明地址准备 1,325 项，Xvfb :94 启动 9.5 s 取得运行信号并截图到标题界面（`Minecraft Deep Dark Experimental Snapshot 1`）；工单 13 Comments / `docs/spec-status.md`。
- `1_16_combat-6`：工单 13 只预览识别包内描述，没有实机启动；6 个目标全部 `pending-verification`。
- 两者都不在官方 936 条清单内，报告 `totals.officialVersions` 仍为 936；`samples` 中作为“本地实验版（清单外）”单列。

### 2.4 代表样例（13 个）与实机证据缺口

| 样例 | 类别 | Java | 参数格式 | 已实测目标 | 仍缺实机证据的目标 |
| --- | --- | ---: | --- | --- | --- |
| `a1.2.6` | 远古 Alpha | 8 | `minecraftArguments` | `linux-amd64` | 其余 5 个（Linux ARM64 已知限制） |
| `b1.7.3` | 远古 Beta | 8 | `minecraftArguments` | `linux-amd64` | 其余 5 个（Linux ARM64 已知限制） |
| `1.12.2` | 旧正式版（旧格式） | 8 | `minecraftArguments` | `linux-amd64` | 其余 5 个（Linux ARM64 已知限制） |
| `1.6.4` | 旧正式版（未声明 Java） | 8（兜底） | `minecraftArguments` | `linux-amd64` | 其余 5 个（Linux ARM64 已知限制） |
| `1.20.1` | 新正式版 | 17 | `arguments` | `linux-amd64` | 其余 5 个 |
| `26.4.1` | 最新正式版 | 25 | `arguments` | `linux-amd64` | 其余 5 个（Linux ARM64 已知限制；未验证 Vulkan 桌面 GPU 与 `default-user-jvm`） |
| `1.17.1` | 正式版（Java 16） | 16 | `arguments` | `linux-amd64` | 其余 5 个（Linux ARM64 已知限制；ARM64 需确认转译/自备 Java） |
| `1.21.11` | 正式版（Java 21） | 21 | `arguments` | `linux-amd64` | 其余 5 个（Linux ARM64 已知限制；macOS AMD64 的 freetype 待确认） |
| `13w41a` | 旧快照 | 8 | `minecraftArguments` | `linux-amd64` | 其余 5 个（Linux ARM64 已知限制） |
| `24w14potato` | 新快照 | 17 | `arguments` | 无 | 全部 6 个（Linux ARM64 已知限制） |
| `3D Shareware v1.34` | 特殊标识（空格） | 8 | `arguments` | 无 | 全部 6 个（Linux ARM64 已知限制） |
| `1.14 Pre-Release 1` | 特殊标识（空格） | 8 | `arguments` | 无 | 全部 6 个（Linux ARM64 已知限制） |
| `1.19_deep_dark_experimental_snapshot-1` | 本地实验版（清单外） | 17 | 不适用（ZIP 导入） | `linux-amd64` | 其余 5 个 |

每个样例的 `targetStatuses` 精确列出 6 个目标的状态，`lacksRealEvidence` 列出尚未实机验证的目标；`components` 另列加载器/OptiFine 的兼容版本与缺口。

**证据强度（仅截图到主菜单 vs 点击交互）**：台账的 `evidence.interactive=true` 只表示“在目标环境进入可交互界面”，不自动等同于保留了点菜单的交互证据。逐条区分：

- **有 XTEST 点击交互证据**：`1.20.1`（点辅助功能引导 Continue 后主菜单）、`a1.2.6`/`b1.7.3`（点 Singleplayer → Select World）、`Forge 47.4.32`/`NeoForge 47.1.106`（点掉引导）、`LiteLoader 1.12.2-SNAPSHOT`/`1.10.2`（点 Singleplayer → Select World）、`Legacy Fabric 0.20.1`（点 Singleplayer → 选择世界）、`forge-optifine 47.2.18+HD_U_I6`（点 Options → Video Settings，显示 `OptiFine HD I6 Ultra`）、`1.17.1`/`1.21.11`/`26.4.1`（点 Singleplayer → Create New World）。
- **仅主菜单/标题界面截图证据**：`1.12.2`、`1.6.4`、`13w41a`、`Fabric Loader 0.20.1`、`Quilt Loader 0.24.0`、独立 `OptiFine HD_U_I6`、`1.19_deep_dark_experimental_snapshot-1`。它们仍记为已实测进入主菜单/标题界面，但本报告不把它们写成“已点击菜单验证交互”；`26.4.1` 的 Vulkan 桌面 GPU 路径、`arguments.default-user-jvm` 与 33 的 ARM64 也仍未验证。

## 3. 缺件、损坏、架构不匹配、覆盖保护与状态持久化

实现公开接口：`runCompatCheck(options)` 返回完整报告与摘要（只读，不写文件）；`recordCompatResult(ledgerPath, record, options)` 做严格校验与原子回填。CLI 的 `--compat-check` / `--compat-record` 与 `tests/tst_compat.cpp` 调用同一条应用接缝（`compat.h`）。确定性测试（`tst_compat`，13 项通过，0 跳过；0.7 秒量级的合成批次 + 官方缓存存在时约 4–6 秒的实际 5,616 扫描）覆盖：

| 场景 | 行为与断言 |
| --- | --- |
| 正常组合 | 九个维度逐项核对；六目标从同一份版本描述按目标规则求值；无证据时只能是 `pending-verification`（不会合成 `verified`）；没有输入缺失。 |
| 版本描述缺失 / 不可读 / 非 JSON / SHA1 不符 / id 不符 | 该版本 6 个组合全部 `input-missing`，输入缺失代码分别为 `metadata-missing` / `metadata-unreadable` / `metadata-invalid-json` / `metadata-sha1-mismatch` / `metadata-id-mismatch`，详情带版本标识、路径、声明/实际 SHA1；其余版本继续；不可信元数据下其它维度标 `checked=false`，id 不符但 JSON 可信时其它维度仍核对。 |
| 下载项声明损坏 | 依赖库 artifact 的 sha1/size/path/url 无效 → `download-item-invalid`（`downloadItems.problems` 给出库名与字段）；资源索引、依赖库、参数、Java 仍继续核对。 |
| 资源索引缺失 / SHA1 不符 / 非 JSON / 对象表非法 / totalSize 不符 / 旧布局冲突 / 未声明 | 分别为 `asset-index-missing`（带声明 URL 与已尝试路径）、`asset-index-sha1-mismatch`、`asset-index-invalid-json`、`asset-index-objects-invalid`（带坏项数）、`asset-index-total-mismatch`、`asset-index-layout-conflict`、未声明时 `asset-index-missing`；单项失败仍完成依赖库/参数/Java 检查并继续其它版本。 |
| Java 清单缺失 / 非 JSON | 需要查询官方运行时的目标（x86_64 与 Windows/macOS ARM64）记 `java-catalog-missing` / `java-catalog-invalid` 并保持 `officialRuntime.checked=false`；Linux ARM64 本来没有平台键，不据此判输入缺失，仍按 `official-runtime-missing` 给出本机 Java 替代。 |
| 架构不匹配 / 转译 | 依赖库规则按目标平台与游戏运行架构求值（OS + arch）；缺少“目标平台已声明但没有该架构”与“仅其它平台声明/无法识别分类器”分开；Linux ARM64 无转译是 `known-limitation`；Windows/macOS ARM64 未确认转译是 `pending-verification`；证据台账中 `platform/architecture/gameArchitecture/runtimeMode` 与目标/原生架构不一致（含非 ARM64 记 `translated`、ARM64 原生记 `x86_64`）一律拒绝。 |
| 证据精确附着 | 同版本不同目标、不同 Java、不同运行方式分别匹配；Java 或运行方式不一致时**不附着**并进入 `evidenceWarnings`（`java-mismatch` / `architecture-or-runtime-mismatch`），对应组合仍待验证；`known-limitation` 证据附着后限制/替代进入记录，`planAvailable=false`。 |
| 台账回填与覆盖保护 | 同一组合相同内容重复回填不改写文件；不同内容默认拒绝（错误提示 `--replace` 且说明其它组合不会改动）；显式 `--replace` 只替换目标组合，另一组合的 JSON 对象逐字段保持原值；同版本不同 Java 组合分别保存且键唯一；损坏台账拒绝写入且不覆盖原文件；非法记录（未知目标、平台/架构/游戏架构/运行方式不一致、未知状态、verified 缺 `interactive/report/sourceMode/javaVersion/observation`、known-limitation 缺 `limitation/alternative`、component 缺组件信息、Java 主版本 0）全部拒绝且文件字节不变。 |
| 状态证据持久化 | `recordCompatResult` 写入后台账重新读取，`runCompatCheck` 精确匹配并保持 `verified`；再次读取同一份台账结果一致；与当前方案 Java 不一致的旧证据保留为未匹配警告，不误改其它组合。 |
| 整体输入完整性 | 缺清单、清单非 JSON、清单 SHA1/SHA256 或版本数与 `catalog-index.json`/`catalog-snapshot.json` 不一致、版本标识重复、显式 `catalog-index.json` 缺失、证据台账不存在/损坏/记录无效：整体失败并在错误中给出原因/第几条，不产生半套 5,616 记录。 |
| 只读与可复现 | 两次检查的报告（compact JSON）与摘要完全一致；`generatedAt` 可由 `--now` 固定；输入缓存、附加缓存、清单、台账的文件树在检查前后逐文件 SHA1 不变、无新增文件；完整报告 32,576,740 B 在不同进程间 SHA1 一致（`3e60f078…`），`compatible-native` 库族顺序已排序并重建说明。 |

CLI 记录示例（可复制到忽略目录或显式 `--ledger`）：

```sh
./build/cli/launcher-cli --compat-record path/to/result.json \
  --ledger build/spec-evidence/ticket-31/ledger-copy.json [--replace] \
  [--now 2026-12-22T06:00:00Z]
```

记录 JSON 的形状与 `docs/evidence/31-compat-evidence.json` 的 `records[]` 相同（`kind/version/component/target/platform/architecture/gameArchitecture/runtimeMode/java/status/evidence`）；`--compat-record` 打印写入的组合键与记录总数，冲突/非法时退出码非 0 且不改写台账。自动化测试直接调用同一 `recordCompatResult` 覆盖上述全部拒绝与保护路径；实际命令行冒烟见第 5 节。

## 4. 测试与构建

- `tests/tst_compat.cpp`（`tests/compat.pro`，独立套件，`scripts/check.sh` 已加入 `compat` 行）**13 项通过、0 失败、0 跳过**：六目标规则求值、歧义原生覆盖、精确证据附着、缺件/损坏/架构不匹配、Java 清单缺失、台账校验/覆盖隔离/持久化、真实证据台账与样例覆盖、整体完整性失败、只读确定性、官方缓存存在时的实际 5,616 扫描（本机运行，0 跳过；无缓存环境自动 `QSKIP`）。
- **最终根 `ea05abf`（含最终工单 15 根 `3cd03b7`、工单 30）后的完整回归**（全部构建 `-j2`，与 `scripts/check.sh` 相同的 26 个套件，逐套件构建并运行）：应用 `local-launcher` 与命令行 `launcher-cli` 均构建成功；**26 套件、580 项通过、0 失败、1 项跳过**（仅 `tst_importzip` 需要真实实验版包/网络的可选材料用例跳过）。分套件：`readiness 40`、`gameruntime 21`、`catalog 16`、`launch 28`、`download 47`、`java 22`、`install 42`、`zip 11`、`accounts 8`、`auth 24`、`window 13`、`instances 14`、`import 13`、`importzip 16（1 跳过）`、`layers 8`、`quilt 22`、`legacyfabric 23`、`fabric 22`、`liteloader 18`、`forge 24`、`neoforge 16`、`optifine 22`、`moddeps 25`、`compat 13`、`home 67`、`mirror_auth 5`。其中 `tst_home`/`tst_install`/`tst_launch`/`tst_readiness`/`tst_catalog` 同时回归了最终工单 15 的 Alpha/Beta 测试与根合入的 LiteLoader/Legacy Fabric/NeoForge/工单 26/35 等测试。
- 合并最终工单 15 时，`tests/tst_install.cpp` 出现两处 `catalogFixture` 辅助函数（候选导入与最终 15 各一份，被自动合并保留）；该编译错误在合并后首轮回归中暴露并已在本提交去重，`tst_install` 复跑 42 项通过，其余套件未受影响。`tst_compat` 在两次根合并后均通过；实际 5,616 扫描在 `31e9fbe`、`7ebb98d` 与最终 `3cd03b7` 合并后的 CLI 上复跑得到同一份报告 SHA1 `3e60f078…`。
- 补充说明：`compat` 行设置 `LAUNCHER_COMPAT_OFFICIAL_DIR` 后实际 5,616 扫描与合成测试都运行（13 项、0 跳过）；在 `scripts/check.sh` 的默认环境下，若工作区没有 `build/spec-evidence/full-catalog` 该可选用例会 `QSKIP`（1 项跳过），不影响合成规则测试。本工作树会自动回落到根工作区冻结缓存 `build/spec-evidence/full-catalog`，因此本次全套运行中 `compat` 含实际扫描。
- **审查修复批次全套回归**：`./scripts/check.sh` 通过 **28 套件、610 项通过 + 1 项按设计跳过（`importzip` 真实材料可选用例）、0 失败**；相关套件：`forge 26`、`importzip 17（1 跳过）`、`fabric 23`、`liteloader 19`、`optifinecombo 10`、`compat 13`（含实际 5,616 扫描，19 条台账全部匹配）、`install 42`、`home 75`。本批次新增/加强的回归包括：Forge/NeoForge 共享发布在库内容冲突或移动失败时保留旧版本与旧库；重复实验版导入失败/取消/切换后建实例失败时保留旧托管树、旧实例与存档；安装结果在加载器失败/本地补件/换源时统一统计与摘要；NeoForge 47.1.56+I6 兼容判定与组合安装成功/失败保留；1.20 I5_pre3 等官方已知冲突；以及下载本地补件写入前建立目标目录（在加载器失败回归中暴露）。
- 证据台账与 `docs/evidence/31-version-compatibility.md` 为纯文本；`build/spec-evidence/full-catalog/`、`build/spec-evidence/ticket-31/`、测试日志均在 `.gitignore` 的 `build/` 下，不提交缓存、报告、截图、游戏/Java/加载器文件。

## 5. 实际命令行冒烟（台账回填与保护）

本节是上一批次（台账 15 条时）的冒烟记录；当前台账 19 条（新增 33/28 的记录已通过 `--compat-record` 校验写入），回填/覆盖保护逻辑不变。以下为当时在忽略目录复制台账并提取 `1.20.1 / linux-amd64` 记录后实际执行的结果（记录与输出保存在 `build/spec-evidence/ticket-31/`，不提交）：

| 步骤 | 命令要点 | 实际结果 |
| --- | --- | --- |
| 同内容重复回填 | `--compat-record smoke-same.json --ledger ledger-smoke.json` | 退出 0；「证据记录未变化，台账保持不变：`vanilla:1.20.1` / `linux-amd64` / `x86_64` / `native` / `java:17:java-runtime-gamma`（共 15 条）」；台账 SHA1 不变 |
| 同组合不同内容，无 `--replace` | `--compat-record smoke-changed.json --ledger ledger-smoke.json` | 退出 1；「同一组合已有不同的结果记录（…）；如确认覆盖请显式使用 `--replace`，其他组合不会被改动」；台账 SHA1 不变 |
| 架构不匹配记录 | `--compat-record smoke-invalid.json`（把 architecture 改成 arm64） | 退出 1；「待记录的结果无效：architecture=arm64 与 target=linux-amd64 不一致（应为 amd64）」 |
| 显式覆盖 | 追加 `--replace` | 退出 0；「已覆盖同一组合结果：…（共 15 条）」；逐条比较 15 条中只有该组合变化，其余 14 条与原台账完全一致 |

相同路径与保护规则由 `tst_compat` 的台账测试在临时目录内重复覆盖（不依赖忽略目录）。

## 6. 提交、合并与后续（交接）

- `52b122a`：按指令导入工单 15 独立实测候选 `f63b6e84ddd27fd5312c4b5106e67b1a0f03884f`（仅 `tests/tst_install.cpp` 一处冲突保留双方测试辅助函数；源码/夹具/测试与候选一致）。
- `3211c36`：只读六平台方案检查器 `src/compat.*`、证据台账 `docs/evidence/31-compat-evidence.json`、`tests/tst_compat.cpp` / `tests/compat.pro`、CLI `--compat-check` / `--compat-record`、`launcher.pro` / `tools/cli.pro` / `scripts/check.sh` 接入。
- `fe6b157`：`compatible-native` 库族顺序与说明确定性（跨进程字节级一致）。
- `e716bb6`：把集成根 `31e9fbe`（含工单 19/24/25/35、`qa-home-lifetime` 与后续证据报告）合并进 `ticket-31`；解决 `launcher.pro`、`tools/cli.pro` 并集冲突（保留双方源文件与本工单 `compat`）；本报告数据在合并后的 CLI 上复跑一致。
- `e756c74`：记录本证据摘要与 README 用法、实际 5,616 结果和测试结果。
- `54350c5`：合并根 `7ebb98d`（工单 23 NeoForge、26 模组前置库、30 UI 性能研究初稿等）；解决 `launcher.pro`、`tools/cli.pro`、`scripts/check.sh`、`tools/launcher-cli.cpp` 并集冲突（保留 `--mod-add`/`--mods-*` 与 `--compat-*` 两套模式及选项）。
- `ea05abf`：合并根 `3cd03b7`（**最终工单 15** + 工单 30）；本轮无冲突，随后发现并去重自动合并到 `tests/tst_install.cpp` 的重复 `catalogFixture` 辅助函数（本提交）。
- 本提交：`tests/tst_install.cpp` 去重、最终合并后的实际 5,616 复跑记录（报告 SHA1 不变）与全套 26 套件/580 项回归结果更新。
- 最终集成点复跑（上一合并批次）：在含工单 33 修复的集成根上重跑 `--compat-check` 与 `tst_compat`，当时为 32,390,661 字节 / SHA1 `6589d3fbb9716812258b1d4a302317f663333855`、15 条台账、已实测 6 / 待验证 4,740；该统计由审查修复批次的最终台账取代（见下）。
- **审查修复批次最终台账**：补录工单 33 的 `1.17.1`/`1.21.11`/`26.4.1`（Linux AMD64、Java 16/21/25）与工单 28 的 `forge-optifine`（Forge 47.2.18 + OptiFine HD_U_I6）后，证据台账为 19 条（9 原版 + 9 组件 + 1 清单外；SHA1 `faeab4b67609e3f500353e2c4fa9f9786f123ba5`、SHA256 `97a69a58676652e6483745ba0a9992479983d82028d46d5f66ea377a8c392b8f`）；同一冻结输入重跑报告 5,616 条；报告 SHA1 依赖 `inputs.evidence.path` 绝对路径（工作树 32,437,022 字节 / `02248e1ce90d5e3c06a390825a315bfeb1d44464`；集成根 32,436,995 字节 / `1dce8751c86370264ce2d1bcca2020277a04b9d1`，两次运行各自一致），待验证 **4,737**、已知限制 **870**、输入缺失 **0**、已实测 **9**；组件 54 条（9 个定义 × 6 目标；9 已实测、42 待验证、3 已知限制）；代表样例中的 Java 16/21/25 代表改为实际实跑的 `1.17.1`/`1.21.11`/`26.4.1`，其 `samples` 的 Linux AMD64 状态转为已实测，Linux ARM64 仍为已知限制；`docs/spec-status.md`、README 与工单 31 勾选按本最终台账更新。工单 31 的六个验收框均按离线检查器、19 条精确台账、冻结输入与 `tst_compat` 覆盖的事实勾选；本工单不声称已在 Windows/macOS/ARM64 真机运行（真机验收属于 32–34）。
- 仍未完成/不阻塞：官方 936 条 / 5,616 组合的计数口径不变，`1_16_combat-6` 与加载器/OptiFine 其它版本保持待验证；`lwjgl-freetype:3.3.3` 的 `natives-macos-patch` 与 `text2speech:1.13.9` 的 macOS 声明仍是待确认的规则收敛项（工单 19/31 后续）；ARM64/Windows/macOS 的真实可交互验证属于工单 32–34，不能用本报告替代。
