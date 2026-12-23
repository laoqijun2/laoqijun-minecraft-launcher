# 工单 33 准备性验证：Linux ARM64 交叉编译（仅编译）

**状态截至 2026-12-22。** 按用户最新口径，**非本机架构/系统只做编译验证，不做运行测试**：本机是 Linux AMD64，没有 ARM64 设备，也没有使用 qemu、转译层或容器模拟运行。本次在独立工作树 `build/worktrees/cross-linux-arm`（分支 `cross-linux-arm`，基于集成点 `b1cd45f`）为 `aarch64-linux-gnu` 真实交叉编译了 GUI 启动器 `local-launcher` 与命令行工具 `launcher-cli`，产出真实 AArch64 ELF。**没有在 ARM64 上运行任何程序**，因此本文不声称运行/实机结果，也不勾选工单 33 中要求 ARM64 与双架构实机的复选框。Linux AMD64 的既有实测保持，并在本分支上重新做了构建与全量回归。

## 结论摘要

| 产物 | 目标架构 | 大小 | SHA256 | 直接动态依赖（`DT_NEEDED`） |
| --- | --- | --- | --- | --- |
| `build/cross-linux-arm/local-launcher`（GUI） | `ELF 64-bit LSB pie executable, ARM aarch64` | 2,959,696 字节 | `e1c4ef5563fdd52c46b0883b186ca3d8b788588ff296fcb31252e1911ee83e9f` | `libQt6Widgets.so.6`、`libQt6Gui.so.6`、`libQt6Core.so.6`、`libQt6Network.so.6`、`libQt6Concurrent.so.6`、`libQt6Svg.so.6`、`libstdc++.so.6`、`libm.so.6`、`libgcc_s.so.1`、`libc.so.6` |
| `build/cross-linux-arm/launcher-cli`（CLI） | `ELF 64-bit LSB pie executable, ARM aarch64` | 2,273,400 字节 | `77801813ad1e8cd2c60258c4967b3387ff5c364966c3b06aa09868c6ed0ee9d8` | `libQt6Core.so.6`、`libQt6Network.so.6`、`libQt6Concurrent.so.6`、`libstdc++.so.6`、`libm.so.6`、`libgcc_s.so.1`、`libc.so.6` |

- 两个产物均通过 `file` / `readelf -h` 确认为 AArch64：`Class: ELF64`、`Data: 2's complement, little endian`、`Type: DYN (Position-Independent Executable file)`、`Machine: AArch64`；程序解释器为 `/lib/ld-linux-aarch64.so.1`。
- **没有修改任何项目源码或工程文件**：`src/`、`tools/`、`launcher.pro`、`tests/` 与 `b1cd45f` 完全一致；交叉编译不需要平台适配补丁（Linux 路径、`Q_OS_LINUX`、`Q_PROCESSOR`/架构判定已支持 arm64）。因此 Linux AMD64 行为不变；本分支仍重建了 AMD64 并运行全量套件（见下）。
- 从零构建（清空工具链、Qt、zlib、下载缓存后由脚本重新下载、解压、编译，`cross-build-fresh.log`）与首次构建得到**相同 SHA256**；脚本可重复执行。
- 交叉编译只有一条与主机相同的 Qt 6.12 弃用警告（`src/liteloadermeta.cpp:507` 的 `QDateTime::fromSecsSinceEpoch(qint64, Qt::TimeSpec)`），无错误；主机 Qt 6.12.1 构建也有同一警告。
- 产物位于被忽略的 `build/cross-linux-arm/`，不提交；提交的是构建脚本、本文与工单记录。

## 构建环境与来源

**主机：**

| 项目 | 值 |
| --- | --- |
| 发行版/内核 | CachyOS（Arch 系），`Linux cachyos-x8664 7.3.9-1-cachyos #1 SMP PREEMPT_DYNAMIC ... x86_64 GNU/Linux` |
| CPU/内存 | 6 核，16 GiB（约 15 GiB 可用） |
| 主机 Qt | Qt 6.12.1（`qmake6 -v`：`Using Qt version 6.12.1 in /usr/lib`） |
| 主机 Qt 工具 | `/usr/lib/qt6/moc`（`moc 6.12.1`）、`/usr/lib/qt6/rcc`（`rcc 6.12.1`）；注意 PATH 中 `/usr/bin/moc` 是 Qt 5.15.19，脚本显式使用 Qt 6 路径并校验版本 |
| 构建工具 | `sh`、`curl`、`bsdtar`、`7z`、`tar`、`make`、`gcc`（仅用于主机编译 zlib 的 configure 探测）；不需要 qmake/cmake/ninja |
| 日期 | 2026-12-22（UTC 构建时间戳见 `build/cross-linux-arm/build-manifest.txt`） |

