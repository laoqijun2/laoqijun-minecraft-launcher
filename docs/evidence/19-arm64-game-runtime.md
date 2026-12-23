# 工单 19 · ARM64 游戏运行架构证据

**结论截至 2026-12-22。** 本机是 Linux AMD64，没有 ARM64 实机。四条路径的行为、架构核对与缺项报告由**注入平台能力**的自动化测试验证；上游兼容库做了真实下载与 SHA1 核对；真实游戏启动只在本机 x86_64 原生路径完成。ARM64 上的原生、兼容库与转译实际启动**全部待实机验证**，本文不把它们标成已验证。

## 环境

- Linux AMD64（`x86_64`），Qt 6.12.1（qmake6），无 ARM64、Windows ARM64 或 Apple 芯片设备。
- 真实游戏文件与 Java 17 来自工单 05/06 已下载的 Mojang 官方产物：1.20.1（`game/`）与 `java-runtime-gamma` 17.0.21.1（linux）。
- 模拟只注入平台能力与兼容库表；选择、Java 核对、文件校验、启动参数与缺项报告都走真实实现（`gameruntime` → `readiness` / `GameLauncher` / `install`）。

## 实现接缝

- `src/gameruntime.h/.cpp`：显式「游戏运行架构」。`planGameRuntime(版本描述, RuntimeEnvironment)` 依次判断：
  1. 本机架构的原生库齐备 → `原生`；
  2. 官方缺包但 `verifiedNativeFallbacks()` 有已核实的同架构产物 → `兼容库`，游戏仍原生运行；
  3. 仍有缺口且 `PlatformCapabilities.translation == Supported` → `转译`，整套改用 x86_64；
  4. 否则 `不可用`，逐项列出缺少的原生库与转译能力。
- 原生库判定按目标平台与架构解析分类器：现代 `natives-linux` / `natives-macos-arm64`、旧格式 `natives` 映射与 `${arch}`、netty 这类 `linux-aarch_64` 架构专用 jar；识别不了就按缺失处理，**不猜分类器**。纯 Java 依赖不受架构过滤影响。
- `readiness`、`GameLauncher`、`install` 共用 `planGameRuntime` / `selectLibraries`：Java 架构必须与游戏运行架构一致；原生路径允许运行时未声明架构（提示「架构未核验」），转译路径必须已核验为 x86_64；原生库按 `<版本>-<架构>` 目录解压，避免两次启动混入不同架构的 `.so`。
- 启动器自身始终按宿主架构运行（ADR 0002），没有任何「启动器转译」路径。

## 平台能力的保守探测

| 平台 / 架构 | 基线 | 探测方式与结果 |
| --- | --- | --- |
| Linux / arm64 | 不支持 | 内核没有系统级 x64 转译；用户态模拟层（box64/FEX 等）不作为系统能力，不假设可用 |
| Windows / arm64 | 未知 | 仅 Windows 11（build ≥ 22000）记为支持「内置 x64 模拟」；更早版本保持未知，不按支持处理 |
| macOS / arm64 | 未知 | 只读检查 `/Library/Apple/usr/libexec/oah` 是否存在（Rosetta 2 运行时）；不运行 `arch -x86_64`，不触发安装提示 |
| 任意 / x86_64 | 不需要转译 | 原生架构即目标架构 |

未知一律不给「支持」结论；无可行组合时提示「无法确认系统提供 x64 转译」。

## 四条路径的模拟验证（统一入口）

`RuntimeEnvironment` 注入能力后，同一套 `checkLocalGame` / `GameLauncher::start` / `buildInstallPlan` 分别得到：

| 路径 | 注入条件 | 游戏运行架构 | 选择 | 核对结果 |
| --- | --- | --- | --- | --- |
| 原生 | arm64 设备，元数据含 `natives-linux-arm64`，Java `OS_ARCH=aarch64` | `arm64` | 原生 | 检查通过；启动参数使用 arm64 原生库目录，不混入 x64 |
| 兼容库 | arm64 设备，元数据只有 x86_64 原生库，注入已核实的 arm64 兼容库 | `arm64` | 兼容库 | 检查通过；安装下载兼容库文件；仍按 arm64 原生启动 |
| 仅可转译 | arm64 设备，元数据只有 x86_64 原生库，`translation=Supported`，Java `OS_ARCH=x86_64` | `x86_64` | 转译 | 检查通过；classpath 与原生库全部为 x86_64；Java 为 arm64 时拒绝启动 |
| 无可行组合 | 同上但 `translation=Unsupported`（或未知），无兼容库 | 空 | 不可用 | 检查、启动、安装都在写入/启动前停止，逐项说明缺少的原生库族与转译能力；实例与已有文件保留 |

覆盖这些断言的测试：

- `tests/tst_gameruntime.cpp`（21 项）：分类器解析、原生完整性、缺项精确到库族、兼容库只补声明的族、转译整套 x86_64、原生优先于转译、未知能力不当支持、内建兼容库条目的 SHA1/大小/来源、`javaRuntimeArchitecture()` 从 release 或 ELF/PE/Mach-O 头识别。
- `tests/tst_readiness.cpp::injectedArm64CapabilitiesCoverTheFourRuntimePaths`：四条路径都经 `checkLocalGame(路径, Java, RuntimeEnvironment)` 核对 `gameArchitecture` / `runtimeChoice` / 缺项文本。
- `tests/tst_launch.cpp`：无可行组合与 Java 架构不符时在创建进程前失败；转译路径的 `-Djava.library.path` 落在 `.../natives/1.20.1-x86_64`；模拟 arm64 原生路径只解压 arm64 原生库，不出现 x86_64 的 `.so`。
- `tests/tst_install.cpp`：转译安装按 x86_64 取 Java 平台键；无可行组合在写任何文件前失败；兼容库作为额外安装项写入；arm64 原生安装遇到官方无 Java 运行时时报出缺项而不谎报成功。

