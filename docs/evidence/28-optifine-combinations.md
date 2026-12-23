# 工单 28：OptiFine 组合安装与冲突拦截的实机证据

记录时间：2026-12-22。范围只覆盖下列组合；其他游戏版本、平台与加载器仍为待验证。实机验证的 `Forge 47.2.18 + OptiFine HD_U_I6` 已作为 `forge-optifine` / `47.2.18+HD_U_I6` 补录进工单 31 最终台账（19 条）；NeoForge 组合未写入已实测。

## 发布方兼容依据（只使用一手页面）

- OptiFine 官方下载页 <https://optifine.net/downloads>：Minecraft 1.20.1 行 `OptiFine HD U I6` 标注 `Forge 47.2.18`，`OptiFine HD U I5` 标注 `Forge 47.0.35`；1.20.2 的预览版 `HD U I7 pre1` 为 `Forge N/A`。官方 Maven 的推荐构建仍是 Forge 47.4.32（`promotions_slim.json`），**不是** OptiFine 为 I6 标注的配套构建。
- OptiFine 官方更新日志 <https://optifine.net/changelog?f=OptiFine_1.20.1_HD_U_I6.jar> 与 `OptiFine_1.20.1_HD_U_I5.jar`：`compatible with Forge 47.2.18` / `compatible with Forge 47.0.35`；`HD U I5` 条目还写明 `antialiasing disabled with Forge above 47.0.3 (conflict with ELS)`；I6 条目写明 `compatible with NeoForge 47.1.56`（2026-12-22 复核抓取）。
- 官方更新日志 `preview_OptiFine_1.20.2_HD_U_I7_pre1.jar` 写明 `not compatible with Forge`；同页（及 1.20.1 I5 页面历史记录）还核实到 1.20 `HD_U_I5_pre3`、1.17.1 `HD_U_G9`、1.17 `HD_U_G9_pre26`、1.14.4 `HD_U_F2`、1.14.3 `HD_U_F1` 的 `not compatible with Forge` 原文，全部列入已知冲突拦截；未核实的版本不录入。
- 结论：`Forge 47.2.18 + OptiFine HD U I6` 实机放行并提示 Forge 高于 47.0.3 时抗锯齿被禁用；`Forge 47.4.32 + I6`、`Forge 47.2.18 + I5`、Fabric/Quilt/LiteLoader/Legacy Fabric + OptiFine 仍按「依据不足」在写入前拦截，并给出 `Forge 47.2.18 + OptiFine HD U I6` / `Forge 47.0.35 + OptiFine HD U I5` / 独立安装等替代；1.20.2 预览版、1.20 I5_pre3 等 + Forge 按「已知冲突」拦截。**NeoForge 47.1.56 + I6** 按发布方更新日志记载判为兼容，并接入组合安装路径；其它 NeoForge 构建按「依据不足」。NeoForge 组合**未实机验证**，不写成已生效。真实启动日志（见下）也打印 `[OptiFine] Forge version above 47.0.3, antialiasing disabled`，与上述限制一致。

## NeoForge 组合支持与未验证边界

`src/optifinecompat.*` 对 `NeoForge 47.1.56 + HD_U_I6` 返回兼容（证据为官方更新日志 `compatible with NeoForge 47.1.56`；Maven 写法 `1.20.1-47.1.56` 同样精确匹配），其它 NeoForge 构建返回「依据不足」并说明配套是 47.1.56。组合安装复用 Forge 兼容模组路径：`installVersion` 允许 Forge 或 NeoForge + I6 组合，要求本地 OptiFine 安装包带 Forge 兼容模组入口；NeoForge 1.20.1 版本的 `mods/` 由 NeoForge 加载；官方 OptiFine 安装器产出的已补丁库放入实例 `mods/`，安装器包不直接放入。失败时返回「NeoForge 已安装，但 OptiFine 组合未就绪」，NeoForge 版本目录、依赖库与原实例数据保持不变。

