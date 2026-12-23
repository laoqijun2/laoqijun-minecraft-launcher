# Windows x86_64（AMD64）交叉编译记录

**状态截至 2026-12-22。** 本文只记录按用户口径对 Windows x86_64 做的**仅编译验证**：在 Linux AMD64 上真实交叉编译 GUI 启动器与命令行工具，产出 PE32+ x86-64 可执行文件，并核对格式、运行依赖与可复现性。**没有在 Windows 上运行任何产物**；本文不构成 Windows 实机运行、游戏内交互或 Windows ARM64 的验证结果。工单 32 的实机验收框保持未勾选，Windows ARM64 与两种架构的运行验证仍待（Windows ARM64 的仅编译探测由并行任务单独记录）。

## 结论摘要

| 产物 | 大小 | SHA-256 | 格式 |
| --- | --- | --- | --- |
| `build/cross-win/local-launcher.exe`（GUI） | 3,387,392 B | `53a9cfbb7eca8773df1a62460c4f75fbef9f3bdb7edbf5d017f24eff0cd12245` | `PE32+ executable for MS Windows 6.00 (GUI), x86-64, 15 sections` |
| `build/cross-win/launcher-cli.exe`（CLI） | 2,682,368 B | `84a76378b7e35e521bdf8b97b16e1dc7b83869e36136d90b65e74261d82ba558` | `PE32+ executable for MS Windows 6.00 (console), x86-64, 15 sections` |

- `file` / `objdump -f` 均为 `file format pe-x86-64`；`objdump -p` 显示 `Magic 020b (PE32+)`、GUI 子系统 `00000002 (Windows GUI)`、CLI 子系统 `00000003 (Windows CUI)`，入口点与 `ImageBase 0x140000000` 正常。
- 工具链为 llvm-mingw 20260602（Clang 22.1.7，目标 `x86_64-w64-windows-gnu`，UCRT + libc++），与 Qt 官方 Windows llvm-mingw 包（Qt 6.12.1-0-202611180427，Clang 22.1.7 构建）匹配；宿主 Qt 6.12.1 的 `moc`/`rcc` 仅作为构建工具。
- 使用项目真实源码与 `.pro` 文件列表构建：GUI 35 个源文件 + 4 个 moc + 1 个 rcc 共 40 个目标文件；CLI 26 个源文件 + 1 个 moc 共 27 个目标文件。全部 `Q_OS_WIN` 分支参与编译，**`src/` 与 `tools/launcher-cli.cpp` 未做任何改动**。
- 找到并修复 1 处构建文件问题：`launcher.pro` / `tools/cli.pro` 的 `win32-g++: LIBS += -lz` 在 Qt 的 `win32-clang-g++`（llvm-mingw）mkspec 下不生效，导致真实 Qt Windows llvm-mingw 的 qmake 构建缺少 `-lz`；已改为 `win32-g++|win32-clang-g++: LIBS += -lz`（详见“发现的问题与修复”）。
- 可复现性：两次 `--clean` 全量重建（`build-clean-1.log`、`build-clean-2.log`）以及在新目录从零 `--fetch` 构建（`fetchtest-run2.log`）得到**逐字节相同**的 SHA-256；链接加入 `-Wl,--no-insert-timestamp` 后 PE 时间戳不再变化（加入前两次构建只差 PE `Time/Date` 字段）。
- `build/cross-win/dist/` 是按 PE 导入表与 Qt 插件整理出的运行依赖暂存（2 个 exe、6 个 Qt6 DLL、`libc++.dll`、`libunwind.dll`、8 个插件，共 18 个文件、约 24 MB）；**未在 Windows 上验证能否启动**，不是已验证的可运行包。

## 环境与依赖

- 宿主：Linux 7.3.9-1-cachyos x86_64（CachyOS），6 核；宿主 `clang` 23.1.7 / `lld` 23.1.7（仅作对照，不参与目标编译）；无 Windows 设备、无 Wine、未运行 `.exe`。
- 构建工具：`/usr/lib/qt6/moc`、`/usr/lib/qt6/rcc`，版本均 6.12.1，与目标 Qt `QT_VERSION = 6.12.1` 一致（脚本会在不一致时拒绝继续）。
- 目标工具链：`llvm-mingw-20260602-ucrt-ubuntu-22.04-x86_64`，`clang version 22.1.7`，`-dumpmachine` 为 `x86_64-w64-windows-gnu`；Qt 包 `mkspecs/qconfig.pri` 记录 `QT_CLANG_MAJOR/MINOR/PATCH = 22/1/7`，且 `c++20` 是禁用特性，对应项目的 C++17。
- 下载内容与校验（脚本固定 SHA-256，Qt 包同时对照官方 `.sha1`）：

