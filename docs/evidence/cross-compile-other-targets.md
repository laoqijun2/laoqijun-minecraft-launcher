# 跨目标编译验证：Windows ARM64 与 macOS x86_64 / arm64（task-57）

**状态截至 2026-12-22。** 按用户最新口径，不同架构/系统**只做编译验证，不做运行测试**。本文记录 Windows ARM64 与 macOS x86_64 / arm64 的仅编译探测事实、命令、版本、产物或精确阻塞点，以及完成真实构建所需条件。Windows x86_64 与 Linux ARM64 由其他任务负责，不在此列。本文**不**把任何目标写成已运行、已实测或已完成工单；工单 32 / 34 的实机验收框保持未勾，运行验证留给真实 Windows / macOS 设备。

## 结论摘要

| 目标 | Qt 官方线上仓库 | 本机仅编译结果 | 证据 / 阻塞 |
| --- | --- | --- | --- |
| Windows ARM64 | 仅 `win64_msvc2022_arm64`（MSVC 19.44，Qt 6.12.1） | **完整编译并链接成功**（GUI + CLI）：独立 ARM64 Qt 6.12.1（MSYS2 clangarm64，UCRT + libc++）+ 本机 clang 23.1.7 / lld，目标 `aarch64-w64-windows-gnu` | `local-launcher.exe` 3,288,064 B、`launcher-cli.exe` 2,577,408 B，均为 PE32+ ARM64；**未运行** |
| Windows ARM64（官方 MSVC Qt 路线） | 同上 | 官方 MSVC Qt 头文件可用 GNU 目标 clang **编译到对象**（35 个项目 TU + 4 个 moc 全部生成 ARM64 COFF）；但 GNU 目标对象**无法链接**官方 MSVC 导入库，`clang-cl` 缺 MSVC STL / Windows SDK | 完整官方包构建需 MSVC 工具链 + Windows SDK + `zlib.lib`；本机没有 |
| macOS x86_64 | universal（x86_64 + arm64）Qt 6.12.1（Apple clang 17 构建） | **无法完成真实编译** | 首个致命错误：`qsystemdetection.h:55: fatal error: 'TargetConditionals.h' file not found`；缺 Apple macOS SDK |
| macOS arm64 | 同上 | **无法完成真实编译**（与 x86_64 相同） | 同上；clang 23.1.7 能生成 Mach-O 目标文件（仅工具链探测，不是项目编译） |

- 本机环境：Linux x86_64（`uname -a`：`Linux cachyos-x8664 7.3.9-1-cachyos ... x86_64 GNU/Linux`），clang 23.1.7（`Target: x86_64-pc-linux-gnu`），lld 23.1.7，宿主机 Qt 6.12.1（`qmake6 -v` → QMake 3.1 / Qt 6.12.1，`/usr/lib/qt6/moc`、`rcc` 为 6.12.1），6 核 CPU。**没有 MSVC / Windows SDK，没有 Xcode / macOS SDK。**
- 所有 Qt 与 MSYS2 包都从官方或公开镜像下载并校验了哈希（Qt 包用官方 `.sha1`，MSYS2 包用 `clangarm64.db` 中的 `SHA256SUM`）。未下载、未伪造 Apple SDK。
- 产物、解压工具链与下载包位于工作树被 `.gitignore` 忽略的 `build/cross/`，不提交；本文记录可复核的版本、哈希、命令与结果。构建期间**未修改 `src/`、`launcher.pro` 或 `tools/cli.pro`**。

---

## 一、Windows ARM64

### 1. 官方 Qt 仓库现状（已核对）

- 仓库目录：<https://ftp.fau.de/qtproject/online/qtsdkrepository/windows_arm64/desktop/qt6_6121/qt6_6121/>
- 顶层基础包目录只有 `qt.qt6.6121.win64_msvc2022_arm64/`；其下 `qtbase` / `qtsvg` / `qttools` / `qttranslations` 等文件名均为 `...MSVC2022-Windows-Windows_11_23H2-AARCH64.7z`，没有 MinGW / clang / GNU ABI 变体。
- 已下载并校验 `6.12.1-0-202611180427qtbase-Windows-Windows_11_23H2-MSVC2022-Windows-Windows_11_23H2-AARCH64.7z`（36,591,096 B，SHA1 `ce02a8de53845dc95c89aa2b01668af370de8bd9`，与官方 `.sha1` 一致）到 `build/cross/dl/win-official-msvc/`，解压到 `build/cross/win-official-msvc/`。其 `config_qtbase.summary` 显示：

  ```
  Building for: win32-arm64-msvc (arm64, CPU features: neon)
  Compiler: msvc 19.44.35211.0
  ```