**未验证**：没有真实安装 NeoForge 47.1.56、启动并确认 OptiFine 在 NeoForge 下生效的日志/截图；自动化测试用已就绪的 NeoForge 版本目录 + 假官方 OptiFine 安装器验证了兼容判定、组合安装成功与失败保留；因此本组合在工单 31 台账、工单 28 勾选与状态文档中均不算作已实测。

## 组合安装机制（实测修正）

最初按「把从官网下载的 `OptiFine_1.20.1_HD_U_I6.jar` 直接放进实例 `mods/`」实现。真实启动 Forge 47.2.18 后确认：Forge 的 `ModDirTransformerDiscoverer` 会从 mods 目录发现带 `ITransformationService` 的 jar，但 `ModsFolderLocator` 按 `allExcluded()` 把同一个 jar 排除出模组扫描（`debug.log` 里没有该 jar 的 mod candidate，模组列表只有 Forge，主菜单显示 `2 mods loaded`）；同时它没有官方安装器产出的已补丁类，OptiFine 转换器反复报 `Base resource not found: <obf>.class`（295 次），游戏虽能进入 Forge 主菜单，但 Video Settings 是原版界面，OptiFine 没有生效。

改成与独立安装同一套官方路径：先用官方安装器（`optifine.Installer`，隔离目录）生成独立 OptiFine 版本与已打补丁的 OptiFine 库 `libraries/optifine/OptiFine/1.20.1_HD_U_I6/OptiFine-1.20.1_HD_U_I6.jar`，再把这个**库**（带 `OptiFineForgeTweaker`、`ITransformationService`、`mods.toml`、已补丁类）放进实例 `mods/`。真实日志里 `OptiFine ZIP file` 指向实例 mods 里的 `OptiFine-1.20.1_HD_U_I6.jar`，`Base resource not found` 为 0，Video Settings 出现 `OptiFine HD I6 Ultra` 与 OptiFine 选项。下载到的安装器包不直接放进 mods/；独立 OptiFine 版本目录由官方安装器写好，组合启动不使用它。

## 真实环境与产物（全部在已忽略的 `build/ticket28-real/`）

- Linux AMD64，Xvfb `:87`（工单 17 验证过的 `build/worktrees/ticket-17-validation/build/xvfb`，1280×720×24，llvmpipe 软件渲染），独立实例与独立游戏根目录。
- 游戏根 `build/ticket28-real/game`：只读复用 `build/real-test/game` 的 1.20.1 文件（3632 项全部复用）；Forge `47.2.18` 安装器来自官方 Maven，5,974,618 B，SHA1 `ea4073e1f7824da575c505e5ff705d6db4508b6b`（与官方 `.sha1` 一致）；使用 Temurin 17.0.21.1（`build/ticket22-real/java/jdk-17.0.21.1+2`，经典 zlib）运行 Forge 安装器；游戏启动使用 Mojang 运行时 `17.0.21.1`。
- 玩家安装包：`build/t27-research/OptiFine_1.20.1_HD_U_I6.jar`（只读复用，7,145,205 B，SHA1 `227914ab1037762eae44a2e66a568b87d7a02365`），未复制进仓库。
- 产品命令（统一入口，`installVersion`）：

```sh
./build/worktrees/ticket-28/build/cli/launcher-cli --install 1.20.1 \
  --game-root build/ticket28-real/game --reuse-root build/real-test/game \
  --cache build/ticket28-real/catalog --java-root build/ticket28-real/java \
  --system-java build/ticket22-real/java/jdk-17.0.21.1+2/bin/java \
  --loader forge:47.2.18 --optifine HD_U_I6 \
  --optifine-package build/t27-research/OptiFine_1.20.1_HD_U_I6.jar \
  --mods-dir build/ticket28-real/instance-forge-optifine/mods
```

  结果：`exit=0`，用时 53.9 s；Forge 版本已就绪被复用（未重复运行安装器）；官方 OptiFine 安装器生成库 6,638,739 B / SHA1 `7e8809742fb17aefa0b06353604c65ae89f9b310`，缓存到 `game/.launcher/cache/optifine/OptiFine-1.20.1_HD_U_I6.jar` 并放入实例 `mods/OptiFine-1.20.1_HD_U_I6.jar`；`安装完成：3633 个文件（下载 0、复用 3632）`。