**交叉工具链（Arch `extra` 仓库，x86_64 宿主上运行的 aarch64 交叉 GCC）：**

| 包 | 版本 | SHA256 |
| --- | --- | --- |
| `aarch64-linux-gnu-gcc-16.2.0-1-x86_64.pkg.tar.zst` | GCC 16.2.0-1 | `42b36d84981317c102d649ec80b6e6a45aef6da5291c90ac1c01ef331665c602` |
| `aarch64-linux-gnu-binutils-2.47-1-x86_64.pkg.tar.zst` | binutils 2.47-1 | `db7e7e0829ff5c97b2d5e746dc1218d4ac8e11229b9eeae7b667b48be1260170` |
| `aarch64-linux-gnu-glibc-2.44-1-any.pkg.tar.zst` | glibc 2.44-1 | `e897101616a45e8a4c72e3f0349eb14bd8f1422a86af504d6f0eb846c32c3d65` |
| `aarch64-linux-gnu-linux-api-headers-7.0-1-any.pkg.tar.zst` | Linux API headers 7.0-1 | `721307e67978f51c2b25a7401731bf8129e50c2f19e2bf7ab34e71c1e5fcdfde` |

- 下载源：`https://mirror.rackspace.com/archlinux/extra/os/x86_64`（脚本回退 `https://archlinux.koyanet.lv/archlinux/extra/os/x86_64`）。
- 解压到 `build/cross-linux-arm/toolchain/`；实际使用的编译器为 `toolchain/usr/bin/aarch64-linux-gnu-g++`（`aarch64-linux-gnu-g++ (GCC) 16.2.0`）与链接器 `aarch64-linux-gnu-ld`（`GNU ld (GNU Binutils) 2.47`）。
- Arch 的交叉 GCC 可重定位，但 `cc1plus` 需通过 `-B toolchain/usr/lib/gcc/aarch64-linux-gnu/16.2.0/` 才能稳定定位；脚本把该 `-B` 折进编译器调用。目标 glibc 为 2.44（`strings libc.so.6` → `GNU C Library (GNU libc) stable release version 2.44`），比 Qt arm64 包构建所用 Ubuntu 24.04 glibc 2.39 更新，未出现 glibc 版本反向不兼容。

**目标 Qt（Qt 官方在线仓库 `linux_arm64`，包目录 `qt6_6121/qt6_6121/qt.qt6.6121.linux_gcc_arm64/`）：**

| 本地文件 | 远程文件名 | SHA256 |
| --- | --- | --- |
| `qtbase.7z` | `6.12.1-0-202611180427qtbase-Linux-Ubuntu_24_04-GCC-Linux-Ubuntu_24_04-AARCH64.7z` | `3d8b0545a35d1fc7f247efabbdc596163b8b78c2414a618eba00e3d92d49434b` |
| `qtsvg.7z` | `6.12.1-0-202611180427qtsvg-Linux-Ubuntu_24_04-GCC-Linux-Ubuntu_24_04-AARCH64.7z` | `1f833f8f27dcea5257fb172839c78890bdb34c84d1a002bb26c738bddab27a39` |
| `icu.7z` | `6.12.1-0-202611180427icu-linux-Debian11.6-arm64.7z` | `8a40af7bcdb6965c1de0a37b3d5ed6dad95760307ace80b192edb996e46d8799` |

