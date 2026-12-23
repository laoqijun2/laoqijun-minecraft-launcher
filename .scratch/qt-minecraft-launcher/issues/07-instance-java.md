# 07: 为单个实例指定 Java

**What to build:** 玩家能主动下载或选择已有的 Java 运行时，并仅为指定游戏实例使用该选择。启动前就能知道错误版本或架构会造成的问题。

**Blocked by:** 06

**Status:** ready-for-agent

**规格关联** 用户故事 27、28 · A03

- [x] 手动取得的运行时经校验后可选。玩家能查看实际生效的 Java 版本和架构。
- [x] 为一个实例指定可用运行时，重启启动器后该实例沿用选择，另一个实例和系统默认 Java 不变。
- [x] 指定的运行时缺失、版本不符或架构不符时，在启动前说明具体问题并提供兼容选择，保留玩家对其他实例的设置。
- [x] 通过统一入口分别重放正确选择和三种错误情况，核对实际启动所用的运行时或阻止启动的可见原因。

## Comments

### 实现（2026-12-22）

- `src/java.h/.cpp`：新增 `JavaRequirement`（游戏声明的组件、主版本、游戏运行架构；`declared`/`basis` 供旧版兜底接线）与 `readJavaRequirement`（默认本机架构，另有显式游戏运行架构重载，供 ARM64 整套转译使用）。`verifyJavaRuntime` 按与文件检查相同的规则核对（Java 8 精确、16+ 接受更新版本；架构已识别时必须与游戏运行架构一致），失败时区分缺失、无法识别、版本不符、架构不符并给出具体说明。`compatibleJavaRuntimes` 只列出通过同一核对的候选（本轮/上次检查的 Java 与启动器管理的运行时）；`describeJavaRuntime` 展示实际版本、架构与来源。
- 架构识别：优先 release 的 `OS_ARCH`；缺失时从可执行文件头识别 ELF/PE/Mach-O（含通用 fat 二进制取本机切片），实现在 `mcmeta::executableArchitecture`（`src/versionmeta.*`），`java.h` 保留同名薄封装。两处都无法识别时 `JavaVerification::architectureVerified` 为 false，界面显示「架构未核验」，不按已核验处理。
- `src/instances.h/.cpp`：`GameInstance` 增加 `javaChoice`，元数据 schema 升到 2（读取同时接受 1 与 2，旧文件读入后按 2 写回）。`designateJava` 只记录调用方已核对的运行时并同时更新实际生效的 `javaExecutable`；`clearJavaDesignation` 取消指定。指定之后文件缺失或不再匹配仍保留，供启动前说明原因。
- `src/readiness.h/.cpp`：`Readiness` 增加 `javaArchitecture`（release 优先，缺失时用可执行文件头识别）；未知架构只记录「架构未核验」，明确不符仍是提示（工单 19 会改为启动前失败）。
- `src/home.h/.cpp`：实例行下方显示「实例 Java」实际生效的版本与架构；新增「指定此 Java」「跟随检查」按钮。指定前先核对版本与架构，不符时说明原因并用选择框列出兼容运行时；运行架构无法识别时明确提示未核验。启动前对指定的运行时再次核对：缺失/版本不符/架构不符时阻止启动，「查看详情」列出具体问题、游戏要求、本机架构和可用兼容运行时，「跟随检查」可恢复；不启动 Java 进程，其他实例与系统默认 Java 设置不变。

### 测试

`-j2` 按套件构建并运行（完整统一入口在集成后跑，未在本分支声称全套结果）：

- `tst_java` 20 项：新增版本目录 Java 要求读取（含显式游戏运行架构）、手动运行时核对（缺失/版本不符/架构不符/缺少声明）、ELF/PE/Mach-O/fat 头识别、官方缺 `OS_ARCH` 的运行时应从可执行文件识别、未知架构不算已核验、兼容运行时筛选与去重。
- `tst_instances` 14 项：新增实例级 Java 指定只影响目标实例、重启后沿用、取消指定、缺文件失败不改写元数据、旧 schema 读入升级。
- `tst_readiness` 31 项：新增 `javaArchitecture` 展示、release 缺 `OS_ARCH` 时用可执行文件头识别、两处都无法识别时记录「架构未核验」。
- `tst_home` 30 项（统一入口，驱动真实窗口控件）：首页指定运行时后实际启动用的是它、首页显示版本与架构、重启后沿用、另一实例仍用跟随检查的 Java 启动且 `JAVA_HOME`/检查用运行时未被改动；指定运行时被删除、被改为 Java 8、被改为其他架构时分别阻止启动，提示含「不存在」「Java 8」「架构」，详情列出兼容选择，未创建 Java 进程，其他实例的指定不变；改用兼容运行时后可以启动；指定阶段的不兼容原因、兼容选择与取消路径；架构无法识别时显示「架构未核验」但仍可启动。
- `tst_import` 13 项：涉及实例元数据的导入路径仍通过。

### 证据

- 官方运行时缺 `OS_ARCH`（只读核对 `build/real-test`，未写入、未提交）：`java-runtime-gamma-linux/release` 只有 `JAVA_VERSION="17.0.21.1"`，没有 `OS_ARCH`；同目录 `bin/java` 为 ELF 64-bit，`e_machine=0x3e`（x86-64）。`mcmeta::executableArchitecture` 对该文件头返回 `x86_64`，因此这类官方运行时的架构仍可核对而不是未核验。
- 统一入口重放：`tst_home` 的新用例走首页同样的控件与检查/启动路径；正确指定时实际启动进程是 `javaChoice` 指向的可执行文件（由该假 Java 记录 `--gameDir` 等参数），另一实例仍是跟随检查的 Java；三种错误情况核对到「没有启动进程」与可见原因/兼容选择。真实游戏启动沿用 05/06 已记录的 `GameLauncher` 实机证据，本次未重复实机启动，也未改动 `build/real-test`。

### 未完成项

- 本次未重复真机启动（按 lead 要求保留 `build/real-test` 现有数据）；实例级指定→启动命令的自动化核对使用假 Java，真实游戏启动证据沿用工单 05/06。
- 旧版缺少 `javaVersion` 声明的版本（1.16 及更早）：`JavaRequirement` 已准备 `declared`/`basis` 字段并在未声明分支标记，等工单 14 的 `legacy::javaFallback` 合并后由集成接线；接线前界面说明「无法核对」，不猜测 Java 8。
- 模组加载器声明的 Java 要求（20+ 等）尚未参与实例级核对。
- 文件检查里「Java 架构与本机不符」目前仍是提示而非阻止（工单 19 负责改为启动前失败）；07 的实例级指定已按架构不符阻止。
- 系统已安装多个 Java 时的自动发现/选择界面不属本工单；当前通过「Java 运行时」手动选择。
