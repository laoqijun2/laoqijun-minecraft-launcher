#!/bin/sh
# 在 Linux 上交叉编译 Windows x86_64 (AMD64) 版启动器，只做编译验证、不运行目标程序。
#
# 组成：llvm-mingw（LLVM/Clang + libc++ + UCRT）、Qt 6.12.1 官方 Windows llvm-mingw 包
# （宿主 Qt 6.12.1 的 moc/rcc 作为构建工具）、为目标交叉编译的 zlib 静态库。
# 源文件、moc 与资源统一使用目标 Qt 头文件编译，产出：
#   build/cross-win/local-launcher.exe   GUI 启动器（Windows 子系统）
#   build/cross-win/launcher-cli.exe     命令行工具（控制台子系统）
#   build/cross-win/dist/                运行所需 DLL/插件暂存（未在 Windows 上运行验证）
#
# 用法：
#   scripts/cross-build-windows.sh              # 用已有依赖构建（缺失时提示 --fetch）
#   scripts/cross-build-windows.sh --fetch      # 下载并校验依赖（Qt 包、llvm-mingw、zlib）后构建
#   scripts/cross-build-windows.sh --clean      # 先清理编译产物（保留已下载/解包的依赖）
# 选项：--jobs N、--build-dir DIR、--skip-cli、--no-dist
#
# 环境变量：
#   CROSS_BUILD_DIR    默认 <仓库>/build/cross-win（已忽略）
#   QT_WIN_DIR         默认 $CROSS_BUILD_DIR/qt（解包后的 Qt Windows 前缀）
#   ZLIB_WIN_DIR       默认 $CROSS_BUILD_DIR/zlib（include/zlib.h + lib/libz.a）
#   LLVM_MINGW_DIR     默认 $CROSS_BUILD_DIR/toolchains/llvm-mingw-*/bin
#   HOST_QT_BIN        默认 /usr/lib/qt6（宿主 moc/rcc 所在目录）
#   JOBS               默认 nproc
#   QT_MIRROR / QT_FALLBACK_MIRROR   Qt 包镜像前缀（默认清华 TUNA，回退 ftp.fau.de）
#   LLVM_MINGW_URL / LLVM_MINGW_FALLBACK_URL   工具链地址（默认 GitHub release / 代理）
#   ZLIB_URL / ZLIB_FALLBACK_URL     zlib 源码地址（默认 zlib.net，回退 GitHub release 代理）
#   CROSS_ALLOW_HOST_TOOLS_MISMATCH=1  允许宿主 moc/rcc 与目标 Qt 版本不一致（默认拒绝）
#
# 说明：这是可复现的手工 qmake 等价构建（不依赖宿主 qmake 生成 Windows Makefile），
# 固定了 Qt 包、llvm-mingw 与 zlib 的下载地址和 SHA-256；Qt 包另外对照官方 .sha1。
# 产物依赖 Qt6*.dll、libc++.dll、libunwind.dll 与 Qt 平台插件，见 dist/ 与证据文档。
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)

BUILD_DIR="${CROSS_BUILD_DIR:-$ROOT/build/cross-win}"
HOST_QT_BIN="${HOST_QT_BIN:-/usr/lib/qt6}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
FETCH=0
CLEAN=0
SKIP_CLI=0
MAKE_DIST=1
LLVM_MINGW_DIR="${LLVM_MINGW_DIR:-}"

# 固定版本与校验值（2026-12-22 实际下载并核对）。
QT_VERSION="6.12.1"
QT_STAMP="6.12.1-0-202611180427"
QT_MIRROR="${QT_MIRROR:-https://mirrors.tuna.tsinghua.edu.cn/qt/online/qtsdkrepository/windows_x86/desktop/qt6_6121/qt6_6121_llvm_mingw/qt.qt6.6121.win64_llvm_mingw}"
QT_FALLBACK_MIRROR="${QT_FALLBACK_MIRROR:-https://ftp.fau.de/qtproject/online/qtsdkrepository/windows_x86/desktop/qt6_6121/qt6_6121_llvm_mingw/qt.qt6.6121.win64_llvm_mingw}"
QT_PACKAGE_SUFFIX="Windows-Windows_11_24H2-Clang-Windows-Windows_11_24H2-X86_64.7z"
QT_PACKAGES="qtbase qtsvg"
QT_SHA256_qtbase="8739227d324c4df3d8c3dcbe9c12fd22123ff16979e0e375050c7c2a4402482a"
QT_SHA256_qtsvg="9b3981ef38956bdf462e6dd6e351315b9870f993dbb71aafbe97b355fedaf27c"