- 下载源：`https://mirrors.sau.edu.cn/qt/online/qtsdkrepository/...`（主），回退 `https://ftp.fau.de/qtproject/...`、`https://download.qt.io/...`；文件 SHA256 固定，下载后校验。
- 解压到 `build/cross-linux-arm/qt/`：Qt 6.12.1 aarch64 的 `libQt6Core/Gui/Widgets/Network/Concurrent/Svg.so.6`（`libQt6Core.so.6.12.1`）、头文件（`qt/include/QtCore` 等）、QPA 插件（`qt/plugins/platforms/libqxcb.so` 等）以及 ICU 73.2（`libicuuc.so.73.2`、`libicui18n.so.73.2` 等，位于 `qt/` 根目录而非 `qt/lib/`）。
- `qt/config_qtbase.summary` 记录该 Qt 构建启用 `GLib`、`ICU`、`FreeType`（system）、`Fontconfig`、`xkbcommon`、`xcb` 等系统库特性；`qt/mkspecs/qconfig.pri` 中 `QT_VERSION = 6.12.1`。
- 目标 Qt 库的符号版本要求：`libQt6Core/Widgets/Svg` 最高 `GLIBC_2.35`，`libQt6Gui/Network` 最高 `GLIBC_2.38`（与 Ubuntu 24.04 glibc 2.39 构建一致）。

**zlib：** 源码 `zlib-1.3.1.tar.gz`（`https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz`，SHA256 `9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23`），用 `aarch64-linux-gnu-gcc` 交叉编译为静态 `libz.a`（`build/cross-linux-arm/zlib-install/lib/libz.a`；`ar x` 出的 `adler32.o` 等为 `ELF 64-bit LSB relocatable, ARM aarch64`）。GUI/CLI 的 `-lz` 由该静态库满足，产物本身不依赖目标机 `libz.so.1`（Qt 库仍需要，见下）。

## 方法与关键命令

可复现脚本为提交的 [`scripts/cross-build-linux-arm64.sh`](../../scripts/cross-build-linux-arm64.sh)。在任意 Linux x86_64 主机（带上述主机工具、联网）上：

```sh
cd build/worktrees/cross-linux-arm
./scripts/cross-build-linux-arm64.sh
# 可指定并行度：JOBS=1 ./scripts/cross-build-linux-arm64.sh
# 主机 moc/rcc 不在默认位置时：HOST_MOC=/path/moc HOST_RCC=/path/rcc ./scripts/cross-build-linux-arm64.sh
```

脚本流程：

1. 校验并准备主机 Qt 6.12.1 的 `moc`/`rcc`（版本必须与目标 Qt 头文件版本一致）。
2. 需要时下载并 SHA256 校验 Arch 交叉工具链 4 个包、Qt 3 个包、zlib 源码；`bsdtar` 解压工具链、`7z` 解压 Qt（Qt 包的符号链接布局会使 7z 报 `Dangerous link via another link` 并以非零码退出，脚本以关键库是否存在为准并记录该提示）。
3. 需要时用 aarch64 `gcc` 交叉编译静态 zlib 1.3.1。
4. 解析 `launcher.pro` / `tools/cli.pro` 的 `SOURCES`、`HEADERS`、`RESOURCES`（与 qmake 相同清单，不重复维护文件列表）；对每个头文件运行主机 Qt 6 `moc`（无 `Q_OBJECT` 的头文件只产生空文件），对每个 `.qrc` 运行主机 `rcc`。
5. 用 `aarch64-linux-gnu-g++` 编译全部源文件并链接；`launcher.pro` 的 GUI 目标与 `tools/cli.pro` 的 CLI 目标分别输出到 `build/cross-linux-arm/local-launcher`、`build/cross-linux-arm/launcher-cli`。
6. 输出 `file`/`readelf` 摘要与 `build/cross-linux-arm/build-manifest.txt`（主机、工具链版本、下载 SHA256、产物 SHA256/大小）。

关键编译/链接参数（脚本内实际使用；`$ROOT` 为工作树根，`$B` 为 `build/cross-linux-arm`）：

