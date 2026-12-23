# 28: 组合安装与冲突拦截

**What to build:** 玩家在选定加载器后看到有兼容依据的 OptiFine 组合。可用组合一次完成安装，已知冲突在写入前给出原因和替代选择。

**Blocked by:** 22, 27

**Status:** ready-for-agent

**规格关联** 用户故事 20、21、22 · B05、B06

- [x] 同时核对游戏版本、加载器构建与 OptiFine 发行版。用一套已知兼容的 Forge 组合完成安装，实测进入游戏并确认两者均生效。
- [x] 用已知冲突构建验证写入前拦截，展示冲突项及有依据的替代选择。玩家改选后预览更新，已有实例和存档保持完整。
- [x] 对其他加载器按已知兼容信息判定，缺少依据时说明不确定项。需要玩家提供安装包时沿用已有选择并再次核对组合。
- [x] 通过统一入口对照兼容、冲突、依据不足和手动接续四种情况，检查清单与最终实际生效的组件一致。

## Comments

### 实现与验证（2026-12-22）

- **兼容判定 `src/optifinecompat.*`**：界面与安装共用的唯一入口 `evaluateOptiFineCombination` / `evaluateOptiFineChoices`，只用发布方一手信息：OptiFine 官方下载页为每个发行版标注的 Forge 配套版本（1.20.1：I6→47.2.18，I5→47.0.35；1.20.2 预览版 I7 pre1→Forge N/A）与官方更新日志（`compatible with Forge …`、`compatible with NeoForge 47.1.56`、`not compatible with Forge`、`antialiasing disabled with Forge above 47.0.3 (conflict with ELS)`）。
  - **兼容**：独立安装（不选加载器）；`Forge 47.2.18 + I6`（精确相等才放行，`1.20.1-47.2.18` 写法归一）；`Forge 47.0.35 + I5`；任何 Forge 高于 47.0.3 的组合保留抗锯齿被禁用提示（官方配套的 I6+47.2.18 同样受此限制，真实日志 `[OptiFine] Forge version above 47.0.3, antialiasing disabled` 印证；这是功能限制，不判成冲突）。
  - **兼容（补录）**：`NeoForge 47.1.56 + I6` 按官方更新日志 `compatible with NeoForge 47.1.56` 判为兼容组合（Maven 写法 `1.20.1-47.1.56` 同样精确核对）；复用 Forge 兼容模组路径完成组合安装——官方 OptiFine 安装器在隔离目录生成带 Forge 入口的库并放入实例 `mods/` 由 NeoForge 加载。**该组合只做了自动化覆盖，尚未实机启动验证**；判定原因、界面提示与文档均注明“发布方记载兼容、本机尚未实机验证”，不把它写成已实测。其它 NeoForge 构建（如 47.1.106）判为「依据不足」，原因说明更新日志配套是 47.1.56。
  - **依据不足**：官方推荐 Forge `47.4.32 + I6`、`47.2.18 + I5`、`47.0.4 + I5`、Fabric/Quilt/LiteLoader/Legacy Fabric + OptiFine、以及非 47.1.56 的 NeoForge + I6。每项都给出可操作替代（`Forge 47.2.18 + I6`、`Forge 47.0.35 + I5`、`NeoForge 47.1.56 + I6`（如适用）、独立安装等）。
  - **已知冲突**：官方更新日志写明 `not compatible with Forge` 的发行版在写入前拦截并给出独立安装/其他组合替代。当前已核对并收录：1.20.2 `HD_U_I7_pre1`、1.20 `HD_U_I5_pre3`、1.17.1 `HD_U_G9`、1.17 `HD_U_G9_pre26`、1.14.4 `HD_U_F2`、1.14.3 `HD_U_F1`（均来自 2026-12-22 抓取的官方 changelog 原文；I5_pre3 在 1.20.1 I5 页历史记录中）。
  - 其他加载器与未知配对从不被判成兼容；缺少依据时明确说明不确定项。