LLVM_MINGW_VERSION="20260602"
LLVM_MINGW_DIRNAME="llvm-mingw-20260602-ucrt-ubuntu-22.04-x86_64"
LLVM_MINGW_TARBALL="$LLVM_MINGW_DIRNAME.tar.xz"
LLVM_MINGW_URL="${LLVM_MINGW_URL:-https://github.com/mstorsjo/llvm-mingw/releases/download/20260602/$LLVM_MINGW_TARBALL}"
LLVM_MINGW_FALLBACK_URL="${LLVM_MINGW_FALLBACK_URL:-https://ghfast.top/https://github.com/mstorsjo/llvm-mingw/releases/download/20260602/$LLVM_MINGW_TARBALL}"
LLVM_MINGW_SHA256="9d191203f9768ead60662d3ae53cdf28e0a28b1e6d44b7f329b9202cb2add337"

ZLIB_VERSION="1.3.1"
ZLIB_URL="${ZLIB_URL:-https://zlib.net/fossils/zlib-1.3.1.tar.gz}"
ZLIB_FALLBACK_URL="${ZLIB_FALLBACK_URL:-https://ghfast.top/https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz}"
ZLIB_SHA256="9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23"

usage() {
    sed -n '2,31p' "$0" | sed 's/^# \{0,1\}//'
}

die() {
    echo "错误：$*" >&2
    exit 1
}

log() {
    echo "==> $*"
}

while [ $# -gt 0 ]; do
    case "$1" in
    --fetch) FETCH=1 ;;
    --clean) CLEAN=1 ;;
    --skip-cli) SKIP_CLI=1 ;;
    --no-dist) MAKE_DIST=0 ;;
    --jobs)
        [ $# -ge 2 ] || die "--jobs 需要参数"
        JOBS="$2"
        shift
        ;;
    --build-dir)
        [ $# -ge 2 ] || die "--build-dir 需要参数"
        BUILD_DIR="$2"
        shift
        ;;
    -h | --help)
        usage
        exit 0
        ;;
    *)
        echo "未知选项：$1" >&2
        usage >&2
        exit 2
        ;;
    esac
    shift
done

QT_WIN_DIR="${QT_WIN_DIR:-$BUILD_DIR/qt}"
ZLIB_WIN_DIR="${ZLIB_WIN_DIR:-$BUILD_DIR/zlib}"
DL_DIR="$BUILD_DIR/dl"
TOOLCHAIN_ROOT="$BUILD_DIR/toolchains"
GEN_DIR="$BUILD_DIR/gen"
OBJ_DIR="$BUILD_DIR/obj"
DIST_DIR="$BUILD_DIR/dist"

sha256_of() {
    sha256sum "$1" 2>/dev/null | awk '{print $1}'
}

# 下载并按固定 SHA-256 校验；先主地址、后回退地址。
# 用法：fetch_file <主地址> <回退地址|-> <目标路径> <sha256>
fetch_file() {
    url="$1"
    fallback="$2"
    dest="$3"
    want="$4"
    if [ -f "$dest" ] && [ "$(sha256_of "$dest")" = "$want" ]; then
        log "已缓存且校验通过：$(basename "$dest")"
        return 0
    fi
    rm -f "$dest.part"
    for candidate in "$url" "$fallback"; do
        [ "$candidate" = "-" ] && continue
        echo "    下载 $candidate"
        if curl -fL --retry 2 --connect-timeout 20 --speed-limit 100000 --speed-time 20 \
            -o "$dest.part" "$candidate"; then
            got=$(sha256_of "$dest.part")
            if [ "$got" = "$want" ]; then
                mv "$dest.part" "$dest"
                log "校验通过（SHA-256 $got）：$(basename "$dest")"
                return 0
            fi
            echo "    SHA-256 不匹配（得到 $got），丢弃并尝试下一个地址" >&2
            rm -f "$dest.part"
        else
            rm -f "$dest.part"
        fi
    done
    die "无法下载 $(basename "$dest")；请检查网络后重试，或手动放到 $dest 并确保 SHA-256 为 $want"
}

