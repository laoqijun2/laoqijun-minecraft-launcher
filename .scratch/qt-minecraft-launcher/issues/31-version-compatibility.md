# 31: 全版本检查与兼容记录

**What to build:** 维护者可以对同一批官方版本重复检查六种目标平台的安装和启动方案，定位具体缺项，并按实际证据记录每个组合的兼容结果。

**Blocked by:** 15, 19

**Status:** ready-for-agent

**规格关联** 用户故事 1、2、3、4、5、6、57、58、59、60 · A07 · ADR 0002

- [x] 保留清单获取时间和全部版本标识。对每个标识分别检查 Windows、Linux、macOS 的 AMD64 与 ARM64，核对组合完整无遗漏，包括特殊名称和远古版。
- [x] 经统一应用接口逐项检查资源索引、下载项、依赖与原生库、Java 选择、旧版及现代条件参数。单项失败提供上下文并继续其余检查，可用同批输入复现。
- [x] 每条记录区分系统、处理器架构、游戏版本、Java 版本及架构、组件版本、原生或转译方式，并可附结果与复现证据。相同版本的不同组合分别保存。
- [x] 仅能生成方案、尚未实测或原因未明时为待验证。已实测要求在目标环境进入可交互游戏并核实所选组件。已知不兼容要求有明确限制或可复现问题及可行替代说明。
- [x] 为分批实测列出远古 Alpha 和 Beta、新旧正式版、快照、本地实验版及 Java 8、16、17、21、25 的代表样例。各加载器与 OptiFine 按兼容版本另列，明确哪些组合还缺实机证据。清单外样例单独记录，保留官方清单的原始计数。
- [x] 用正常、缺件和架构不匹配的样例验证重新检查及回填证据不会误改其他组合。保留可重放的历史输入以便检查回归。

## Comments

### 预备实现（task-48，2026-12-22，分支 `ticket-31`）

本分支从集成根 `76516d8` 出发，导入工单 15 独立实测候选 `f63b6e8`（`52b122a`），随后合并根 `31e9fbe`（`e716bb6`）、`7ebb98d`（`54350c5`）与最终工单 15 + 工单 30 的 `3cd03b7`（`ea05abf`）；最终工单 15 基线已在分支内。**这是预备实现与实跑结果，不是工单 31 / task-40 的收口**：勾选与 `docs/spec-status.md` 仍由 task-40 在最终集成点完成。完整记录、输入校验、缺口分类和复现命令见 [docs/evidence/31-version-compatibility.md](../../../docs/evidence/31-version-compatibility.md)；证据台账为 [docs/evidence/31-compat-evidence.json](../../../docs/evidence/31-compat-evidence.json)。