- 对比：`https://github.com/mstorsjo/llvm-mingw/releases` 可达，release `20261215` 提供 `llvm-mingw-20261215-ucrt-ubuntu-22.04-x86_64.tar.xz`（84,086,044 B）。本次没有使用该 84 MB 分发包：本机 clang 23.1.7 + MSYS2 的 aarch64 MinGW/CRT/libc++/compiler-rt 包即可组成等价的 `aarch64-w64-windows-gnu`（UCRT + libc++）交叉环境；llvm-mingw 仍是后续可选替代。
- Arch 的 `mingw-w64-gcc` 只提供 `i686-w64-mingw32-*` 与 `x86_64-w64-mingw32-*`（已核对其文件清单，无 `aarch64`），**不能**用于 ARM64 目标。

### 2. 探测 A：官方 MSVC Qt 头文件能否仅编译

**A1. GNU 目标 + 官方 MSVC Qt 头文件（不链接）**

- 用小探针 `build/cross/probe/qtprobe.cpp`（`QString` / `QList` / `QDir::separator()`）以 GNU 目标编译，仅产生 13 条 `-Wignored-attributes` 警告（MSVC 头文件在非 MSVC 编译器下的 `dllimport` 内联），**0 error**，产出 ARM64 COFF 对象。
- 进一步把项目的 35 个 GUI 源文件 + 4 个 moc 生成文件（`catalogdialog` / `import` / `launch` / `moddialog`）全部以同一方式对官方 MSVC Qt 头文件编译：**39/39 生成 ARM64 COFF 对象，0 失败**（对象在 `build/cross/win-official-msvc/probe-obj/`）。命令模板：

  ```sh
  SYS=$PWD/build/cross/sysroot/clangarm64
  MSVC=$PWD/build/cross/win-official-msvc
  for s in <35 个 GUI 源文件>; do
    clang++ --target=aarch64-w64-windows-gnu -std=c++17 -O2 -DNDEBUG -DQT_NO_DEBUG \
      -DUNICODE -D_UNICODE -DWIN32 -DMINGW_HAS_SECURE_API=1 -fexceptions \
      -Wno-ignored-attributes -Wno-unknown-pragmas \
      -nostdinc++ -isystem "$SYS/include/c++/v1" -isystem "$SYS/include" \
      -isystem /usr/lib/clang/23/include \
      -I"$MSVC/include" -I"$MSVC/include/QtCore" -I"$MSVC/include/QtGui" \
      -I"$MSVC/include/QtWidgets" -I"$MSVC/include/QtNetwork" -I"$MSVC/include/QtConcurrent" \
      -Isrc -Ibuild/cross/win-arm64/gen -c "src/$s.cpp" -o "$out/$s.o"
  done
  ```

**A2. `clang-cl`（MSVC 目标）失败点**

- `clang-cl --target=aarch64-pc-windows-msvc /std:c++17 /I$MSVC/include /I$MSVC/include/QtCore /c ...` 在第一个 QtCore 头文件处即失败：

  ```
  .../include/QtCore/qglobal.h(14,12): fatal error: 'type_traits' file not found
  ```

  即缺少 MSVC STL 与 Windows SDK / VC 头文件（本机无 MSVC；仅有 clang-cl 驱动）。

**A3. GNU 目标对象链接官方 MSVC 导入库失败**

- 用 GNU 目标对象显式链接官方 `win-official-msvc/lib/Qt6Core.lib`（而不是 MSYS2 的 `libQt6Core.dll.a`）时，lld 报 3 个未定义符号（GNU 名字修饰找不到 MSVC 导入库中的符号）：

  ```
  ld.lld: error: undefined symbol: __declspec(dllimport) QString::QString(QChar)
  ld.lld: error: undefined symbol: __declspec(dllimport) qt_assert(char const*, char const*, int)
  ld.lld: error: undefined symbol: __declspec(dllimport) QArrayData::deallocate(QArrayData*, long long, long long)
  ```

  日志：`build/cross/probe/msvc-link.log`。**结论**：官方 MSVC Qt 包的 C++ ABI / 名字修饰与 GNU 目标不兼容；仅头文件编译可行不代表能链接。完整官方包构建需要 MSVC 工具链（ARM64 目标）、Windows SDK 与 `zlib.lib`。

### 3. 探测 B：完整编译 + 链接（MSYS2 clangarm64 Qt 6.12.1）

**B1. 工具链与 Qt 包**