fetch_deps() {
    command -v curl >/dev/null 2>&1 || die "需要 curl"
    command -v tar >/dev/null 2>&1 || die "需要 tar"
    mkdir -p "$DL_DIR" "$TOOLCHAIN_ROOT" "$QT_WIN_DIR" "$BUILD_DIR/src"

    log "获取 llvm-mingw $LLVM_MINGW_VERSION"
    fetch_file "$LLVM_MINGW_URL" "$LLVM_MINGW_FALLBACK_URL" \
        "$DL_DIR/$LLVM_MINGW_TARBALL" "$LLVM_MINGW_SHA256"
    if [ ! -x "$TOOLCHAIN_ROOT/$LLVM_MINGW_DIRNAME/bin/x86_64-w64-mingw32-clang++" ]; then
        log "解包 llvm-mingw"
        tar -xJf "$DL_DIR/$LLVM_MINGW_TARBALL" -C "$TOOLCHAIN_ROOT"
    fi

    log "获取 Qt $QT_VERSION Windows llvm-mingw 包（qtbase、qtsvg）"
    command -v 7z >/dev/null 2>&1 || die "需要 7z 解压 Qt 的 .7z 包"
    for pkg in $QT_PACKAGES; do
        file="${QT_STAMP}${pkg}-${QT_PACKAGE_SUFFIX}"
        eval "want=\$QT_SHA256_${pkg}"
        fetch_file "$QT_MIRROR/$file" "$QT_FALLBACK_MIRROR/$file" "$DL_DIR/$pkg.7z" "$want"
        case "$pkg" in
        qtbase) marker="$QT_WIN_DIR/lib/libQt6Core.a" ;;
        qtsvg) marker="$QT_WIN_DIR/lib/libQt6Svg.a" ;;
        *) marker="" ;;
        esac
        if [ -n "$marker" ] && [ ! -f "$marker" ]; then
            log "解包 $pkg"
            7z x -y -o"$QT_WIN_DIR" "$DL_DIR/$pkg.7z" >/dev/null
        fi
    done

    log "获取 zlib $ZLIB_VERSION 源码"
    fetch_file "$ZLIB_URL" "$ZLIB_FALLBACK_URL" "$DL_DIR/zlib-$ZLIB_VERSION.tar.gz" "$ZLIB_SHA256"
    if [ ! -d "$BUILD_DIR/src/zlib-$ZLIB_VERSION" ]; then
        tar -xzf "$DL_DIR/zlib-$ZLIB_VERSION.tar.gz" -C "$BUILD_DIR/src"
    fi
}

find_toolchain() {
    if [ -z "$LLVM_MINGW_DIR" ]; then
        if [ -x "$TOOLCHAIN_ROOT/$LLVM_MINGW_DIRNAME/bin/x86_64-w64-mingw32-clang++" ]; then
            LLVM_MINGW_DIR="$TOOLCHAIN_ROOT/$LLVM_MINGW_DIRNAME/bin"
        else
            for dir in "$TOOLCHAIN_ROOT"/llvm-mingw-*/bin; do
                if [ -x "$dir/x86_64-w64-mingw32-clang++" ]; then
                    LLVM_MINGW_DIR="$dir"
                    break
                fi
            done
        fi
    fi
    [ -n "$LLVM_MINGW_DIR" ] && [ -x "$LLVM_MINGW_DIR/x86_64-w64-mingw32-clang++" ] ||
        die "找不到 llvm-mingw 工具链；先运行 $0 --fetch"
    CXX="$LLVM_MINGW_DIR/x86_64-w64-mingw32-clang++"
    AR="$LLVM_MINGW_DIR/x86_64-w64-mingw32-ar"
    OBJDUMP="$LLVM_MINGW_DIR/x86_64-w64-mingw32-objdump"
    SYSROOT="$LLVM_MINGW_DIR/../x86_64-w64-mingw32"
}