- 实例 `build/ticket28-real/instance-forge-optifine/` 预先放有 `saves/world/level.dat` 与一个合法的无关模组 `mods/keep-me.jar`。安装完成后两者原样保留（`level.dat` 43 B、`keep-me.jar` 318 B / SHA1 `bfcb5a4ce5538d9d7eccde72657411a8eb2a42ed`）；实例 `mods/` 最终只有这两个文件；游戏根没有 `mods/`，不会污染其他实例。
- 合并工单 09/10 后复跑（同一命令，已移除实例 `mods/` 里的库文件以验证产品重新放置）：Forge 版本与已通过核对的 OptiFine 独立安装/库被复用（不重复运行两个安装器），`exit=0`，`OptiFine-1.20.1_HD_U_I6.jar` 重新放入实例 `mods/`，SHA1 与首次相同 `7e8809742fb17aefa0b06353604c65ae89f9b310`；这同时验证了重装时不会被官方安装器每次不同的库字节卡住。
- 首轮组合安装（对账用）：`Forge 47.2.18` 官方安装器退出成功，Forge 版本目录 `versions/1.20.1-forge-47.2.18/`，原版 `versions/1.20.1/` 未改写；后来重跑时因 Forge 安装器再次下载依赖超过 8 分钟人工超时，改为复用已就绪的 Forge，最终一次产品命令 53.9 s 完成（见上）。Forge 47.2.18 的安装器在链接 zlib-ng 的 Mojang 运行时上同样会失败，本次使用 Temurin 17；启动器不绕过安装器校验。

## 实机进入游戏与两者生效

专用 Xvfb `:87`，产品 `GameLauncher` 启动 `1.20.1-forge-47.2.18`（`--wait 180 --width 854 --height 480`），窗口名 `Minecraft Forge* 1.20.1`。F2 游戏内截图（854×480）与日志：

- 主菜单：左下 `Forge 47.2.18` / `Minecraft 1.20.1` / `MCP 20230612.114412` / `2 mods loaded`，有 `Mods` 按钮。![Forge 47.2.18 + OptiFine 主菜单](28-forge-optifine-main-menu.png)
- Options → Video Settings：左下 `OptiFine HD I6 Ultra`，含 `Smooth Lighting Level: 100%`、`Max Framerate: VSync`、`Entity Shadows: ON`、`Quality…`、`Other…` 等 OptiFine 选项；右下半透明提示文字为 OptiFine 的原版提示覆盖。![Forge 47.2.18 + OptiFine 视频设置](28-forge-optifine-video-settings.png)
- 日志（`instance-forge-optifine/logs/launcher-20261222-134953.log`）节选：

```
ModLauncher 10.0.9+10.0.9+main.dcd20f30 starting: java version 17.0.21.1 by Microsoft
[op.OptiFineTransformationService/]: OptiFineTransformationService.onLoad
[op.OptiFineTransformationService/]: OptiFine ZIP file: .../instance-forge-optifine/mods/OptiFine-1.20.1_HD_U_I6.jar
[minecraft/Minecraft]: Setting user: Steve
[ne.op.Config/]: [OptiFine] Forge version: 47.2.18
[ne.op.Config/]: [OptiFine] Forge version above 47.0.3, antialiasing disabled
[minecraft/Minecraft]: Backend library: LWJGL version 3.3.1 build 7
... xf:OptiFine:default（多个类）
```