- 目标三元组：`aarch64-w64-windows-gnu`，UCRT + libc++。编译器为本机 `clang++` 23.1.7，链接器为本机 `ld.lld` 23.1.7（`clang++ -fuse-ld=lld`），Qt 来自 MSYS2 `clangarm64` 仓库（Qt 6.12.1，ARM64 PE DLL/导入库）。
- `clangarm64.db` 来自 <https://repo.msys2.org/mingw/clangarm64/clangarm64.db.tar.zst>；包从 <https://mirrors.ustc.edu.cn/msys2/mingw/clangarm64/> 下载；11 个包全部按 DB 中 `SHA256SUM` 校验通过并解压到 `build/cross/sysroot/`（前缀 `clangarm64/`）：

  | 包 | 版本 | 压缩大小 (B) | SHA256 |
  | --- | --- | ---: | --- |
  | `mingw-w64-clang-aarch64-headers` | 14.0.0.r777.g38da246f8-2 | 10,028,736 | `7533c156d90fa5e97e8c75a5cd0e18c61086db27d65b9a6d5f174cfc2db8ea5f` |
  | `mingw-w64-clang-aarch64-crt` | 14.0.0.r777.g38da246f8-2 | 3,778,472 | `e091643f14148f3026722a6021309272552c7c7144b09e505cb2f46e74429936` |
  | `mingw-w64-clang-aarch64-winpthreads` | 14.0.0.r777.g38da246f8-2 | 54,302 | `8c340657ef527f8d50c80abeb98a9bbb6dde1a6cfa41ed158bd0e0b51363f4a0` |
  | `mingw-w64-clang-aarch64-libc++` | 23.1.8-1 | 2,949,168 | `2a22f69961ab9d8a4a8aede4830c5b34bb103dbf24b888fcfdc6aa39fd09cb0c` |
  | `mingw-w64-clang-aarch64-libc++-runtime` | 23.1.8-1 | 504,560 | `93dea03dc2b424653b34462dea5039a5de011947cdf51fc51140aa9353f5cc5a` |
  | `mingw-w64-clang-aarch64-libunwind` | 23.1.8-1 | 78,906 | `7ba9990ba962d3541c612bb9bbadabe6a50b6cdb127a3b6a25d632ec62e3d806` |
  | `mingw-w64-clang-aarch64-compiler-rt` | 23.1.8-1 | 108,191 | `8d596f455794dea85fc765e76a75c0f042ab357328132b0e62ac535667aebcec` |
  | `mingw-w64-clang-aarch64-windows-default-manifest` | 20260815-1 | 2,738 | `d1ae38962c4b0381f17eec3b444da7c051f76dbea0571555ddfa89b919e0cab0` |
  | `mingw-w64-clang-aarch64-zlib` | 1.4-3 | 904,028 | `8f4ec871cfa7d479916c66345fc661600ddace5d69933b615520b2b13e26bd25` |
  | `mingw-w64-clang-aarch64-qt6-base` | 6.12.1-3 | 20,332,999 | `2cd30a130118889da71bd1d71c621290a5cb14122ed063fabe45d6243ca8cea5` |
  | `mingw-w64-clang-aarch64-qt6-svg` | 6.12.1-1 | 305,412 | `2502cbbda48e36785e6ab5aa702912869e3861a9bf593f34202cb09553867fb1` |

- 目标 Qt 版本核对：`lib/pkgconfig/Qt6Core.pc` 与 `Qt6Svg.pc` 均为 `Version: 6.12.1`，`include/qt6/QtCore/qtversion.h` 为 `QT_VERSION_STR "6.12.1"`。目标 Qt 的 `qmake6.exe`、`share/qt6/bin/moc.exe`、`rcc.exe` 都是 ARM64 PE，Linux 不能执行；因此使用**宿主机 Qt 6.12.1** 的 `/usr/lib/qt6/moc`、`/usr/lib/qt6/rcc` 生成代码（同版本，源码生成与目标无关）。本项目有 `Q_OBJECT` 的头文件为 `catalogdialog.h`、`import.h`、`launch.h`、`moddialog.h`；资源为 `assets/art.qrc`。
- 注意：这是 **MSYS2 独立构建的 Qt 6.12.1（clangarm64，UCRT/libc++）**，不是 Qt 官方 `win64_msvc2022_arm64` 包；它验证了项目源码与 Qt 6.12.1 头文件/ARM64 库的编译链接可行性。Qt 官方 MSVC 包的完整构建条件见上文 A3。

**B2. 编译与链接命令**

构建脚本保存在忽略目录 `build/cross/build-win-arm64.sh`（本次没有把脚本入仓；核心命令如下）：