```sh
# 编译（每个 .cpp、moc_*.cpp、qrc_*.cpp 一次，可并行）
"$B/toolchain/usr/bin/aarch64-linux-gnu-g++" \
  -B"$B/toolchain/usr/lib/gcc/aarch64-linux-gnu/16.2.0/" \
  -std=c++17 -fPIC -O2 -DNDEBUG -DQT_NO_DEBUG \
  -DQT_WIDGETS_LIB -DQT_GUI_LIB -DQT_CORE_LIB -DQT_NETWORK_LIB -DQT_CONCURRENT_LIB -DQT_SVG_LIB \
  -I"$ROOT/src" -I"$B/zlib-install/include" \
  -I"$B/qt/include" -I"$B/qt/include/QtCore" -I"$B/qt/include/QtGui" \
  -I"$B/qt/include/QtWidgets" -I"$B/qt/include/QtNetwork" \
  -I"$B/qt/include/QtConcurrent" -I"$B/qt/include/QtSvg" \
  -c "$ROOT/src/main.cpp" -o "$B/obj/gui/src_main.cpp.o"

# 链接（GUI）
"$B/toolchain/usr/bin/aarch64-linux-gnu-g++" -B"$B/toolchain/usr/lib/gcc/aarch64-linux-gnu/16.2.0/" \
  -L"$B/qt/lib" -Wl,-rpath-link,"$B/qt/lib" -Wl,-rpath-link,"$B/qt" \
  -Wl,--allow-shlib-undefined \
  -o "$B/local-launcher" "$B"/obj/gui/*.o -L"$B/zlib-install/lib" -lz \
  -lQt6Widgets -lQt6Gui -lQt6Core -lQt6Network -lQt6Concurrent -lQt6Svg

# 链接（CLI）：QT 定义为 CORE/NETWORK/CONCURRENT，库为 -lQt6Core -lQt6Network -lQt6Concurrent
```

说明：

- `moc`/`rcc` 用主机 Qt 6 工具生成 `moc_*.cpp`、`qrc_art.cpp`，再用 aarch64 编译器编译；`moc` 版本与目标头文件一致（6.12.1），不存在跨版本 moc 不一致。
- `-B` 让交叉 GCC 找到自己的 `cc1plus`；`-Wl,-rpath-link,$B/qt/lib` 与 `-Wl,-rpath-link,$B/qt` 分别指向 Qt 库与 ICU 库（ICU 在 `qt/` 根目录）。
- `-Wl,--allow-shlib-undefined` 的原因见下一节；它只放行**共享库内部**对目标系统库的引用，本项目源文件之间、以及项目对 Qt 公开 API 的引用在链接时全部解析。
- 产物不写入 RPATH；`local-launcher`/`launcher-cli` 只声明对 Qt 模块和基础运行库的 `DT_NEEDED`。

## 产物验证

`file` 与 `readelf -h`（英文输出）：

```
$ file build/cross-linux-arm/local-launcher build/cross-linux-arm/launcher-cli
local-launcher: ELF 64-bit LSB pie executable, ARM aarch64, version 1 (GNU/Linux), dynamically linked, interpreter /lib/ld-linux-aarch64.so.1, BuildID[sha1]=4164b5d38cb64ffc11577d3c09be046cbab58f53, for GNU/Linux 3.7.0, with debug_info, not stripped
launcher-cli:   ELF 64-bit LSB pie executable, ARM aarch64, version 1 (GNU/Linux), dynamically linked, interpreter /lib/ld-linux-aarch64.so.1, BuildID[sha1]=b891c496480f08ec9c15ac6f99ff4a966f5f2f59, for GNU/Linux 3.7.0, with debug_info, not stripped

$ readelf -h build/cross-linux-arm/local-launcher
  Class:                             ELF64
  Data:                              2's complement, little endian
  Type:                              DYN (Position-Independent Executable file)
  Machine:                           AArch64
  Entry point address:               0x1d340
$ readelf -h build/cross-linux-arm/launcher-cli
  Class:                             ELF64
  Type:                              DYN (Position-Independent Executable file)
  Machine:                           AArch64
  Entry point address:               0x12bc0
```

- 解释器：`[Requesting program interpreter: /lib/ld-linux-aarch64.so.1]`；`GNU_STACK`/`GNU_RELRO` 正常存在。
- 符号与资源：
  - `local-launcher` 的 `nm` 输出包含 `qInitResources_art`（`rcc` 生成的 `assets/art.qrc` 资源已编入：`qrc_art.cpp`，`Q_INIT_RESOURCE` 静态构造）；`GameLauncher`、`ImportDialog`、`CatalogDialog`、`ModDependencyDialog` 的 `staticMetaObject`/`qt_metacall` 均存在（4 个 `Q_OBJECT` 头文件的 `moc_*.cpp` 非空，已编译；CLI 的 `GameLauncher` metaobject 也存在，`moc_src_launch.h.cpp` 已编译）。
  - 动态未定义符号（`readelf --dyn-syms`）：GUI 798 个、CLI 500 个，版本名仅 `Qt_6`/`Qt_6.12`（GUI 741 个）、`GLIBC_2.17/2.32/2.34`、`GLIBCXX_3.4*`、`CXXABI_1.3*`、`GCC_3.0` 及弱符号 `__gmon_start__`/`_ITM_*`；没有未解析的项目内部符号或第三方非 Qt 符号。可执行文件自身最低要求 `GLIBC_2.34`。
