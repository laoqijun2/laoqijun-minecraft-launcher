# 32: Windows 双架构实测

**What to build:** 在 Windows AMD64 和 ARM64 上分别运行对应的原生 Qt 启动器，验证从选择版本、准备环境到实际进入游戏的体验，并回填两种架构的证据。

**Blocked by:** 31

**Status:** ready-for-agent

**规格关联** 用户故事 1、2、29、30、31、58、59 · A07 · ADR 0002

**验证口径（2026-12-22 用户指示）：** 不同架构/系统只做编译验证，不做运行测试。Windows x86_64 与 Windows ARM64 均已完成真实交叉编译并链接成功（**均未运行**，见下方 Comments 与 [Windows x86_64 交叉编译记录](../../../docs/evidence/cross-compile-windows.md)、[其他目标交叉编译记录](../../../docs/evidence/cross-compile-other-targets.md)）；以下四项实机运行验收框保持未勾选，两种架构的实机运行验证仍待后续，不用编译结果代替运行结果。

**编译验收（按 2026-12-22 用户指示已勾选；仅编译、未运行）**

- [x] Windows x86_64：真实交叉编译并链接成功（llvm-mingw 20260602 / Clang 22.1.7 + Qt 6.12.1 `win64_llvm_mingw` + 交叉 zlib 1.3.1；GUI 3,387,392 B / CLI 2,682,368 B，PE32+ x86-64；两次 `--clean` 与新目录构建 SHA-256 一致）；`launcher.pro`/`tools/cli.pro` 的 zlib 作用域改为 `win32-g++|win32-clang-g++: LIBS += -lz`。**未运行**。
- [x] Windows ARM64：真实完整编译并链接成功（MSYS2 clangarm64 Qt 6.12.1 + clang 23.1.7 / lld；GUI 3,288,064 B / CLI 2,577,408 B，PE32+ ARM64；67 个 ARM64 COFF 对象、0 编译错误）。**未运行**。
- 编译项未覆盖/仍待：两种架构的实机运行（下方四个运行验收框保持未勾）；官方 MSVC Qt 包链接（需 MSVC 工具链 + Windows SDK + `zlib.lib`，本机无）；Windows 测试套件交叉编译；目标 DLL/平台插件加载与界面/启动验证。编译结果不替代运行结果。

- [ ] 分别核实两种 Windows 设备上启动器进程的原生架构。按工单 31 的样例分批安装和启动，覆盖不同代 Java、远古版、新旧正式版、快照及可取得的本地实验版，记录能否实际操作游戏。
- [ ] 在 Windows ARM64 上核实原生优先路径。对缺少原生配套的旧版，验证可用的系统转译及整套 x64 游戏环境，或无法转译时的明确提示。
- [ ] 在可用组合中加入已实现的加载器或 OptiFine 样例，确认组件确实生效。记录系统、处理器、Java、原生库、组件及启动方式，排除单凭进程创建得出的成功结论。
- [ ] 将实机证据回填到相应组合，修复发现的启动器适配问题并复测。缺少设备或材料的组合保留待验证状态，明确缺项，不用另一架构的结果代替。

## Comments

### Windows x86_64（AMD64）仅编译验证（task-55，2026-12-22）

- **口径与范围**：按用户最新指示，不同架构/系统只做编译验证、不做运行测试。本节只记录在 Linux AMD64 上为 Windows x86_64 真实交叉编译启动器的结果；**没有在 Windows（含 Wine）上运行任何产物**，不声称已启动、已联网、已进入游戏或任何实机体验。工单 32 的四项运行验收框保持未勾选，`Status` 保持 `ready-for-agent`（仍待实机）。
- **结果**：从集成 tip `b1cd45f` 出发，在独立工作树 `build/worktrees/cross-win`（分支 `cross-win`）用 llvm-mingw 20260602（Clang 22.1.7，`x86_64-w64-windows-gnu`，UCRT + libc++）、Qt 6.12.1 官方 Windows llvm-mingw 包（`qtbase` + `qtsvg`，宿主 Qt 6.12.1 `moc`/`rcc`）与交叉编译的 zlib 1.3.1 静态库，成功产出两个真实 PE32+ x86-64 可执行文件（位于被忽略的 `build/cross-win/`）：
  - `local-launcher.exe`（GUI 子系统 `Windows GUI`，`Qt6EntryPoint`）：3,387,392 B，SHA-256 `53a9cfbb7eca8773df1a62460c4f75fbef9f3bdb7edbf5d017f24eff0cd12245`；
  - `launcher-cli.exe`（控制台子系统 `Windows CUI`）：2,682,368 B，SHA-256 `84a76378b7e35e521bdf8b97b16e1dc7b83869e36136d90b65e74261d82ba558`。
  - `file`：`PE32+ executable for MS Windows 6.00 (GUI/console), x86-64, 15 sections`；`objdump -f`：`file format pe-x86-64`。两次 `--clean` 全量重建和一次新目录从零构建的 SHA-256 逐字节一致（链接使用 `-Wl,--no-insert-timestamp`）。GUI 35 源文件 + 4 moc + 1 rcc、CLI 26 源文件 + 1 moc 全部编译通过，含全部 `Q_OS_WIN` 分支（`strings` 可见 `java.exe`/`javaw.exe`）。