```sh
SYS=$PWD/build/cross/sysroot/clangarm64
GEN=$PWD/build/cross/win-arm64/gen
OBJ=$PWD/build/cross/win-arm64/obj
OUT=$PWD/build/cross/win-arm64
MOC=/usr/lib/qt6/moc
RCC=/usr/lib/qt6/rcc
QT_INC="-I$SYS/include/qt6 -I$SYS/include/qt6/QtCore -I$SYS/include/qt6/QtGui \
  -I$SYS/include/qt6/QtWidgets -I$SYS/include/qt6/QtNetwork -I$SYS/include/qt6/QtConcurrent \
  -I$SYS/include/qt6/QtSvg"
COMMON="--target=aarch64-w64-windows-gnu -std=c++17 -O2 -DNDEBUG -DQT_NO_DEBUG \
  -DUNICODE -D_UNICODE -DWIN32 -DMINGW_HAS_SECURE_API=1 -fexceptions -Wno-ignored-attributes \
  -nostdinc++ -isystem $SYS/include/c++/v1 -isystem $SYS/include -isystem /usr/lib/clang/23/include \
  -resource-dir $SYS/lib/clang/23"

# 1) 代码生成（宿主机 Qt 6.12.1 工具）
for h in catalogdialog import launch moddialog; do
  $MOC $QT_INC -Isrc src/$h.h -o $GEN/moc_$h.cpp
done
$RCC -name art assets/art.qrc -o $GEN/qrc_art.cpp

# 2) 编译：GUI 35 个 launcher.pro 源文件 + 4 个 moc + qrc_art（共 40 个对象）
#    CLI  25 个 src 源文件 + launcher-cli.cpp + 1 个 moc（launch）（共 27 个对象）
clang++ $COMMON $QT_INC -Isrc -I$GEN -c src/main.cpp -o $OBJ/main.o   # 其余同理
# CLI 额外：clang++ $COMMON $QT_INC -Isrc -I$GEN -c tools/launcher-cli.cpp -o $OBJ/launcher-cli.o

# 3) 链接
#    GUI_OBJS：$OBJ/{main,home,...}.o（35 个）+ moc_{catalogdialog,import,launch,moddialog}.o + qrc_art.o（共 40 个）
#    CLI_OBJS：$OBJ/cli_{...}.o（25 个）+ cli_moc_launch.o + launcher-cli.o（共 27 个）
clang++ --target=aarch64-w64-windows-gnu -stdlib=libc++ -rtlib=compiler-rt -unwindlib=libunwind \
  -fuse-ld=lld -B$SYS/lib -L$SYS/lib -resource-dir $SYS/lib/clang/23 -nostdinc++ \
  -isystem $SYS/include/c++/v1 -isystem $SYS/include -isystem /usr/lib/clang/23/include \
  -Wl,-subsystem,windows -o $OUT/local-launcher.exe "${GUI_OBJS[@]}" \
  -lQt6Widgets -lQt6Gui -lQt6Core -lQt6Network -lQt6Concurrent -lQt6Svg -lz \
  -lgdi32 -lcomdlg32 -loleaut32 -limm32 -lwinmm -lws2_32 -lole32 -luuid \
  -luser32 -ladvapi32 -lshell32 -lcomctl32 -lshlwapi -lversion

clang++ --target=aarch64-w64-windows-gnu -stdlib=libc++ -rtlib=compiler-rt -unwindlib=libunwind \
  -fuse-ld=lld -B$SYS/lib -L$SYS/lib -resource-dir $SYS/lib/clang/23 -nostdinc++ \
  -isystem $SYS/include/c++/v1 -isystem $SYS/include -isystem /usr/lib/clang/23/include \
  -Wl,-subsystem,console -o $OUT/launcher-cli.exe "${CLI_OBJS[@]}" \
  -lQt6Core -lQt6Network -lQt6Concurrent -lz \
  -lws2_32 -lole32 -luuid -luser32 -ladvapi32 -lshell32 -lcomctl32
```

源码/对象清单以实际脚本 `build/cross/build-win-arm64.sh` 为准（GUI 对象 40 个、CLI 对象 27 个，合计 67 个）。

本次 Windows ARM64 构建直接调用 clang++/lld，没有使用 qmake；目标 Qt 的 `qmake6.exe`/`moc.exe`/`rcc.exe` 是 ARM64 PE，Linux 不能执行。若后续要把该目标接入 qmake，需要为目标 Qt 提供可用的 mkspec/qt.conf 或改在 Windows ARM64 上生成；同时需核对 `.pro` 的 zlib 作用域（`launcher.pro` / `tools/cli.pro` 目前是 `win32-msvc: zlib.lib` 与 `win32-g++: -lz`，本次直接链接 `-lz`）。