- **界面（`src/catalogdialog.*`）**：加载器下拉框加入 Forge 构建（完整列出 1.20.1 构建，47.2.18 可选）；「OptiFine」一行列出官方下载页收录的发行版并标 `（兼容）/（依据不足）/（已知冲突）`；预览详情、状态行与确认清单显示结论、原因、发布方原文、替代组合与安装包核对结果。已知冲突/依据不足/选错文件时安装按钮禁用；缺少本地安装包时点击安装只显示官网地址与期望文件名并保留选择，不开始下载或写文件。选择本地包后可核对 SHA1/版本/Forge 入口，确认后安装；改选加载器或 OptiFine 后预览与按钮同步更新。
- **组合安装（`src/optifineinstall.*`、`src/install.*`、`src/forgeinstall.*`）**：`installVersion` 在写入前核对兼容性与安装包；Forge 安装器运行前先准备兼容 Java（Forge 安装器需要经典 zlib 的 Java 17，Temurin 实测通过）；已就绪且核对通过的 Forge/NeoForge 版本直接复用、不重复运行安装器（复用检查按加载器种类核对各自的 `.promoting` 标记）。组合安装复用**同一个官方 OptiFine 安装器**在隔离目录生成独立 OptiFine 版本与已打补丁的 OptiFine 库，核对库的版本、Forge 入口（`OptiFineForgeTweaker`、`ITransformationService`、`mods.toml`）与 SHA1 后缓存，并把该库以 `OptiFine-<游戏>_<构建>.jar` 放入实例 `mods/`。**实测修正**：把下载到的安装器包直接放进 `mods/` 时，Forge 的 `ModDirTransformerDiscoverer` 会收走它做 transformer、`ModsFolderLocator` 又按 `allExcluded()` 把它排除出模组扫描，且缺少已补丁类（295 次 `Base resource not found`），Forge 主菜单能进但 OptiFine 界面不生效；放官方安装器产出的库后补丁失败为 0、`OptiFine HD I6 Ultra` 出现在 Video Settings。安装包校验与放置都在写入前拦截；放置只新增/复用这一个文件，同名不同内容或已有另一个 `OptiFine*.jar` 时在运行安装器与写文件前停止，原子落地并复核 SHA1，原实例存档/配置/其他模组不变。`installOptiFineForForge` 的安装器/安装库放置接缝与 `ForgeInstallerRunner` 便于离线测试，真实运行使用官方进程。**NeoForge 组合**复用同一安装路径与校验：`installVersion` 对 `NeoForge 47.1.56 + I6` 允许组合安装（不把安装器包放进 mods），安装完成后由同一函数生成并放置官方库；安装器失败时返回「NeoForge 已安装，但 OptiFine 组合未就绪」，NeoForge 版本、依赖库与原实例内容保持不变。`tst_optifinecombo` 的新用例用已就绪 NeoForge 47.1.56 + 假官方 OptiFine 安装器覆盖成功放置与失败保留；**未在真实 NeoForge 运行中验证 OptiFine 是否生效**。
- **首页（`src/home.*`）**：安装完成后在检查通过与实例建立/选中后，把待放置的 OptiFine 库放入该实例自己的 `mods/`；失败时说明原因且不改实例其他内容。
- **统一入口**：`installVersion`、命令行 `--install 1.20.1 --loader forge:47.2.18 --optifine HD_U_I6 --optifine-package <本地包> --mods-dir <实例 mods>` 与界面使用同一判定与安装路径；`--loader` 帮助补充 `forge`，新增 `--optifine`、`--mods-dir`。NeoForge 组合使用同一入口（`--loader neoforge:47.1.56 --optifine HD_U_I6 ...`）。
- **测试**：`tests/tst_optifinecombo.cpp`（当前 **10 项**，`optifinecombo` 套件）与夹具 `tests/fixtures/forge/maven-metadata-optifine.xml`、`tests/fixtures/optifine/*.synthetic.{jar}`；`tst_home` 新增 2 项真实窗口流程。定向结果（本批次）：`tst_optifinecombo` 10、`tst_optifine` 22、`tst_forge` 26、`tst_install` 42、`tst_fabric` 23、`tst_quilt` 22、`tst_home` 75 全部通过；全量 `./scripts/check.sh` 见 `docs/spec-status.md`。`scripts/check.sh` 已加入 `optifinecombo`。
- **真实证据**：`docs/evidence/28-optifine-combinations.md`。Linux AMD64、Minecraft 1.20.1、Forge 47.2.18（官方安装器 5,974,618 B / SHA1 `ea4073e1…`）、OptiFine HD U I6（官方包 7,145,205 B / SHA1 `227914ab…`，只读复用 `build/t27-research/`）、Temurin 17 运行 Forge 安装器、Mojang Java 17 启动。产品命令一次完成组合安装（53.9 s；Forge 已就绪复用，官方 OptiFine 安装器生成 6,638,739 B 库并放入实例 `mods/`，原存档与无关模组保留）；专用 Xvfb `:87` + 产品 `GameLauncher` 进入 `Minecraft Forge* 1.20.1` 主菜单与 Video Settings，F2 截图显示 `Forge 47.2.18`、`Minecraft 1.20.1`、`OptiFine HD I6 Ultra`，日志有 `OptiFineTransformationService.onLoad`、`OptiFine ZIP file: …/mods/OptiFine-1.20.1_HD_U_I6.jar`、`[OptiFine] Forge version: 47.2.18`，`Base resource not found` 为 0。