| 依赖 | 来源（脚本默认） | 大小 | SHA-256 | 备注 |
| --- | --- | --- | --- | --- |
| Qt 6.12.1 `qtbase` | 清华 TUNA 镜像（Qt 官方仓库镜像，回退 `ftp.fau.de`），`6.12.1-0-202611180427qtbase-Windows-Windows_11_24H2-Clang-Windows-Windows_11_24H2-X86_64.7z` | 20,975,861 B | `8739227d324c4df3d8c3dcbe9c12fd22123ff16979e0e375050c7c2a4402482a` | 官方 `.sha1` `8855d4d3bec674ba62bdf9557378ef81895262b6` 一致 |
| Qt 6.12.1 `qtsvg` | 同上，`…qtsvg-Windows-…-X86_64.7z` | 297,075 B | `9b3981ef38956bdf462e6dd6e351315b9870f993dbb71aafbe97b355fedaf27c` | 官方 `.sha1` `b7fc2b517de995095cf9bb3c905001dce1a3739c` 一致 |
| llvm-mingw 20260602 | GitHub release（回退 `https://ghfast.top/` 代理） | 82,164,820 B | `9d191203f9768ead60662d3ae53cdf28e0a28b1e6d44b7f329b9202cb2add337` | 本机直连 GitHub 较慢，实际经回退地址取得；SHA-256 校验通过 |
| zlib 1.3.1 源码 | `zlib.net`（回退 GitHub release 代理） | 1,512,791 B | `9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23` | 回退地址同样核对为相同 SHA-256 |

> 回退地址 `ghfast.top` 是第三方 GitHub 下载加速代理；脚本对所有下载内容做固定 SHA-256 校验，校验不通过会丢弃并报错。网络可直连时可用 `LLVM_MINGW_FALLBACK_URL=-`、`ZLIB_FALLBACK_URL=-` 禁用回退，或通过环境变量改用其他镜像。

- zlib 用同一目标工具链交叉编译为静态库 `build/cross-win/zlib/lib/libz.a`（15 个 C 单元，114 KB），头文件在 `build/cross-win/zlib/include/`；未使用系统 zlib 或 Qt 自带副本。
- 所有下载、解包、中间对象与日志都在被 `.gitignore` 忽略的 `build/cross-win/`（及测试用的 `build/cross-win-fetchtest/`）；仓库不提交 Qt、工具链、zlib 源码或任何二进制产物。

## 复现步骤

```sh
# 一次完成：下载并校验依赖 → 交叉编译 zlib → 编译/链接 GUI 与 CLI → 整理 dist → 输出摘要
./scripts/cross-build-windows.sh --fetch

# 重新验证可复现性（保留已下载/解包的依赖，清空并重建编译产物）
./scripts/cross-build-windows.sh --fetch --clean

# 可选：--jobs N、--build-dir DIR、--skip-cli、--no-dist
```

脚本要求：POSIX `sh`（本机 `/bin/sh` 为 bash）、`curl`、`tar`、`7z`、`sha256sum`、`file`（摘要用）、宿主 `/usr/lib/qt6/{moc,rcc}` 6.12.1；**不需要**宿主 qmake 或 Windows qmake。脚本从 `launcher.pro` / `tools/cli.pro` 读取 `SOURCES`/`HEADERS`，对含 `Q_OBJECT` 的头文件调用宿主 moc，对 `assets/art.qrc` 调用宿主 rcc，其余全部用目标 clang++ 与目标 Qt 头文件/导入库编译链接。

关键构建参数（对齐 Qt 6.12.1 `win32-clang-g++` 发布配置与 Qt6 CMake target 的公共定义）：

- 编译：`-std=c++17 -O2 -fno-strict-aliasing -Wno-ignored-attributes`，`-DUNICODE -D_UNICODE -DWIN32 -DWIN64 -D_WIN64 -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DNOMINMAX -DQT_NO_DEBUG -DQT_SHARED`，以及 Qt 6.12 的 `QT_NO_NARROWING_CONVERSIONS_IN_CONNECT`、`QT_NO_FOREACH`、`QT_NO_JAVA_STYLE_ITERATORS`、`QT_NO_QASCONST`、`QT_NO_QEXCHANGE`、`QT_NO_QSNPRINTF`、`QT_EXPLICIT_QFILE_CONSTRUCTION_FROM_PATH`、`_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST`（与 Qt 包 `libcpp_hardening` 配置一致）。
- GUI 链接：`-Wl,-subsystem,windows -Wl,--no-insert-timestamp -lmingw32 -lQt6EntryPoint`，Qt 库 `-lQt6Widgets -lQt6Gui -lQt6Svg -lQt6Concurrent -lQt6Network -lQt6Core`，zlib `-lz`，系统库 `-lmpr -luserenv -lws2_32 -lshell32 -lole32 -luuid -lgdi32 -lcomdlg32 -loleaut32 -limm32 -lwinmm -luser32 -ladvapi32 -ld3d11 -ldxgi -ldxguid -ld3d12`。
- CLI 链接：`-Wl,-subsystem,console -Wl,--no-insert-timestamp`，Qt 库 `-lQt6Concurrent -lQt6Network -lQt6Core`、`-lz` 与系统库（无 `Qt6EntryPoint`）。
- GUI 使用 `QT_NEEDS_QMAIN`（Qt 6.12 `Qt6EntryPoint` 的 `WinMain` 调用 `main` 的机制，等价于 qmake 的 `entrypoint` 模块）：`main.cpp` 编译为 `qMain`，由 `libQt6EntryPoint.a` 提供入口，PE 子系统为 Windows GUI。

