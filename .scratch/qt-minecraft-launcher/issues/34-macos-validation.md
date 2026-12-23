# 34: macOS 双架构实测

**What to build:** 在 Intel Mac 和 Apple 芯片 Mac 上分别使用原生 Qt 启动器，核实原生游戏启动及受支持的旧版转译启动，保留可复现的结果。

**Blocked by:** 31

**Status:** ready-for-agent

**规格关联** 用户故事 1、2、29、30、31、58、59 · A07 · ADR 0002

**验证口径（2026-12-22 用户指示）：** 非本机架构/系统只做编译验证，不做运行测试。**编译验收未完成（不勾选）**：macOS x86_64 与 arm64 在本机**未编译**——缺 Apple SDK/Xcode（无 `MacOSX*.sdk`、`TargetConditionals.h`、`xcrun`/`xcodebuild`/`codesign`；Qt 官方 macOS 6.12.1 universal 包 SHA1 已核验但无法用于真实链接），仅完成 clang Mach-O 对象探测（非项目编译）；阻塞清单与在 Mac 上构建步骤见 [其他目标交叉编译记录](../../../docs/evidence/cross-compile-other-targets.md)。以下四项实机运行验收框保持未勾，不声称任何运行结果。

**编译验收（未完成，不勾选）**

- [ ] macOS x86_64 与 arm64：待具备 Xcode/CLT 与 Apple SDK 的 Mac（或合法 SDK + osxcross）按证据文档步骤真实编译；本机未生成任何 macOS 可执行文件，未运行。

- [ ] 在两种 Mac 上分别核实启动器进程原生架构。按工单 31 的样例覆盖不同代 Java、远古版、新旧正式版、快照及可取得的本地实验版，分批安装、启动并检查游戏是否可交互。
- [ ] 在 Apple 芯片设备上核实原生游戏优先。仅在转译能力可用时以配套 x64 Java 和原生库启动旧版游戏，启动器本身仍原生运行。缺少能力时给出具体提示。
- [ ] 在可用组合中加入已实现的加载器或 OptiFine 样例，核实游戏内生效情况。记录 macOS 版本、处理器、Java、组件和原生或转译方式。
- [ ] 将两类设备的真实结果分别回填，修复适配问题后复测。未取得设备或仅有方案检查结果的组合保持待验证，不能用转译结果代替原生实测。

## Comments

### macOS x86_64 / arm64 仅编译可行性（task-57，2026-12-22）

- **范围与口径**：按用户最新要求，本工单当前只做「仅编译验证、不做运行测试」。本节记录 macOS x86_64 与 arm64 两目标的仅编译可行性；本工单 4 个实机运行验收框全部保持未勾，`Status` 仍为 `ready-for-agent`，不声称任何运行结果。
- **结论：本机无法完成真实编译**（x86_64 与 arm64 相同）。Qt 官方 macOS 6.12.1 包已核验为 universal（x86_64 + arm64，Apple clang 17 构建，sha1 校验通过），但本机无 Apple macOS SDK/Xcode（无 `MacOSX*.sdk`、`TargetConditionals.h`、`xcrun`/`xcodebuild`/`codesign`，无 Darwin libc++）。用目标 Qt 头文件 + `-F mac-qt/lib` 对 `src/main.cpp` 做仅编译探测，两目标都停在 `qsystemdetection.h:55: fatal error: 'TargetConditionals.h' file not found`；后续还缺 `Availability.h`、Darwin libc++ 头、libSystem/libz stub 与 AppKit/Foundation/CoreFoundation/CoreGraphics 等框架。Qt 包的 qmake/moc/rcc 是 Mach-O universal，Linux 不能执行（Exec format error）。clang 23.1.7 能输出 x86_64/arm64 Mach-O 对象（仅工具链能力探测，不是项目编译）。
- **未覆盖 / 后续条件**：未生成任何 macOS 可执行文件，未运行；需在具备 Xcode/CLT 与 Apple SDK 的 Mac 上按证据文档步骤构建（或由用户自行提供合法 SDK + osxcross 从 Linux 交叉）；未下载、未伪造 Apple SDK。
- **证据**：`docs/evidence/cross-compile-other-targets.md`（macOS 章节含依赖清单、最小阻塞、macOS/Xcode 复现步骤）；本机探测对象/日志在忽略目录 `build/worktrees/cross-mac-arm/build/cross/mac-probe/`。