**B3. 结果（2026-12-22 21:00 干净重建）**

- 干净重建（先删 `build/cross/win-arm64`）耗时 96 s，rc=0；`grep -rl 'error:' logs/*.log` 为空；共 67 个 ARM64 COFF 对象文件。完整日志：`build/cross/win-arm64-build.log`。
- 目标三元组使 `_WIN32` / `Q_OS_WIN` 分支实际启用：`gameruntime.cpp`、`home.cpp`、`java.cpp`、`launch.cpp`、`readiness.cpp`、`versionmeta.cpp` 等文件中的 Windows 代码路径都参与了编译（`optifineinstall.cpp` 的 macOS 分支按预期未参与）。**未发现需要为 ARM64 编译修改源码或项目文件的问题**（本次改动仅限本文与工单 32/34 的 Comments）。
- 产物：

  | 产物 | 大小 (B) | SHA256 | `file` / `llvm-readobj` |
  | --- | ---: | --- | --- |
  | `local-launcher.exe` | 3,288,064 | `28f8f40892828c1828f6a34acdbda88cb6f5301fc80242e47774da5daed89896` | `PE32+ executable for MS Windows 6.00 (GUI), ARM64, 7 sections`；`COFF-ARM64`，`Machine: IMAGE_FILE_MACHINE_ARM64 (0xAA64)`，`Subsystem: IMAGE_SUBSYSTEM_WINDOWS_GUI (0x2)` |
  | `launcher-cli.exe` | 2,577,408 | `c118679ec5f11ba799f10ff6ec3d9e8ab18325c2918cb75cbbb8956dd07023be` | `PE32+ executable for MS Windows 6.00 (console), ARM64, 7 sections`；`COFF-ARM64`，`Machine: 0xAA64`，`Subsystem: IMAGE_SUBSYSTEM_WINDOWS_CUI (0x3)` |

- 导入表（`llvm-readobj --coff-imports` 的 `Name:` 汇总）：
  - `local-launcher.exe`：`Qt6Core.dll`、`Qt6Gui.dll`、`Qt6Widgets.dll`、`Qt6Network.dll`、`libc++.dll`、`libz-1.dll`、`KERNEL32.dll`、`api-ms-win-crt-{environment,heap,locale,math,private,runtime,stdio,string}-l1-1-0.dll`。
  - `launcher-cli.exe`：`Qt6Core.dll`、`Qt6Network.dll`、`libc++.dll`、`libz-1.dll`、`KERNEL32.dll`、同一组 `api-ms-win-crt-*`。
  - `Qt6Svg` 与 `Qt6Concurrent` 按 `.pro` 的 `QT +=` 被链接，但代码没有直接引用其符号，最终导入表不含它们（全文源码检索也无 `QtSvg`/`QSvg` 头文件或符号）；`Qt6Widgets.dll` 自身会带出 QtGui/Core 等依赖。
- 运行时前置（**未部署、未运行、未验证**）：至少需随程序放置 `Qt6Core.dll`、`Qt6Gui.dll`、`Qt6Widgets.dll`、`Qt6Network.dll`、`libc++.dll`、`libz-1.dll`，以及 Qt 平台插件 `share/qt6/plugins/platforms/qwindows.dll`（已确认该 DLL 为 ARM64 PE；图像/SVG 等插件按需）。这些 DLL 在 `build/cross/sysroot/clangarm64/bin/` 与 `share/qt6/plugins/` 中存在，但本次没有组装运行目录、没有运行任何 Windows ARM64 进程。
- **未做/边界**：没有 Windows ARM64 真机或模拟器运行测试；没有验证平台插件加载、界面、账户/登录、下载、启动游戏；没有编译测试套件；没有用官方 MSVC Qt 包完成链接；没有打包/安装器。

### 4. 达到完整构建所需条件（Windows ARM64）

- **本次已达成**：只要有上述 MSYS2 clangarm64 Qt 6.12.1 + 本机 clang/lld（Linux）即可重复完成 GUI/CLI 的完整编译与链接；不需要 Windows 主机。
- **若要链接 Qt 官方 `win64_msvc2022_arm64` 包**：
  1. MSVC 2022 工具链（含 ARM64 目标的 `cl.exe`/`link.exe`/`lib.exe`）与 Windows 11 SDK（`Windows.h`、`vcruntime.h`、UCRT、`ws2_32.lib` 等）——本机没有；可在 Windows ARM64/x64 主机上安装 Build Tools，或提供等价 MSVC 环境。
  2. Qt 6.12.1 `win64_msvc2022_arm64`（qtbase/qtsvg 等）与 qmake 生成的 NMake/Makefile；项目 `launcher.pro` 的 `win32-msvc: LIBS += zlib.lib` 要求自备 MSVC zlib（如 vcpkg 的 `zlib.lib`，或从 zlib 源码构建），`zlib.lib` 不在仓库内。
  3. 链接后同样需部署 `Qt6*.dll`、平台插件、MSVC 运行库与 `zlib1.dll` 等；运行时仍需在 Windows ARM64 真机上验证（本任务不做）。