- 构建清单（`build/cross-linux-arm/build-manifest.txt`，忽略目录）：记录主机、`aarch64-linux-gnu-g++ (GCC) 16.2.0`、`GNU ld (GNU Binutils) 2.47`、主机 `moc/rcc 6.12.1`、目标 Qt 6.12.1、全部下载 SHA256 与两个产物 SHA256/大小。
- 本次交叉编译的 `-c`/链接日志全部在 `build/cross-linux-arm/obj/`；只有 `src/liteloadermeta.cpp:507` 的 Qt 6.12 弃用警告，无错误。该警告在主机 AMD64 构建（`host-check.log`）中同样出现，不是交叉编译引入。

## 链接放行与目标机运行前提（未做运行验证）

交叉编译 sysroot 只含 `aarch64-linux-gnu-glibc` 与 Qt/ICU 包，不含桌面系统库；Qt arm64 库自身 `DT_NEEDED` 指向这些系统库（`libQt6Core` 需要 `libglib-2.0.so.0`、`libz.so.1`、`libzstd.so.1`、`libicuuc.so.73` 等；`libQt6Gui` 需要 `libEGL.so.1`、`libX11.so.6`、`libxkbcommon.so.0`、`libGL.so.1`、`libfreetype.so.6`、`libfontconfig.so.1`、`libxkbcommon.so.0` 等；`libQt6DBus` 需要 `libdbus-1.so.3`；`libQt6Network` 需要 `libbrotlidec.so.1`）。这些库不在构建目录中，因此链接时使用 `-Wl,--allow-shlib-undefined` 放行共享库内部引用。对产物与 build 目录做依赖闭包扫描后，**未随构建提供、需由目标 ARM64 发行版提供的库**为：

```
libEGL.so.1  libGL.so.1  libX11.so.6  libbrotlidec.so.1  libdbus-1.so.3
libfontconfig.so.1  libfreetype.so.6  libglib-2.0.so.0  libxkbcommon.so.0
libz.so.1  libzstd.so.1
```

（`libQt6Widgets/Gui/Core/Network/Concurrent/Svg`、ICU 73、`libc/libm/libstdc++/libgcc_s` 已在构建目录；`ld-linux-aarch64.so.1` 来自交叉 glibc。）另需 Qt 的 QPA 平台插件（`qt/plugins/platforms/libqxcb.so` 等）及其 xcb 传递依赖；这些是 Qt arm64 包的部署内容，本次未安装到任何系统，也未在 ARM64 运行。

若将来在 ARM64 真机运行，需要：glibc ≥ 2.38（Qt 库要求；Ubuntu 24.04 的 2.39 满足）、上述桌面系统库、Qt 6.12.1 arm64 模块与 ICU 73、以及 Qt 平台插件；`local-launcher`/`launcher-cli` 无 RPATH，需要把 Qt 库放入加载器搜索路径（或设置 `LD_LIBRARY_PATH`/复制到相邻目录）。**以上均未实际运行验证**；ARM64 缺少官方 Java/原生库时的恢复路径、兼容原生库、x64 转译等工单 33 运行项也仍未验证。

## 交叉编译过程中处理的问题

**没有源码/工程改动**；问题都在构建环境与脚本层：