- **实现**：`src/compat.h/.cpp` 只读、有界检查器（不下载/不安装/不写游戏目录）；公共入口 `runCompatCheck()` 与 `recordCompatResult()`；CLI `--compat-check` / `--compat-record`。逐条核对冻结清单与 936 个版本描述（SHA1/JSON/id）、下载项声明（54,734 artifact / 9,856 classifier / 822 日志配置）、依赖库与原生库（复用 `gameruntime::planGameRuntime` / `selectLibraries` 与 7 个已核实 LWJGL 3.3.1 ARM64 兼容库）、资源索引（58 个去重索引的 SHA1/大小/对象表/布局，未下载资源对象）、Java 声明/2013 年兜底/游戏运行架构/官方运行时覆盖、旧版 `minecraftArguments` 与现代条件参数按目标平台求值。
- **实际 5,616 结果**（`2026-12-22` 冻结缓存 + 15 条证据台账；报告 SHA1 `3e60f078258f1548455063d717b912e475f3c396`，跨进程一致）：待验证 **4,740**、已知兼容限制 **870**（全部 Linux ARM64：缺 arm64 原生库 + 无系统级 x64 转译 + 无官方 Java 平台键）、输入缺失 **0**、已实测 **6**；唯一键 5,616/缺失 0/重复 0。目标方案可用：Windows AMD64 881、Windows ARM64 136、Linux AMD64 881、Linux ARM64 66（需本机 ARM64 Java）、macOS AMD64 817、macOS ARM64 244；官方 Java 可用 936/341/936/0/936/341。未声明 Java 的 18 个版本全部走工单 14/15 的 `legacy-java-fallback`（Java 8 `jre-legacy`）；12 个含空格标识原样保留。
- **证据台账与精确组合**：`docs/evidence/31-compat-evidence.json` 共 15 条，全部精确匹配、未匹配 0；仅登记已有 Linux AMD64 实机证据的精确组合：原版 6（`1.20.1`、`1.12.2`、`1.6.4`、`13w41a`、`a1.2.6`、`b1.7.3`）、组件 8（Fabric Loader 0.20.1、Quilt Loader 0.24.0、Forge 47.4.32、NeoForge 47.1.106、LiteLoader 1.12.2-SNAPSHOT、LiteLoader 1.10.2、Legacy Fabric 0.20.1、OptiFine HD_U_I6，均为 Linux AMD64，保留实际来源方式/构建/Java 版本）、清单外 `1.19_deep_dark_experimental_snapshot-1` 1 条。`1_16_combat-6` 仅预览识别，6 个目标全部待验证；加载器/OptiFine 其它 5 个目标均待验证（37 条待验证 + 3 条继承基础版本 Linux ARM64 已知限制）；官方清单计数保持 936。
- **代表样例**：13 个（a1.2.6、b1.7.3、1.12.2、1.6.4、1.20.1、26.4.1、1.17、1.21.4、13w41a、24w14potato、3D Shareware v1.34、1.14 Pre-Release 1、清单外深暗实验版），覆盖 Java 8/16/17/21/25；每个样例按 6 个目标列出已实测/待验证/已知限制/输入缺失。
- **分类边界（重要）**：缺少官方运行时与已知物理不兼容分开记录；明确允许玩家可选本机运行时/兼容库（Windows/macOS ARM64 缺官方 Java 8/16 → `pending` + 可行替代，不写已知不兼容）。统一库选择规则对“仅其它平台声明 natives”或无法识别架构后缀的保守判定单列为 `pending`（`native-coverage-ambiguous=341`）：`lwjgl-vulkan` 仅在 macOS 声明 natives（Windows/Linux AMD64 各 55、Windows ARM64 55、Linux ARM64 55）；`lwjgl-freetype:3.3.3` 的 `natives-macos-patch` 无法识别架构（macOS AMD64 117）；`text2speech:1.13.9` 无 macOS 声明（macOS AMD64/ARM64 各 2）。Windows/macOS ARM64 旧版本缺 arm64 原生库且基线转译能力未知 → `translation-unconfirmed=1,490`，全部保持待验证，不判已知不兼容。这些是后续 `selectLibraries` 规则收敛/实机确认项。
- **测试**：`tests/tst_compat.cpp`（`tests/compat.pro`，`scripts/check.sh` 的 `compat` 行）**13 项通过、0 失败、0 跳过**（配置 `LAUNCHER_COMPAT_OFFICIAL_DIR` 或找到官方缓存时含实际 5,616 扫描），覆盖缺件/损坏/SHA1/对象表/下载项/清单完整性、架构不匹配、Java 清单缺失、证据精确附着与不匹配警告、台账覆盖保护/原子写入/持久化、只读确定性与组件/清单外/样例。最终根 `ea05abf` 后全套 **26 套件、580 项通过、0 失败、1 项跳过**（仅 importzip 真实材料可选跳过；合并最终 15 时自动合并重复的 `tst_install` 辅助函数已去重）。合并根最终 15 前后实际 5,616 报告 SHA1 不变。
- **提交**：`52b122a` 导入候选；`3211c36` 检查器/台账/测试/CLI；`fe6b157` 可复现排序；`e756c74` 证据与 README；`54350c5` 合并根 `7ebb98d`；`ea05abf` 合并最终根 `3cd03b7`；`528f5f6` 去重与最终复跑记录。未推送、未合并到根工作区、未提交任何游戏/Java/加载器文件；缓存与完整报告留在忽略的 `build/spec-evidence/`。
- **未完成/交接**：task-40 正式收口（按最终集成点重跑、勾选本工单、更新 `docs/spec-status.md`）；真实 ARM64/Windows/macOS 可交互验证（32–34）仍缺设备与实机证据；清单外 `1_16_combat-6`、加载器/OptiFine 其它版本、以及 55/55/119 个歧义原生覆盖组合保持待验证，不用本报告替代实机。