合入 `spec/qt-launcher` 当前集成点后 `./scripts/check.sh` 全绿，14 个套件共 260 项：readiness 31、gameruntime 21、catalog 11、launch 16、download 29、java 13、install 25、zip 11、accounts 8、auth 24、window 13、instances 11、import 13、home 34。

## 上游兼容库核对（真实下载）

Mojang 的 1.20.1 版本描述只给 Linux x86_64 的 LWJGL 3.3.1 原生库（7 个库族），macOS/Windows 则带 arm64 分类器。Linux ARM64 的原生缺口由 LWJGL 官方在 Maven Central 发布的同版本 arm64 产物补齐；2026-12-22 实际下载并逐个核对 SHA1 与大小，与 `verifiedNativeFallbacks()` 中登记的值一致：

| 文件 | SHA1 | 大小 |
| --- | --- | --- |
| `lwjgl-3.3.1-natives-linux-arm64.jar` | `b597401014acb7196c76d97e15a6288f54f1f692` | 86308 |
| `lwjgl-glfw-3.3.1-natives-linux-arm64.jar` | `513eb39b866d0fe131a18d5c517087805433b029` | 112350 |
| `lwjgl-jemalloc-3.3.1-natives-linux-arm64.jar` | `c6606e57db075ad218a2e78d2416c159a53b6a0c` | 157996 |
| `lwjgl-openal-3.3.1-natives-linux-arm64.jar` | `cf4e303257e82981b8b2e31bba3d7f8f7b8f42b2` | 470743 |
| `lwjgl-opengl-3.3.1-natives-linux-arm64.jar` | `1c528fb258a6e63e8fceb4482d8db0f3af10a634` | 57908 |
| `lwjgl-stb-3.3.1-natives-linux-arm64.jar` | `8e8348a1813aad7f30aaf75ea197151ebb7beba9` | 205491 |
| `lwjgl-tinyfd-3.3.1-natives-linux-arm64.jar` | `964f628b7a82fd909def086c0dd9a4b84bb259ae` | 42654 |

来源：`https://repo1.maven.org/maven2/org/lwjgl/<artifact>/3.3.1/`（LWJGL 官方发布渠道）。只登记核对过的版本与架构；其他版本、Windows ARM64 与 macOS ARM64 不重复登记（Mojang 元数据已提供后两者的 arm64 分类器，不构成缺包）。**这些产物没有在 ARM64 上真正启动过**，兼容库路径只做到「上游产物存在且可核对」，未做成「已实机验证」。

## 真实 x86_64 回归（#01，原生路径）

分支构建（`tools/launcher-cli`，与界面共用同一套模块）对工单 05/06 的真实安装执行：

```
launcher-cli --verify 1.20.1 --game-root <real-test>/game --java <real-test>/java/java-runtime-gamma-linux
```

输出：3660 个文件 / 707.8 MB，4.4 s；`游戏运行架构：x86_64（原生）`；`校验通过`。Mojang 的 Java 17 linux `release` 没有 `OS_ARCH`，架构由 `bin/java` 的 ELF 头识别为 x86_64。

```
launcher-cli --launch 1.20.1 --game-root <real-test>/game \
  --java <real-test>/java/java-runtime-gamma-linux/bin/java \
  --instance build/real-evidence/instance --player Steve --wait 25 --width 854 --height 480
```

- `游戏运行架构：x86_64（原生）`；`-Djava.library.path=.../real-evidence/instance/.launcher/natives/1.20.1-x86_64`；classpath 只含 x86_64 的 native 分类器（含 netty `linux-x86_64`）。
- 6.7 s 取得运行信号（`运行中：游戏已启动`），进程持续存活 25 s 后由工具停止（代码 143）；启动器 16.6 MB、游戏 1047.6 MB。
- 日志原文：`Setting user: Steve`、`Backend library: LWJGL version 3.3.1 build 7`、`OpenAL initialized on device ALSA Default`。

合并 `spec/qt-launcher` 当前集成点（含工单 08/16）后，同一 verify 与 12 秒 launch 复跑仍为 `游戏运行架构：x86_64（原生）`，19.8 s 取得运行信号后停止。这证明改动后 x86_64 原生路径的选择、校验、参数与启动行为没有回归；它不是 ARM64 证据。

## 未验证 / 待实机

- ARM64 上三条路径的真实启动：原生（含兼容库补包）、Windows ARM64 的 x64 模拟、macOS Apple 芯片的 Rosetta 2。当前没有设备，也没有在真实系统上运行过能力探测。
- 7 个 Maven Central arm64 产物没有真正下载进游戏实例并启动过（只在安装流程的模拟网络里验证过）。
- ARM64 的 Java 17 运行时来自玩家/系统（Mojang 不发布 Linux ARM64 运行时）；其真实安装与启动未验证。
- macOS 上 LWJGL 需要的 `-XstartOnFirstThread`、Windows/macOS 的 Qt 构建与原生库解压未在对应系统验证。
- 模组加载器自己的原生库（工单 20/22）沿用同一选择逻辑，但尚未实机验证。

## 复现

```
cd build/worktrees/ticket-19
sh scripts/check.sh
./build/cli/launcher-cli --verify <version> --game-root <游戏目录> --java <Java 运行时>
```

模拟四条路径不需要联网或 ARM64 设备：`tst_gameruntime`、`tst_readiness`、`tst_launch`、`tst_install` 中的注入用例即覆盖；真实兼容库可用 `curl` 按上表 URL 重新核对。