1. 主机 `/usr/bin/moc` 是 Qt 5.15.19；目标 Qt 6.12.1 必须用 `/usr/lib/qt6/moc`（6.12.1）。脚本显式选取 Qt 6 工具并校验 `moc/rcc` 版本等于目标 Qt 版本。
2. Qt 包内符号链接布局使 `7z x` 输出 `Dangerous link via another link` 并以非零码退出；脚本不依赖 7z 退出码，改为检查关键库（`libQt6Widgets.so.6`、`libQt6Svg.so.6`、`libicuuc.so.73`）是否存在。
3. Qt 在线仓库文件名是 `6.12.1-0-202611180427qtbase-...`（时间戳后无连字符）、ICU 为 `...icu-linux-Debian11.6-arm64.7z`；脚本按实际远程文件名构造 URL 并固定 SHA256；主镜像（SAU）不可用时自动回退 FAU/download.qt.io。
4. 交叉 GCC 的 `cc1plus` 通过 `-B toolchain/usr/lib/gcc/aarch64-linux-gnu/16.2.0/` 定位；目标 Qt 的 ICU 库在 `qt/` 根目录，故链接时同时 `-rpath-link qt/lib` 与 `-rpath-link qt`。
5. 交叉 sysroot 缺桌面系统库，共享库传递依赖用 `-Wl,--allow-shlib-undefined` 放行（见上节）；zlib 为静态交叉编译，避免产物直接依赖目标 `libz.so.1`。
6. 工作区路径含中文（`…/程序/minecraft启动器/…`）但不含空格；脚本中的路径引用按无空格假设编写（脚本头部注明），本次路径可用。

## Linux AMD64 不回归证据

本分支没有修改任何项目源码/工程文件；为确认集成点 `b1cd45f` 在 Linux AMD64 上构建与测试正常，在本工作树重新跑了 `scripts/check.sh`（使用主机 Qt 6.12.1，忽略目录 `build/app`、`build/cli`、`build/<suite>`）：

- 主机 GUI `build/app/local-launcher`（x86-64）与 CLI `build/cli/launcher-cli`（x86-64）均重新编译成功。
- 全量 28 个自动化套件：**28/28 全部通过，610 项通过、0 失败、1 跳过**（`build/cross-linux-arm/host-check-rerun.log`；跳过项为 `tst_importzip::realExperimentalZipRun`，需设置 `LAUNCHER_REAL_EXPERIMENTAL_ZIP`，与本次无关）。
- 诚实记录一次并发干扰：第一次全量运行与交叉编译同时进行（CPU 争用）时，`tst_importzip::duplicateImportFailureAndCancelKeepPreparedInstance()` 曾失败一次（`canceled.canceled` 返回 FALSE，`tests/tst_importzip.cpp(1134)`），随后单独重跑该套件 3/3 通过，在无并发负载的完整重跑中也通过。该失败与本次改动无关（本任务未改源码），但记录为本机高负载下的间歇现象；未据此修改测试或源码。
- 主机构建同样出现 `src/liteloadermeta.cpp:507` 的 Qt 6.12 弃用警告；无新增警告/错误来自本次改动。

## 未完成项与边界

- **Linux ARM64 运行验证未做**：本机无 ARM64 设备，按用户口径不跑模拟/转译；ARM64 上启动器实际启动、Qt 平台插件加载、系统库版本匹配、Java/游戏原生库与缺包/兼容库/转译路径全部待验证（工单 33 复选框保持未勾选）。
- **ARM64 交叉编译仅覆盖启动器本身（GUI + CLI）**：未构建 Qt 本身、未部署 ARM64 运行环境/插件/系统库，未在 ARM64 上打开窗口或启动游戏；未测试 ARM64 产物与真实 ARM64 Java/游戏库的交互。
- **Windows/macOS 与 32/34 工单**：不在本任务范围，仍待对应任务（task-55/task-57/task-42/task-44）。
- 未改 `docs/spec-status.md`（由 lead/merger 汇总）；未合并 root、未 push。

## 复现与证据位置

- 提交文件：`scripts/cross-build-linux-arm64.sh`、`docs/evidence/cross-compile-linux-arm64.md`、`.scratch/qt-minecraft-launcher/issues/33-linux-validation.md`。
- 忽略目录（可现场复核，不提交）：`build/cross-linux-arm/` 下 `local-launcher`、`launcher-cli`、`build-manifest.txt`、`cross-build.log`、`cross-build-fresh.log`、`host-check-rerun.log`、`obj/`、`downloads/`（含 8 个固定 SHA256 的原始下载包）、`toolchain/`、`qt/`、`zlib/`、`zlib-install/`。上一轮干净重建的旧产物副本在 `build/cross-linux-arm-prev2/`（本任务临时目录，可删除）。
- 未提交任何大文件、Qt/工具链包、二进制或游戏/运行时数据。
- 重跑：`./scripts/cross-build-linux-arm64.sh`；Linux AMD64 回归：`JOBS=6 ./scripts/check.sh`。