- 若使用 llvm-mingw 发行包替代本机 clang + MSYS2 sysroot：可用 `llvm-mingw-20261215-ucrt-ubuntu-22.04-x86_64.tar.xz` 的 `aarch64-w64-windows-gnu-clang++` 与 MSYS2 clangarm64 Qt（同 UCRT/libc++ ABI）；本次未实际下载完整包验证，列为可选路线。

---

## 二、macOS x86_64 / arm64

### 1. 官方 Qt 包与工具链现状（已核对）

- 仓库：<https://ftp.fau.de/qtproject/online/qtsdkrepository/mac_x64/desktop/qt6_6121/qt6_6121/qt.qt6.6121.clang_64/>
- 下载并校验：
  - `6.12.1-0-202611180803qtbase-MacOS-MacOS_26-Clang-MacOS-MacOS_26-X86_64-ARM64.7z`（32,079,204 B，SHA1 实际 = 官方 `4af6a785e42da26c54ef99d6b0230252b2ee9c16`）
  - `6.12.1-0-202611180803qtsvg-MacOS-MacOS_26-Clang-MacOS-MacOS_26-X86_64-ARM64.7z`（420,426 B，SHA1 实际 = 官方 `b9518ce0afe5a6a24a5b9c609465a470fbd06b7a`）
  - 解压到 `build/cross/mac-qt/`。
- `config_qtbase.summary`：`Building for: macx-clang (x86_64;arm64)`，`Compiler: clang (Apple) 17.0.0.17000319`。Qt 包为 **universal**（x86_64 + arm64）。
- 包内 `bin/qmake6`、`libexec/moc`、`libexec/rcc`、`lib/QtCore.framework/Versions/A/QtCore` 经 `file` 确认为 Mach-O universal binary（x86_64 + arm64）或 Mach-O dylib；在 Linux 上执行 `bin/qmake6 -v` 返回“无法执行二进制文件: 可执行文件格式错误”（`Exec format error`）。因此交叉构建需用宿主机 Qt 6.12.1 的 moc/rcc，或在实际 Mac 上运行目标 qmake/moc。
- 头文件布局为 framework 布局：`lib/QtCore.framework/Headers/*.h` 等；`include/QtCore/qlist.h` 是转发头（`#include_next <QtCore/qlist.h>`），所以编译时必须加 `-F build/cross/mac-qt/lib`，否则会出现自包含递归；`include/QtCore/qconfig.h` 只是另一份框架配置的转发头。

### 2. 本机工具链能力探测（仅为工具链探测，不是项目编译）

- `clang++ --target=x86_64-apple-macos13 -c probe.cpp` → `Mach-O 64-bit x86_64 object`；`--target=arm64-apple-macos13` → `Mach-O 64-bit arm64 object`（`probe.cpp` 只有 `int add(int,int)`，无任何头文件）。产物：`build/cross/mac-probe/probe-x86_64.o`、`probe-arm64.o`。
- 本机还存在 `ld64.lld`（LLD 23.1.7）、`llvm-otool`、`llvm-install-name-tool`；**但它们不能替代 Apple SDK 的头文件、libc++、libSystem 与框架**。
- **未**构造任何假 SDK / 假 Apple 头文件，**未**用 Linux 头文件冒充 macOS 编译。

### 3. 真实编译尝试与精确阻塞点

用目标 Qt 头文件与 framework 搜索路径，对 `src/main.cpp` 做仅编译探测（x86_64 与 arm64 两目标）：

```sh
M=$PWD/build/cross/mac-qt
clang++ --target=x86_64-apple-macos13 -std=c++17 -F$M/lib \
  -I$M/include -I$M/include/QtCore -I$M/include/QtGui -I$M/include/QtWidgets \
  -I$M/include/QtNetwork -I$M/include/QtConcurrent -I$M/include/QtSvg -Isrc \
  -fsyntax-only src/main.cpp
# arm64 目标仅把 --target 换成 arm64-apple-macos13
```

两个目标都在同一个位置终止（日志：`build/cross/mac-probe/project-{x86_64,arm64}.log`）：