- **发现并修复的问题**：
  - `launcher.pro` 与 `tools/cli.pro` 原来只有 `win32-g++: LIBS += -lz`；Qt 官方 Windows llvm-mingw 包使用 `win32-clang-g++` mkspec，qmake 作用域探测显示 `win32-g++` 为假（`win32`、`win32-clang-g++`、`mingw` 为真），修改前生成的 `Makefile.Release` 的 `LIBS` 缺少 `-lz`，`src/zip.cpp` 会缺 `inflate` 符号。已改为 `win32-g++|win32-clang-g++: LIBS += -lz`（两个 `.pro` 同步），修改后 `LIBS` 以 `-lz` 开头；Linux/macOS 与 MSVC 分支不变。
  - 未发现需要改 `src/` 或 `tools/launcher-cli.cpp` 的 Windows 编译错误；本次没有改动任何运行时代码。编译只有 1 条 Qt 6.12 API 弃用告警（`src/liteloadermeta.cpp:507`，与平台无关）。
- **复现与证据**：提交 `ce4ac5a`（新增 `scripts/cross-build-windows.sh`、`docs/evidence/cross-compile-windows.md`，修改 `launcher.pro`、`tools/cli.pro`、`README.md`）。复现：`./scripts/cross-build-windows.sh --fetch`（或 `--fetch --clean`）；完整方法、依赖 URL/SHA-256、qmake 作用域证据与边界见 [docs/evidence/cross-compile-windows.md](../../../docs/evidence/cross-compile-windows.md)；原始日志在忽略目录 `build/cross-win/`（`build-clean-1.log`、`build-clean-2.log`、`fetchtest-run2.log`、`logs/gui`、`logs/cli`、`evidence/`）。Qt 包官方 `.sha1` 与固定 SHA-256 均已核对；本机直连 GitHub 慢，llvm-mingw 实际经校验 SHA-256 的回退代理取得。
- **未完成 / 仍待验证**：Windows 两种架构的实机运行与四项运行验收框（本记录不勾选）；Windows ARM64（仅编译探测由并行 task-57 另行处理，实机仍待；本节的 x86_64 结果不替代 ARM64）；运行依赖 `build/cross-win/dist/`（Qt6 DLL、`libc++.dll`、`libunwind.dll` 与平台/样式/TLS/图片插件）仅静态整理，未在 Windows 加载验证；Windows 上的 qmake+make、MSVC 工具链与 Qt Test 未验证。静态审阅另记下两处运行时留意点，按“只做编译验证”口径本次未改、未验证：`tools/launcher-cli.cpp:83` 的内存读数依赖 `/proc`（Windows 上返回不可用）；`src/import.cpp:723/773/915`、`src/install.cpp:162`、`src/launch.cpp:220` 等处 `QFile::link` 依赖 POSIX 符号链接语义（项目自己在 `src/launch.cpp:258` 注明 Windows 上会生成 `.lnk`），导入复用/`--reuse-root`/旧版资源在 Windows 上的行为需实机确认或适配。

### Windows ARM64 仅编译探测（task-57，2026-12-22）

- **范围与口径**：按用户最新要求，本工单当前只做「仅编译验证、不做运行测试」。本节只记录 **Windows ARM64** 的编译可行性；Windows x86_64 由 task-55 负责并在本工单另记。本工单 4 个实机运行验收框全部保持未勾，`Status` 仍为 `ready-for-agent`，不声称任何运行结果。
- **结论（Windows ARM64）**：
  - **完整编译 + 链接成功（非官方 MSVC Qt）**：用 MSYS2 clangarm64 的 ARM64 Qt 6.12.1（UCRT + libc++ 独立构建）+ 本机 clang 23.1.7 / lld，目标 `aarch64-w64-windows-gnu`，实际生成 `local-launcher.exe`（3,288,064 B，PE32+ GUI ARM64，`IMAGE_FILE_MACHINE_ARM64`）与 `launcher-cli.exe`（2,577,408 B，PE32+ console ARM64）；67 个 ARM64 COFF 对象，0 编译错误。目标使 `_WIN32`/`Q_OS_WIN` 分支实际参与编译（`gameruntime.cpp`、`home.cpp`、`java.cpp`、`launch.cpp`、`readiness.cpp`、`versionmeta.cpp` 等），**未发现需要为 ARM64 修改源码或项目文件的问题**。产物与日志在忽略目录 `build/worktrees/cross-mac-arm/build/cross/win-arm64/`（未入库）。**未运行**，未验证平台插件/DLL 部署/界面/启动游戏。
  - **官方 Qt 路线**：Qt 官方 6.12.1 Windows ARM64 仓库仅提供 `win64_msvc2022_arm64`（MSVC 19.44）包，没有 MinGW/clang 包。官方 MSVC Qt 头文件可用 GNU 目标 clang 编译到对象（35 个 GUI 源文件 + 4 个 moc，39/39 生成 ARM64 COFF），但 GNU 目标对象链接官方 `Qt6Core.lib` 报 3 个未定义符号（C++ ABI 不兼容）；`clang-cl` 在 `<type_traits>` 失败（缺 MSVC STL/Windows SDK）。因此链接官方 MSVC Qt 包仍需 MSVC 工具链 + Windows SDK + `zlib.lib`（本机没有）。
  - **未覆盖**：Windows ARM64 真机运行与全部运行验收、官方 Qt MSVC 构建、测试套件交叉编译、DLL/插件打包。命令、版本、SHA256、导入表与阻塞清单见 `docs/evidence/cross-compile-other-targets.md`。
- **复现要点**：`build/cross/build-win-arm64.sh`（忽略目录；干净重建 96 s）；工具链/包哈希与完整命令记录在证据文档。