产物摘要（以下由脚本 `summarize` 输出，完整内容见 `build/cross-win/build-clean-2.log`）：

```
-rwxr-xr-x 1 ... 3387392 local-launcher.exe
53a9cfbb... local-launcher.exe
local-launcher.exe: PE32+ executable for MS Windows 6.00 (GUI), x86-64, 15 sections
local-launcher.exe: file format pe-x86-64
DLL imports: Qt6Widgets.dll, Qt6Gui.dll, Qt6Network.dll, Qt6Core.dll,
             libc++.dll, libunwind.dll, KERNEL32.dll, api-ms-win-crt-*.dll
-rwxr-xr-x 1 ... 2682368 launcher-cli.exe
84a76378... launcher-cli.exe
launcher-cli.exe: PE32+ executable for MS Windows 6.00 (console), x86-64, 15 sections
DLL imports: Qt6Network.dll, Qt6Core.dll, libc++.dll, libunwind.dll,
             KERNEL32.dll, api-ms-win-crt-*.dll
```

## 发现的问题与修复

### 1. `win32-g++` 作用域不匹配 Qt 的 `win32-clang-g++`（llvm-mingw），qmake 构建缺少 `-lz`

- **现象**：Qt 官方 Windows llvm-mingw 包使用 `mkspecs/win32-clang-g++`。用宿主 qmake6 加目标 mkspec 对作用域做只读探测，`win32`、`win32-clang-g++`、`mingw` 为真，而 `win32-g++`、`win32-msvc` 为假（`build/cross-win/evidence/scope-probe.txt`）。原 `.pro` 只有 `unix: LIBS += -lz`、`win32-msvc: LIBS += zlib.lib`、`win32-g++: LIBS += -lz`，因此在 `win32-clang-g++` 构建中三个分支都不命中，`src/zip.cpp` 的 `inflate` 系列符号会缺少 `-lz`，链接失败。
- **证据**：用目标 Qt（Qt 6.12.1 mkspecs/modules）与 `win32-clang-g++` 生成的真实 `Makefile.Release`，修改前 `LIBS` 无 `-lz`，修改后以 `-lz` 开头（`build/cross-win/evidence/qmake-libs-before-after.txt`）：

```
== qmake-old
LIBS = <Qt6 库…> -lmingw32 <Qt6EntryPoint.a> -lshell32
== qmake-new
LIBS = -lz <Qt6 库…> -lmingw32 <Qt6EntryPoint.a> -lshell32
```

- **修复**：`launcher.pro` 与 `tools/cli.pro` 把 `win32-g++: LIBS += -lz` 改为 `win32-g++|win32-clang-g++: LIBS += -lz`；Linux/macOS 分支与 MSVC 分支不变，`launcher-cli` 同步。README 的 zlib 说明与交叉编译入口也补了一句。
- **边界**：这是在 Linux 上用宿主 qmake6 + 目标 Qt 的 mkspec/modules 评估 `.pro` 得到的证据，没有在 Windows 上用 Windows 版 qmake 完整走一遍；本次产物由手工等价构建脚本链接（脚本显式传 `-L$ZLIB_WIN_DIR/lib -lz`），脚本本身不依赖 `.pro` 的 `win32-*` 链接分支。MSVC / `win32-clang-msvc` 路径未验证、未改动。
- **说明**：`src/` 与 `tools/launcher-cli.cpp` 没有任何源码改动；在 `win32-clang-g++` 下 35 个 GUI 源文件与 26 个 CLI 源文件（含全部 `Q_OS_WIN` 分支）首次编译即通过，无需源码级修复。

### 2. 其他构建脚本层面的调整（不涉及仓库源码逻辑）