```
.../mac-qt/lib/QtCore.framework/Headers/qsystemdetection.h:55:12: fatal error: 'TargetConditionals.h' file not found
   55 | #  include <TargetConditionals.h>
      |            ^~~~~~~~~~~~~~~~~~~~~~
1 error generated.
```

- `TargetConditionals.h` 是 Apple SDK（`MacOSX.sdk/usr/include`）提供的系统头；本机在 `/usr`、`/opt`、`$HOME/.local` 等目录搜索 `TargetConditionals.h`、`MacOSX*.sdk` 均无结果；合并搜索 `Availability.h` 只命中 `/usr/include/clang/AST/Availability.h`（编译器 AST 头，不是 SDK）。
- 后续还会依次缺少：`Availability.h`（`qsystemdetection.h:183` 引用）、`AvailabilityMacros.h`、Darwin libc++ 头（`<atomic>`、`<type_traits>` 等；本机无 Darwin libc++）、`libSystem`/`libz` 等 stub 库、Apple 框架头文件。
- 本机 `xcrun`、`xcodebuild`、`codesign` 均不存在；没有 `/Applications/Xcode*.app`、`/Library/Developer/CommandLineTools` 或任何 `MacOSX*.sdk`。

### 4. macOS Qt 包实际依赖（用于阻塞清单）

- mac Qt 头文件中出现的 Apple 头文件/框架（`grep` 框架 Headers）：`TargetConditionals.h`、`AvailabilityMacros.h`、`CoreFoundation/CoreFoundation.h`、`CoreGraphics/CoreGraphics.h`、`CoreServices/CoreServices.h`、`CoreText/CoreText.h`、`Foundation/Foundation.h`、`Foundation/NSObject.h`、`ApplicationServices/ApplicationServices.h`、`Carbon/Carbon.h`、`OpenGL/gl*.h`、`QuartzCore/CAMetalLayer.h`、`mach/port.h`、`sys/*.h` 等。
- `llvm-otool -L` 显示 mac Qt 库直接依赖的 Apple 系统框架/库包括：`IOKit`、`CoreFoundation`、`Foundation`、`DiskArbitration`、`AppKit`、`ApplicationServices`、`CoreServices`、`Security`、`UniformTypeIdentifiers`、`Carbon`、`OpenGL`、`ImageIO`、`CoreGraphics`、`CoreText`、`Metal`、`QuartzCore`、`SystemConfiguration`、`CFNetwork`、`Network`、`GSS`、`libz.1.dylib`、`libc++.1.dylib`、`libSystem.B.dylib`、`libresolv.9.dylib` 等。
- 项目 `launcher.pro` 在 macOS 用系统 zlib（`unix: LIBS += -lz`，由 SDK 的 `libz.tbd` 提供）并要求 Qt Widgets/Concurrent/SVG/Network；macOS 下 qmake 默认 `CONFIG += app_bundle`，`macx-clang` 的 `mkspecs/features/mac/sdk.prf` 会通过 `/usr/bin/xcrun --sdk macosx --show-sdk-path` 解析 SDK（`sdk.prf:21`、`:56`），本机没有 `xcrun`，因此即使下载了 mac Qt 包，qmake 交叉构建也无法解析 SDK。

### 5. 最小阻塞清单

1. **Apple macOS SDK**（`MacOSX.sdk`，来自 Xcode 或 Command Line Tools；须由用户从 Apple 合法取得，不能再分发，本机无法下载）：提供 Darwin libc/libc++ 头、`TargetConditionals.h`、`Availability.h`、`libSystem.tbd`、`libz.tbd`、`libc++.tbd`、`libobjc` 与所有 Apple 框架头/tbd。这是当前第一阻塞点。
2. **Apple 工具链/签名工具**：`xcrun`/SDK 解析、`ld`（或 osxcross 的 `ld64` / `ld64.lld` + SDK stub）、`codesign`（arm64 Mach-O 至少需 ad-hoc 签名才能在 Apple 芯片上运行；本次只编译不要求运行，但完整交付需要）、`lipo`（通用二进制）、`macdeployqt`。qmake + `macx-clang` 依赖 `/usr/bin/xcrun`。
3. **Qt macOS 工具**：目标 `qmake`/`moc`/`rcc` 是 Mach-O，Linux 不能执行；只能用宿主机 Qt 6.12.1 的 moc/rcc（可做，本次已用同版本验证），或在实际 Mac 上运行目标工具；若用 qmake 交叉到 macOS，需要自定义 mkspec / CMake 绕过 `xcrun`（或提供用户自建的 SDK 路径与 shim），否则 qmake 在 `sdk.prf` 报错。
4. **链接期依赖**：mac Qt 是 framework 动态库，链接需要 Apple 框架与系统库（见上）；仅用 `ld64.lld` 而无 SDK tbd/framework 不能完成链接。