### 上一集成点复跑（2026-12-22，含工单 33 修复；统计由下一节最终台账取代）

在集成根 `dd680157`（含 15/19/23/24/25/26/27/28/29/30/33 等全部已合入内容）上用同一冻结输入重跑 `--compat-check` 与 `tst_compat`：

- 报告：`build/spec-evidence/ticket-31/report.json` **32,390,661 字节 / 5,616 条**，SHA1 `6589d3fbb9716812258b1d4a302317f663333855`；证据台账 15 条，精确匹配 15 条、未匹配 0 条。总状态：待验证 **4,740**、已知兼容限制 **870**（全部 Linux ARM64）、输入缺失 **0**、已实测 **6**（全部 Linux AMD64 原版；组件 8 条已实测、37 待验证、3 已知限制；清单外实验版 1 已实测 1 待验证）。
- 工单 33 修复（仅当原生库族跨 ≥2 平台提供原生库时才把缺本平台分类器判为缺项）使 `org.lwjgl:lwjgl-vulkan`（仅 macOS natives）不再算作 Linux/Windows 缺项：Windows AMD64 与 Linux AMD64 的方案可生成数各由 881 升为 **936**；`native-coverage-ambiguous` 待验证原因由 **341 降为 121**（剩余全部在 macOS：AMD64 119 条 `lwjgl-freetype:3.3.3` 的 `natives-macos-patch`/`text2speech`，ARM64 2 条 `text2speech`）。原先 Windows/Linux 的 `lwjgl-vulkan` 记录现方案可用、`native`，但无实机证据故仍为待验证，不写成已实测；Linux ARM64 的 870 条已知限制与 66 条待验证不变。
- `tst_compat` 13 项全部通过（0 失败 0 跳过；同步按 33 语义更新歧义覆盖、缓存扫描计数与 26.4.1 Windows 断言；两次运行一致）。
- 勾选说明（上一轮；由下一节取代）：上一轮仅据当时台账勾选第 2 项（统一应用接口逐项检查）与第 4 项（待验证/已实测/已知不兼容区分）；ARM64/Windows/macOS 真机验收仍由工单 32–34 负责，本工单不勾真机项；`1_16_combat-6` 与加载器/OptiFine 其它版本保持待验证。详细记录见 [docs/evidence/31-version-compatibility.md](../../../docs/evidence/31-version-compatibility.md)。

### 审查修复批次的最终台账（2026-12-22，最终集成点之后）

此前“最终集成点复跑”的统计（15 条台账、已实测 6、待验证 4,740）由本批补录取代：