build_zlib() {
    if [ -f "$ZLIB_WIN_DIR/lib/libz.a" ] && [ -f "$ZLIB_WIN_DIR/include/zlib.h" ]; then
        log "复用已交叉编译的 zlib：$ZLIB_WIN_DIR/lib/libz.a"
        return 0
    fi
    zsrc="$BUILD_DIR/src/zlib-$ZLIB_VERSION"
    [ -d "$zsrc" ] || die "缺少 zlib 源码 $zsrc；先运行 $0 --fetch"
    log "交叉编译 zlib $ZLIB_VERSION（静态库）"
    mkdir -p "$ZLIB_WIN_DIR/lib" "$ZLIB_WIN_DIR/include" "$ZLIB_WIN_DIR/obj"
    for unit in adler32 compress crc32 deflate gzclose gzlib gzread gzwrite \
        infback inffast inflate inftrees trees uncompr zutil; do
        "$CXX" -x c -std=c11 -O2 -DUNICODE -D_UNICODE -I"$zsrc" \
            -c "$zsrc/$unit.c" -o "$ZLIB_WIN_DIR/obj/$unit.o"
    done
    "$AR" rcs "$ZLIB_WIN_DIR/lib/libz.a" "$ZLIB_WIN_DIR"/obj/*.o
    cp "$zsrc/zlib.h" "$zsrc/zconf.h" "$ZLIB_WIN_DIR/include/"
}

check_deps() {
    [ -d "$QT_WIN_DIR/include/QtWidgets" ] && [ -f "$QT_WIN_DIR/lib/libQt6Widgets.a" ] ||
        die "缺少 Qt Windows 包：$QT_WIN_DIR；先运行 $0 --fetch"
    [ -f "$QT_WIN_DIR/bin/Qt6Core.dll" ] || die "缺少 Qt Windows DLL：$QT_WIN_DIR/bin"
    [ -x "$HOST_QT_BIN/moc" ] || die "缺少宿主 moc：$HOST_QT_BIN/moc（可用 HOST_QT_BIN 指定）"
    [ -x "$HOST_QT_BIN/rcc" ] || die "缺少宿主 rcc：$HOST_QT_BIN/rcc（可用 HOST_QT_BIN 指定）"

    target_version=$(sed -n 's/^QT_VERSION = //p' "$QT_WIN_DIR/mkspecs/qconfig.pri" | tr -d '\r')
    host_moc_version=$("$HOST_QT_BIN/moc" --version | awk '{print $NF}')
    host_rcc_version=$("$HOST_QT_BIN/rcc" --version | awk '{print $NF}')
    log "目标 Qt $target_version；宿主 moc $host_moc_version / rcc $host_rcc_version"
    if [ "$host_moc_version" != "$target_version" ] || [ "$host_rcc_version" != "$target_version" ]; then
        [ "${CROSS_ALLOW_HOST_TOOLS_MISMATCH:-0}" = 1 ] ||
            die "宿主 moc/rcc 版本（$host_moc_version/$host_rcc_version）与目标 Qt（$target_version）不一致；moc 输出可能与目标 Qt 不兼容"
        echo "警告：宿主 moc/rcc 与目标 Qt 版本不一致（已按 CROSS_ALLOW_HOST_TOOLS_MISMATCH=1 继续）" >&2
    fi
}

# 读取 .pro 中某个变量（支持反斜杠续行与 +=）。
# 手工扫描器只读字面赋值，不展开 include()；.pro 通过 include() 引入的 src/i18n.pri
# 在此补读（展开 $$PWD），以免 i18n 源码/头与内置 zh_CN.lang 资源被静默漏掉。
# 其他 .pri（packs/components）仍不展开：Windows Qt 包未备 libarchive，不能顺手引入。
pro_var() {
    awk -v var="$2" -v pro_dir="$(dirname "$1")" '
        function emit(text,   n, i, parts) {
            n = split(text, parts, /[ \t]+/)
            for (i = 1; i <= n; i++) if (parts[i] != "") print parts[i]
        }
        function emit_i18n_pri(inc,   pri, line, pri_dir) {
            if (inc ~ /^\$\$PWD\//) inc = substr(inc, 7)
            pri = pro_dir "/" inc
            pri_dir = inc
            sub(/\/[^\/]*$/, "", pri_dir)
            if (pri_dir == "") pri_dir = "."
            while ((getline line < pri) > 0) {
                sub(/^[ \t]+/, "", line)
                if (line ~ ("^" var "[ \t]*[+*]?=")) {
                    sub(("^" var "[ \t]*[+*]?=[ \t]*"), "", line)
                    gsub(/\$\$PWD/, pri_dir, line)
                    emit(line)
                }
            }
            close(pri)
        }
        BEGIN { collecting = 0; i18n_inc = "" }
        collecting {
            line = $0
            sub(/^[ \t]+/, "", line)
            sub(/\\[ \t]*$/, "", line)
            text = text " " line
            if ($0 !~ /\\[ \t]*$/) { emit(text); collecting = 0 }
            next
        }
        /^[ \t]*#/ { next }
        /^[ \t]*include\(/ && /i18n\.pri/ {
            inc = $0
            sub(/^[ \t]*include\([ \t]*/, "", inc)
            sub(/[ \t]*\).*$/, "", inc)
            i18n_inc = inc
            next
        }
        $0 ~ ("^" var "[ \t]*[+]?=") {
            text = $0
            sub("^" var "[ \t]*[+]?=[ \t]*", "", text)
            if (text ~ /\\[ \t]*$/) { sub(/\\[ \t]*$/, "", text); collecting = 1; next }
            emit(text)
        }
        END { if (i18n_inc != "") emit_i18n_pri(i18n_inc) }
    ' "$1"
}