- `src/zip.cpp` 需要 `zlib.h`：脚本把交叉编译出的 `zlib/include` 加入 include 路径（qmake 构建使用系统/自备 zlib 头文件）。
- 宿主 moc 生成的目标文件默认写相对 include；脚本用 `moc -p <源目录>/ -f <头文件名>` 生成绝对路径 include，避免生成目录层级变化导致找不到头文件。
- 链接加入 `-Wl,--no-insert-timestamp`：未加时两次构建仅 PE 头 `Time/Date` 不同；加入后多次重建逐字节一致（这是 lld 标准选项，不改变功能）。
- 编译只出现 1 条告警：`src/liteloadermeta.cpp:507: 'fromSecsSinceEpoch' is deprecated: Pass QTimeZone instead of time-spec`（Qt 6.12 的 API 弃用告警，与 Windows 无关，未改）。

## 未验证项与平台留意点（不声称已验证）

- **未运行**：两个 `.exe` 均未在 Windows（含 Wine）上执行；启动器能否创建窗口、联网、检查、启动游戏、安装加载器，均未验证。工单 32 的运行验收框保持未勾选。
- **Windows ARM64**：本记录不覆盖；由并行任务另做仅编译探测，两种架构的实机运行验证仍待。
- **测试与其它构建方式**：工单中的 Qt Test 套件没有为 Windows 交叉编译/运行；Windows 上 `qmake` + `mingw32-make`/`nmake` 的完整流程、MSVC 工具链、Qt 的 `qt6_6121_mingw`（GCC）包均未验证。
- **运行依赖**：`dist/` 的 DLL/插件组合是按 PE 导入表与 Qt 插件目录静态整理的（Qt6 DLL 动态依赖 `libc++.dll`/`libunwind.dll`；`QIcon(":/mountain.svg")` 依赖 `imageformats/qsvg.dll` 与 `iconengines/qsvgicon.dll`；`qwindows.dll` 平台插件、`qmodernwindowsstyle.dll`、`qschannelbackend.dll` 等取自 Qt 包），未用 `windeployqt`、未在 Windows 加载验证。
- **静态审阅发现的 Windows 运行时留意点（本次仅编译，未改、未验证）**：
  - `tools/launcher-cli.cpp:83` 读取 `/proc/<pid>/status` 获取内存；Windows 上会返回不可用（-1），`--launch` 的内存行会显示异常数值。该路径不影响编译与启动。
  - 多处依赖 POSIX 符号链接语义的 `QFile::link(...)` 未按平台分支（`src/import.cpp:723`、`src/import.cpp:773`、`src/import.cpp:915`、`src/install.cpp:162`、`src/launch.cpp:220`）；项目自己在 `src/launch.cpp:258` 注明 Windows 上 `QFile::link` 生成 `.lnk` 快捷方式，因此导入复用链接、复用目录（`--reuse-root`）与旧版资源链接在 Windows 上的行为需要实机确认/适配。`src/java.cpp:650` 使用 `std::filesystem::create_symlink` 并在失败时回退为复制，与上述路径不同。
  - 这些是实机验证阶段要回答的问题，按“只做编译验证”的口径本次没有改动源码行为。

## 证据位置与复现明细

全部在忽略目录 `build/cross-win/`（测试目录 `build/cross-win-fetchtest/`）：

- `build-clean-1.log` / `build-clean-2.log`：最终脚本两次 `--fetch --clean` 全量重建的完整输出，均以相同 SHA-256 结束（63 行）。
- `build/cross-win-fetchtest/fetchtest.log`：在全新目录中首次执行 `--fetch` 的完整记录——从零下载并校验/解包 llvm-mingw（GitHub 主地址太慢，经回退代理）、Qt `qtbase`/`qtsvg`（TUNA）、zlib 1.3.1（zlib.net），并编译出两个 exe；该次运行期间脚本文件被并行编辑，shell 读到改动后的字节导致末尾 `dist`/摘要段出现语法错误（rc=2），构建产物本身完整且与后续一致。
- `fetchtest-run2.log`（位于 `build/cross-win/`）：用最终脚本在同一新目录执行 `--fetch --clean` 的全量重建，退出码 0，产物与主目录逐字节一致；最终脚本无上述中断问题。
- `logs/gui/*.log`（40 个编译日志 + `link.log`）与 `logs/cli/*.log`（27 个 + `link.log`）：逐文件编译/链接输出；仅 `liteloadermeta.log` 有 1 条弃用告警。
- `evidence/qmake-libs-before-after.txt`、`evidence/scope-probe.txt`：`.pro` 修复前后的 qmake `LIBS` 与作用域探测输出。
- `zlib/`、`qt/`、`toolchains/`、`dl/`、`src/zlib-1.3.1/`：解包/编译的依赖；`obj/`、`gen/`：中间对象与生成的 moc/rcc 源。

`file`、`objdump -f/-p`、`strings`（`java.exe`/`javaw.exe` 出现在 GUI 产物中，确认 `Q_OS_WIN` 分支被编入）与 `sha256sum` 的具体输出已摘录在上文；在 `qt/mkspecs/qconfig.pri` 中核对到 `QT_VERSION = 6.12.1`、`QT_CLANG 22.1.7`。