### 6. 达到完整构建所需条件与可复现步骤

**推荐（真实 Mac）**：

```sh
# 1) 安装 Xcode Command Line Tools（或完整 Xcode），接受许可
xcode-select --install
# 2) 安装 Qt 6.12.1（Qt 官方 Online Installer 的 macOS 组件，或 Homebrew qt）
#    确认 qmake6 来自 Qt 6.12.1
qmake6 -v
# 3) 构建设备当前架构（或指定通用二进制）
qmake6 -o build/app/Makefile launcher.pro CONFIG+=release
make -C build/app -j"$(sysctl -n hw.ncpu)"
# 通用二进制示例：
# qmake6 -o build/app/Makefile launcher.pro CONFIG+=release \
#   QMAKE_APPLE_DEVICE_ARCHS="x86_64 arm64" QMAKE_MACOSX_DEPLOYMENT_TARGET=13.0
# 4) 仅编译链路到 app bundle；签名与部署（运行前所需，本次未执行）：
codesign --force --deep --sign - build/app/local-launcher.app
macdeployqt build/app/local-launcher.app
file build/app/local-launcher.app/Contents/MacOS/local-launcher   # 期望 Mach-O x86_64 / arm64
```

- 说明：macOS 下 qmake 会生成 `local-launcher.app` bundle（`mac.conf` 默认 `CONFIG += app_bundle`）；`zlib` 由 SDK 提供（`-lz`）；`QMAKE_APPLE_DEVICE_ARCHS` 与 `QMAKE_MACOSX_DEPLOYMENT_TARGET` 是 mac Qt mkspec 的变量（已在包内 `mkspecs/features/mac/default_post.prf` 核对）。`macdeployqt` 在 Qt 包内（`bin/macdeployqt`）。
- 上述命令是**在具备 Xcode 与 Apple SDK 的 Mac 上**的复现建议，本机未执行；不代表已做运行验证。

**若坚持从 Linux 交叉编译到 macOS**：需要用户自行提供合法的 Apple SDK（如从其 Xcode.xip / CLT 提取的 `MacOSX.sdk`），并搭建 osxcross 或等价的 `clang -isysroot <sdk> -F <sdk>/System/Library/Frameworks` 工具链；用宿主机 moc/rcc 生成代码、绕过 qmake 的 `xcrun` 解析（自定义 mkspec 或 CMake），链接时使用 SDK 的 libc++/libSystem/框架；arm64 运行前还需 ad-hoc 签名（`codesign` 或 `rcodesign`）。本机没有合法可用的 SDK，故未继续；不应当从不明来源下载 Apple SDK 或伪造 SDK。

---

## 三、未完成项与边界

- **未运行任何目标程序**：Windows ARM64 的 exe 未在 Windows 或模拟器中启动；macOS 未生成可执行文件。按用户要求，不同架构/系统只做编译验证，不做运行测试。
- **工单 32 / 34 各自的 4 个实机验收框保持未勾**：本任务只在工单 Comments 记录编译可行性结论与阻塞项，未声称运行验证、未改动其他工单。工单 32 的 Windows x86_64 部分由 task-55 负责，本任务的 Windows ARM64 结论不替代 x86_64；工单 34 的两种 Mac 均未完成编译，也没有运行证据。
- **Windows ARM64 未完成**：官方 Qt 6.12.1 `win64_msvc2022_arm64` 包的完整链接（需 MSVC + Windows SDK + `zlib.lib`）；Qt 官方包构建产物；DLL/插件部署与真机运行；自动化测试交叉编译。
- **macOS 未完成**：真实项目编译（x86_64/arm64 都阻塞在 Apple SDK）；官方 Qt 包下的 qmake 构建；链接/签名/打包/运行。仅完成工具链能力探测（Mach-O 对象生成）与缺项清单。
- **产物与日志位置**（均在忽略目录、未入库）：
  - Windows ARM64：`build/cross/win-arm64/local-launcher.exe`、`launcher-cli.exe`、`obj/`（67 个 ARM64 COFF）、`logs/`、`build/cross/win-arm64-build.log`；官方 MSVC 头文件探测对象在 `build/cross/win-official-msvc/probe-obj/`，日志在 `build/cross/probe/`。
  - macOS：`build/cross/mac-probe/probe-{x86_64,arm64}.o`、`project-{x86_64,arm64}.log`；mac Qt 包在 `build/cross/mac-qt/`。
  - 下载与工具链：`build/cross/dl/`、`build/cross/sysroot/`；构建脚本 `build/cross/build-win-arm64.sh`。