# 编译参数：对齐 Qt 6.12.1 win32-clang-g++ 的发布配置与 Qt6 CMake target 的公共定义。
compile_one() {
    src="$1"
    obj="$2"
    logfile="$3"
    "$CXX" -std=c++17 -O2 -fno-strict-aliasing -Wno-ignored-attributes \
        -DUNICODE -D_UNICODE -DWIN32 -DWIN64 -D_WIN64 -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
        -DNOMINMAX -DQT_NO_DEBUG -DQT_SHARED -DQT_NO_NARROWING_CONVERSIONS_IN_CONNECT \
        -DQT_NO_FOREACH -DQT_NO_JAVA_STYLE_ITERATORS -DQT_NO_QASCONST -DQT_NO_QEXCHANGE \
        -DQT_NO_QSNPRINTF -DQT_EXPLICIT_QFILE_CONSTRUCTION_FROM_PATH \
        -D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST \
        -DQT_WIDGETS_LIB -DQT_GUI_LIB -DQT_CONCURRENT_LIB -DQT_SVG_LIB -DQT_NETWORK_LIB -DQT_CORE_LIB \
        -I"$QT_WIN_DIR/include" -I"$QT_WIN_DIR/include/QtCore" -I"$QT_WIN_DIR/include/QtGui" \
        -I"$QT_WIN_DIR/include/QtWidgets" -I"$QT_WIN_DIR/include/QtNetwork" \
        -I"$QT_WIN_DIR/include/QtConcurrent" -I"$QT_WIN_DIR/include/QtSvg" \
        -I"$QT_WIN_DIR/mkspecs/win32-clang-g++" -I"$ZLIB_WIN_DIR/include" -I"$ROOT/src" \
        -c "$src" -o "$obj" >"$logfile" 2>&1
}

PIDS=""
BATCH_FAILED=0
wait_batch() {
    for pid in $PIDS; do
        if ! wait "$pid"; then BATCH_FAILED=1; fi
    done
    PIDS=""
}
spawn() {
    "$@" &
    PIDS="$PIDS $!"
    count=$(echo $PIDS | wc -w)
    if [ "$count" -ge "$JOBS" ]; then wait_batch; fi
}

