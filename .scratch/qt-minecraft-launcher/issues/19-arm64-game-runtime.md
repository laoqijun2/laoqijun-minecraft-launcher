# 19: ARM64 游戏兼容运行

**What to build:** ARM64 设备上的启动器保持原生运行，游戏优先使用本机架构，必要时利用经验证的兼容库或系统支持的 x64 转译。无法运行时玩家能看到原因。

**Blocked by:** 06

**Status:** ready-for-agent

**规格关联** 用户故事 2、29、30、31 · A07 · ADR 0002

- [x] 本机架构的 Java 和原生库齐备时优先使用它们。官方缺包而存在经过验证、可从允许来源取得的原生兼容库时，保持游戏原生运行。
- [x] 仍有缺口且探明系统支持转译时，游戏选用整套 x64 Java 与配套库。启动器仍为 ARM64，同一游戏进程内不混用两种架构。
- [x] 系统未提供所需能力且原生组合不可用时，说明缺少的库、运行时或转译能力，保留实例和已有文件。
- [x] 通过统一入口分别验证原生、兼容库、仅可转译、无可行组合四条路径，核对最终的游戏运行架构与缺项提示。模拟能力与实机证据分开记录。

## Comments

### 实现（2026-12-22）

- 新增 `src/gameruntime.h/.cpp`：「游戏运行架构」的单一选择入口。`planGameRuntime(版本描述, RuntimeEnvironment)` 依次选择「本机架构原生 → 已核实原生兼容库 → 系统支持时整套 x86_64 转译 → 不可用」，并逐项给出缺项。`selectLibraries()` 是 readiness、launch、install 共用的 classpath / 原生库选择：按目标平台与架构解析现代 `natives-*`、旧格式 `natives` 映射与 `${arch}`、netty 式架构专用 jar；识别不了就按缺失处理，不猜分类器。
- 平台能力保守探测：Linux ARM64 明确无系统级 x64 转译；Windows ARM64 只有 Windows 11 记为内置 x64 模拟；macOS ARM64 只读探测 Rosetta 2 运行时目录，不运行 `arch -x86_64`、不触发安装。未知能力保持未知，不按支持处理。
- 兼容库只登记核对过的上游产物：LWJGL 3.3.1 的 7 个 Linux ARM64 原生库（Maven Central，实际下载并核对 SHA1/大小）。其他版本/架构不登记、不猜分类器。
- 接缝：`checkLocalGame(路径, Java, RuntimeEnvironment)`、`GameLauncher::setRuntimeEnvironment()`、`InstallRequest::runtime` 注入能力；`Readiness` / `InstallPlan` 暴露 `gameArchitecture` / `runtimeChoice` / `translated`；`GameLauncher` 启动前核对 Java 与游戏运行架构一致，原生库按 `<版本>-<架构>` 目录解压。启动器自身始终原生运行。
- Java 不匹配的处理：原生路径允许运行时未声明架构（提示「架构未核验」），已核验但架构不符则阻止；转译路径必须已核验为 x86_64。安装时 Java 平台键改用 `plan.gameArchitecture`；官方无对应运行时（Linux ARM64）时报缺项而不是谎报成功。

### 验证

- 模拟四条路径（注入平台能力，不需要 ARM64 设备）：`tests/tst_gameruntime.cpp`（21 项）加 `tst_readiness`、`tst_launch`、`tst_install` 的注入用例；检查通过/失败、最终游戏运行架构、Java 与原生库一致性、缺项文本都在断言内。
- 合入 `spec/qt-launcher` 当前集成点（含 08/16）后 `./scripts/check.sh` 全绿，14 个套件共 260 项：readiness 31、gameruntime 21、catalog 11、launch 16、download 29、java 13、install 25、zip 11、accounts 8、auth 24、window 13、instances 11、import 13、home 34。
- 真实 x86_64 回归：分支 CLI 对工单 05/06 的真实 1.20.1 执行 `--verify`（3660 文件 / 707.8 MB / 4.4 s → `游戏运行架构：x86_64（原生）`）与 `--launch`（6.7 s 取得运行信号，25 s 后停止；natives 目录 `1.20.1-x86_64`；日志 `Setting user`、`LWJGL 3.3.1`）。合入集成点后复跑 verify 与 12 秒 launch 仍通过。完整命令与原文见 [证据](../../../docs/evidence/19-arm64-game-runtime.md)。

### 待实机验证

- 没有 ARM64 / Windows ARM64 / Apple 芯片设备：三条 ARM64 路径（原生、兼容库、转译）**只完成模拟验证**，真实启动、Rosetta 2 与 Windows x64 模拟探测都未在对应系统跑过。
- 7 个 Maven Central arm64 产物只核对并下载过，没有真正装进实例并启动；兼容库路径是「上游产物已核实」，不是「已实机验证」。
- 模组加载器自己的原生库（20/22）复用同一选择逻辑，尚未实机验证。