`Base resource not found` 计数为 0（使用库 jar），此前直接把安装器包放进 mods 时为 295 且 OptiFine 界面未生效。日志中 `[OptiFine] Forge version above 47.0.3, antialiasing disabled` 与发布方更新日志一致：官方配套的 Forge 47.2.18 也高于 47.0.3，因此抗锯齿被禁用是功能限制，不把该组合判成冲突。

## 自动化覆盖

- `tests/tst_optifinecombo.cpp`（10 项，`optifinecombo` 套件）：文档记载精确组合、I5+47.2.18 依据不足及替代、I6/I5 的抗锯齿提示、47.0.4 边界、其他加载器的依据不足、NeoForge 47.1.56 兼容判定与 Maven 写法、其它 NeoForge 构建依据不足、1.20 I5_pre3 等官方 `not compatible with Forge` 已知冲突；下载页目录评估与 1.20.2 预览版不兼容 Forge；带 Forge 入口的合成安装包检查；`installOptiFineForForge`（假安装器生成库、放置、错误包/缺少包/已有 OptiFine 模组均在运行安装器与写文件前拦截）；`installVersion` 在依据不足、已知冲突（1.20.2 预览版）、缺少安装包、选错文件与 Fabric 下的写入前拦截；`Forge 47.2.18 + OptiFine I6` 一次安装成功（清单分类、库位置、模组位置、重放、实例数据保护）；`NeoForge 47.1.56 + I6` 组合安装成功（官方库放入实例 mods/、原实例数据保留）与 OptiFine 安装器失败时 NeoForge/实例保持。
- `tests/tst_home.cpp` 新增 2 项：独立 OptiFine 的官网指引、本地包选择/错误/确认取消与不写文件；Forge 下 I5 依据不足拦截、改选 I6 后预览更新、47.4.32 依据不足、改回原版变为独立安装。
- 相关回归：`tst_optifine` 22、`tst_forge` 24、`tst_home` 54（含新增 2 项）、`tst_install` 26。

## 未验证与边界

- 只在 Linux AMD64、Minecraft 1.20.1、Forge 47.2.18、OptiFine HD U I6、Java 17 上实机验证；Forge 47.4.32 + I6 与 I5 + 47.2.18 按发布方依据不足拦截，**没有**声称它们崩溃或可用。
- **NeoForge 47.1.56 + I6 未实机验证**：只验证了官方依据、兼容判定与自动化组合安装/失败保留；没有真实 NeoForge 运行日志或 OptiFine 生效截图。与 Forge 兼容模组入口的相似性不是实机证据，故不把它列为已实测。
- 已知冲突只验证了依据与写入前拦截的自动化（1.20.2 预览版 I7 pre1、1.20 I5_pre3 等官方 `not compatible with Forge`）；1.20.2 的真实游戏与 Forge 48.1.0、1.20 等冲突版本均未下载运行。
- 图形为 Xvfb + llvmpipe 软件渲染；未测 Windows/macOS/ARM64；未进入单人世界，未装其他模组/光影；`keep-me.jar` 是测试用合法空模组，不是真实第三方模组。
- 游戏内 `Mods` 列表不显示 OptiFine（Forge 把带 `ITransformationService` 的 jar 排除出模组扫描），生效依据是 `OptiFineTransformationService` 日志、`xf:OptiFine` 类变换、`[OptiFine] Forge version` 与 **XTEST 点击 Options → Video Settings** 后的 `OptiFine HD I6 Ultra` 界面（截图 + 点击步骤，不只是主菜单截图）。
- OptiFine 自动来源仍为空；只能由玩家从官网取得本地包接续。旧版启动参数格式（1.12.2 及更早）的 OptiFine 组合未验证。
- 最终产品命令复跑时 Forge 已就绪被复用；首次 Forge 安装与一次超时重跑记录见上，未在同一命令内完整重做「Forge 安装器 + OptiFine 安装器」的从头合并流程（Forge 依赖从 `maven.creeperhost.net` 下载，网络慢时超过 8 分钟）。