# 生成 moc/rcc；输出使用源文件绝对路径（-p/-f），不依赖生成目录的层级。
# rcc 与 qmake 一样读取 .pro 的 RESOURCES（含 i18n.pri 带入的 assets/i18n.qrc），
# 不再硬编码只处理 assets/art.qrc。
# 用法：generate_code <pro 文件> <源码基准目录> <生成目录> <是否处理 rcc>
generate_code() {
    pro="$1"
    basedir="$2"
    gen="$3"
    with_rcc="$4"
    mkdir -p "$gen"
    for header in $(pro_var "$pro" HEADERS); do
        path="$basedir/$header"
        [ -f "$path" ] || die "头文件不存在：$path"
        grep -q 'Q_OBJECT' "$path" || continue
        base=$(basename "$path" .h)
        log "moc $(basename "$path")"
        "$HOST_QT_BIN/moc" -I"$ROOT/src" -p "$(dirname "$path")/" -f "$(basename "$path")" \
            "$path" -o "$gen/moc_$base.cpp"
    done
    if [ "$with_rcc" = 1 ]; then
        for res in $(pro_var "$pro" RESOURCES); do
            path="$basedir/$res"
            [ -f "$path" ] || die "资源文件不存在：$path"
            rname=$(basename "$path" .qrc)
            log "rcc $res"
            "$HOST_QT_BIN/rcc" -name "$rname" "$path" -o "$gen/qrc_$rname.cpp"
        done
    fi
}

# 用法：compile_target <名称> <pro 文件> <源码基准目录> <是否处理 rcc> <gui|cli>
compile_target() {
    name="$1"
    pro="$2"
    basedir="$3"
    with_rcc="$4"
    kind="$5"
    gen="$GEN_DIR/$name"
    objs="$OBJ_DIR/$name"
    logs="$BUILD_DIR/logs/$name"
    mkdir -p "$objs" "$logs"
    generate_code "$pro" "$basedir" "$gen" "$with_rcc"

    BATCH_FAILED=0
    PIDS=""
    log "编译 $name（源码 + moc/rcc）"
    for src in $(pro_var "$pro" SOURCES); do
        path="$basedir/$src"
        [ -f "$path" ] || die "源文件不存在：$path"
        base=$(basename "$path" .cpp)
        spawn compile_one "$path" "$objs/$base.o" "$logs/$base.log"
    done
    for gen_src in "$gen"/*.cpp; do
        [ -f "$gen_src" ] || continue
        base=$(basename "$gen_src" .cpp)
        spawn compile_one "$gen_src" "$objs/$base.o" "$logs/$base.log"
    done
    wait_batch
    if [ "$BATCH_FAILED" != 0 ]; then
        echo "编译失败；错误摘要：" >&2
        for f in "$logs"/*.log; do
            if grep -q 'error:' "$f" 2>/dev/null; then
                echo "--- $f" >&2
                grep -m5 'error:' "$f" >&2 || true
            fi
        done
        die "$name 编译失败；完整日志见 $logs/"
    fi

    if [ "$kind" = gui ]; then
        out="$BUILD_DIR/local-launcher.exe"
        log "链接 gui → $(basename "$out")"
        "$CXX" -o "$out" "$objs"/*.o -Wl,-subsystem,windows -Wl,--no-insert-timestamp \
            -lmingw32 -lQt6EntryPoint \
            -L"$QT_WIN_DIR/lib" -lQt6Widgets -lQt6Gui -lQt6Svg -lQt6Concurrent -lQt6Network -lQt6Core \
            -L"$ZLIB_WIN_DIR/lib" -lz \
            -lmpr -luserenv -lws2_32 -lshell32 -lole32 -luuid -lgdi32 -lcomdlg32 -loleaut32 \
            -limm32 -lwinmm -luser32 -ladvapi32 -ld3d11 -ldxgi -ldxguid -ld3d12 \
            >"$logs/link.log" 2>&1 || {
            cat "$logs/link.log" >&2
            die "gui 链接失败；完整日志见 $logs/link.log"
        }
    else
        out="$BUILD_DIR/launcher-cli.exe"
        log "链接 cli → $(basename "$out")"
        "$CXX" -o "$out" "$objs"/*.o -Wl,-subsystem,console -Wl,--no-insert-timestamp \
            -L"$QT_WIN_DIR/lib" -lQt6Concurrent -lQt6Network -lQt6Core \
            -L"$ZLIB_WIN_DIR/lib" -lz \
            -lmpr -luserenv -lws2_32 -lshell32 -lole32 -luuid -lgdi32 -lcomdlg32 -loleaut32 \
            -limm32 -lwinmm -luser32 -ladvapi32 \
            >"$logs/link.log" 2>&1 || {
            cat "$logs/link.log" >&2
            die "cli 链接失败；完整日志见 $logs/link.log"
        }
    fi
}

# 把运行所需 DLL 与最小插件集复制到 dist/，仅供后续在 Windows 上做运行验证时使用。
stage_dist() {
    [ "$MAKE_DIST" = 1 ] || return 0
    [ -f "$BUILD_DIR/local-launcher.exe" ] || return 0
    log "整理运行依赖暂存目录：$DIST_DIR（未在 Windows 上运行验证）"
    rm -rf "$DIST_DIR"
    mkdir -p "$DIST_DIR/platforms" "$DIST_DIR/styles" "$DIST_DIR/tls" \
        "$DIST_DIR/networkinformation" "$DIST_DIR/imageformats" "$DIST_DIR/iconengines"
    cp "$BUILD_DIR/local-launcher.exe" "$DIST_DIR/"
    [ -f "$BUILD_DIR/launcher-cli.exe" ] && cp "$BUILD_DIR/launcher-cli.exe" "$DIST_DIR/"
    for dll in Qt6Core Qt6Gui Qt6Widgets Qt6Network Qt6Concurrent Qt6Svg; do
        [ -f "$QT_WIN_DIR/bin/$dll.dll" ] && cp "$QT_WIN_DIR/bin/$dll.dll" "$DIST_DIR/"
    done
    # Qt 的 Windows llvm-mingw 构建动态依赖工具链的 libc++/libunwind。
    for dll in libc++.dll libunwind.dll; do
        for candidate in "$SYSROOT/bin/$dll" "$LLVM_MINGW_DIR/$dll"; do
            if [ -f "$candidate" ]; then
                cp "$candidate" "$DIST_DIR/"
                break
            fi
        done
    done
    for plugin in platforms/qwindows.dll styles/qmodernwindowsstyle.dll tls/qschannelbackend.dll \
        networkinformation/qnetworklistmanager.dll imageformats/qsvg.dll imageformats/qico.dll \
        imageformats/qjpeg.dll iconengines/qsvgicon.dll; do
        [ -f "$QT_WIN_DIR/plugins/$plugin" ] && cp "$QT_WIN_DIR/plugins/$plugin" "$DIST_DIR/$(dirname "$plugin")/"
    done
}

summarize() {
    log "产物摘要"
    for exe in "$BUILD_DIR/local-launcher.exe" "$BUILD_DIR/launcher-cli.exe"; do
        [ -f "$exe" ] || continue
        ls -l "$exe"
        sha256sum "$exe"
        file "$exe"
        if [ -x "$OBJDUMP" ]; then
            "$OBJDUMP" -f "$exe" | sed -n '1,8p'
            echo "    DLL imports:"
            "$OBJDUMP" -p "$exe" | sed -n 's/.*DLL Name: */      /p'
        fi
    done
}