- **补录 33 的 3 条原版证据**：`1.17.1`（Java 16 / `java-runtime-alpha`）、`1.21.11`（Java 21 / `java-runtime-delta`）、`26.4.1`（Java 25 / `java-runtime-epsilon`），均 `linux-amd64 / x86_64 / native`，来自 task-49 的 `docs/evidence/33-linux-validation.md` 与 `linux-*.png` 截图；三者有“点击 Singleplayer → Create New World”的 XTEST 交互证据（未创建世界）。
- **补录 28 的 1 条组合证据**：`Forge + OptiFine` 组件定义 `forge-optifine` / `47.2.18+HD_U_I6`（Minecraft 1.20.1，Linux AMD64，Java 17），来自工单 28 的 `docs/evidence/28-optifine-combinations.md` 与 `28-forge-optifine-*.png`；证据包含点击 Options → Video Settings 显示 `OptiFine HD I6 Ultra`，不是仅主菜单截图。它是独立于 `Forge 47.4.32` 与独立 `OptiFine HD_U_I6` 的精确组合。
- **最终台账与报告**（`--compat-record` 4 次后，以同一冻结输入重跑 `--compat-check`，`--now 2026-12-22T06:00:00Z`）：
  - `docs/evidence/31-compat-evidence.json`：19 条记录（9 原版 + 9 组件 + 1 清单外），SHA1 `faeab4b67609e3f500353e2c4fa9f9786f123ba5`、SHA256 `97a69a58676652e6483745ba0a9992479983d82028d46d5f66ea377a8c392b8f`；精确匹配 19、未匹配 0。
  - `build/spec-evidence/ticket-31/report.json`：**5,616 条**；报告含 `inputs.evidence.path` 的台账绝对路径，SHA1 随运行目录变化：审查修复工作树为 32,437,022 字节 / `02248e1ce90d5e3c06a390825a315bfeb1d44464`，集成根为 32,436,995 字节 / `1dce8751c86370264ce2d1bcca2020277a04b9d1`；两份报告除该路径字段外逐字节一致，各自两次独立运行一致。
  - 状态：待验证 **4,737**、已知兼容限制 **870**（全部 Linux ARM64）、输入缺失 **0**、已实测 **9**（全部 Linux AMD64 原版）；Linux AMD64 待验证 927 / 已实测 9；其他目标计数不变。
  - 组件 54 条（9 个兼容定义 × 6 目标）：已实测 **9**（Linux AMD64）、待验证 42、已知兼容限制 3；清单外实验版仍 2 个版本 / 12 条目标组合（1 已实测）；代表样例 13 个（Java 16/21/25 的代表改为实际实跑的 `1.17.1` / `1.21.11` / `26.4.1`）。
- **证据强度标注**：已有台账中，带点击交互证据的记录为 `1.20.1`（点击辅助功能 Continue）、`a1.2.6`/`b1.7.3`（点击 Singleplayer）、`Forge 47.4.32`/`NeoForge 47.1.106`（点掉引导）、`LiteLoader 1.12.2-SNAPSHOT`/`1.10.2`（点击 Singleplayer）、`Legacy Fabric 0.20.1`（点击 Singleplayer）、`forge-optifine 47.2.18+HD_U_I6`（点击 Options → Video Settings）以及补录的 `1.17.1`/`1.21.11`/`26.4.1`（点击 Singleplayer → Create New World）。仅主菜单/标题界面截图、未保留点击步骤的记录为 `1.12.2`、`1.6.4`、`13w41a`、`Fabric Loader 0.20.1`、`Quilt Loader 0.24.0`、独立 `OptiFine HD_U_I6`、`1.19_deep_dark_experimental_snapshot-1`；它们在 `interactive=true` 下如实记录为已进入主菜单/标题界面，不把截图写成点击交互。
- **测试与复跑**：`tst_compat` **13 项通过、0 失败、0 跳过**（指向 `LAUNCHER_COMPAT_OFFICIAL_DIR` 的实际 5,616 扫描）；`scripts/check.sh` 全量结果见 `docs/spec-status.md` 与最终提交说明。
- **勾选说明**：六个验收框现在都按离线检查器、19 条精确台账、冻结输入与 `tst_compat` 覆盖的事实勾选；第 1/3/5/6 项分别是输入保留与 5,616 组合完整、记录字段/证据附着、代表样例与分组、正常/缺件/架构不匹配与回填保护。**本工单不声称已在 Windows/macOS/ARM64 真机运行**：ARM64/Windows/macOS 真机验收仍属于 32–34，未实机组合保持待验证；`1_16_combat-6` 与加载器/OptiFine 其它版本也保持待验证。