### 未验证与交接

- 只在 Linux AMD64 + 1.20.1 + Forge 47.2.18 + OptiFine I6 + Java 17 上实机验证；GitHub 软件渲染（Xvfb/llvmpipe），未测 Windows/macOS/ARM64，未进入单人世界，未装真实第三方模组/光影。
- `Forge 47.4.32 + I6` 与 `I5 + 47.2.18` 按发布方依据拦截为「依据不足」，未声称其崩溃或可用；已知冲突的真实游戏运行只做了 1.20.2 预览版依据的离线拦截，未下载 1.20.2/Forge 48.1.0 实跑。
- 首次从头组合安装（Forge 安装器 + OptiFine 安装器同一命令）的 Forge 依赖下载来自 `maven.creeperhost.net`，一次重跑因网络超过 8 分钟人工超时；最终产品命令在 Forge 已就绪下复用完成；Forge 安装器本身的行为与证据沿用并复核工单 22。
- 游戏内 `Mods` 列表不显示 OptiFine（上述 Forge 排除规则），生效依据是转换服务日志、`xf:OptiFine` 类变换、`[OptiFine] Forge version` 与 Video Settings 界面。
- 自动来源仍为空；只能由官网取得本地包接续；旧版 1.12.2 及更早参数格式的 OptiFine 组合未验证。

### 审查修复批次补充（2026-12-22）

- **兼容判定修正**：核对 OptiFine 官方更新日志（`https://optifine.net/changelog?f=OptiFine_1.20.1_HD_U_I6.jar` 与 `..._I5.jar`）后，确认 I6 写明 `compatible with NeoForge 47.1.56`；已把 `NeoForge 47.1.56 + OptiFine I6` 从“更新日志记载但尚未接入”改为兼容组合并接入组合安装路径；其它 NeoForge 构建仍为「依据不足」。另外核对到 1.20 `HD_U_I5_pre3` 的 `not compatible with Forge` 原文，并一并收录同页可核实的 1.17.1 G9、1.17 G9_pre26、1.14.4 F2、1.14.3 F1 已知冲突。
- **补录 31 台账**：实机验证的 `Forge 47.2.18 + OptiFine HD_U_I6` 已作为独立组件组合 `forge-optifine` / `47.2.18+HD_U_I6` 补录进 `docs/evidence/31-compat-evidence.json`（19 条台账、已实测 9、待验证 4,737）；NeoForge 组合未写入已实测。
- **未实机验证声明**：`NeoForge 47.1.56 + I6` 只做了兼容判定与上述自动化组合安装/失败保留用例；没有真实 NeoForge 47.1.56 安装、启动与 OptiFine 生效的日志/截图证据，因此**不勾新增的实机验证项、不写进 31 的已实测组件**，`docs/evidence/28-optifine-combinations.md` 与状态文档均如实标为待验证。`Forge 47.2.18 + I6` 的实机证据不变，仍是本工单唯一实机验证的组合。