# ---- 主流程 ----
if [ "$CLEAN" = 1 ]; then
    log "清理编译产物（保留已下载/解包的依赖）"
    rm -rf "$BUILD_DIR/obj" "$BUILD_DIR/gen" "$BUILD_DIR/logs" "$BUILD_DIR/dist" \
        "$BUILD_DIR/local-launcher.exe" "$BUILD_DIR/launcher-cli.exe" \
        "$ZLIB_WIN_DIR/lib" "$ZLIB_WIN_DIR/obj" "$ZLIB_WIN_DIR/include"
fi

[ "$FETCH" = 1 ] && fetch_deps
find_toolchain
check_deps
mkdir -p "$OBJ_DIR" "$GEN_DIR" "$BUILD_DIR/logs"

log "工具链：$("$CXX" --version | head -1)（target $("$CXX" -dumpmachine)）"
log "Qt 包：$QT_WIN_DIR（$QT_VERSION）"
build_zlib

compile_target gui "$ROOT/launcher.pro" "$ROOT" 1 gui
if [ "$SKIP_CLI" = 0 ]; then
    compile_target cli "$ROOT/tools/cli.pro" "$ROOT/tools" 1 cli
fi
stage_dist
summarize
if [ -f "$BUILD_DIR/launcher-cli.exe" ]; then
    log "完成：$BUILD_DIR/local-launcher.exe、$BUILD_DIR/launcher-cli.exe"
else
    log "完成：$BUILD_DIR/local-launcher.exe"
fi
