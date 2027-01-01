#!/bin/sh
# Cross-build the Linux launcher (GUI + CLI) for aarch64 from an x86_64 host.
#
# This is a *compile-only* validation path for Linux ARM64: the produced ELF is
# not executed here. See docs/evidence/cross-compile-linux-arm64.md.
#
# The script fetches everything it needs into the ignored build directory
# (default: build/cross-linux-arm) with pinned SHA256 checksums, extracts the
# Arch aarch64 cross toolchain, the official Qt 6.12.1 linux_gcc_arm64 packages
# and builds a static aarch64 zlib, then compiles src/ with the host Qt moc/rcc
# and the aarch64 g++ against the ARM64 Qt headers/libraries.
#
# Usage:
#   scripts/cross-build-linux-arm64.sh
#   JOBS=1 scripts/cross-build-linux-arm64.sh
#   HOST_MOC=/usr/lib/qt6/moc HOST_RCC=/usr/lib/qt6/rcc scripts/cross-build-linux-arm64.sh
#
# Output (ignored build directory):
#   build/cross-linux-arm/local-launcher   aarch64 GUI launcher
#   build/cross-linux-arm/launcher-cli      aarch64 CLI launcher
#   build/cross-linux-arm/obj/              objects and compile logs
#
# Requirements on the host: curl, bsdtar, 7z, tar, gcc/make (for zlib),
# x86_64 host Qt 6.12.1 tools (moc/rcc; default /usr/lib/qt6/moc and
# /usr/lib/qt6/rcc). No qmake/cmake/ninja is needed.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BUILD=${CROSS_ARM64_BUILD:-$ROOT/build/cross-linux-arm}
DOWNLOADS=$BUILD/downloads
TOOLCHAIN=$BUILD/toolchain
QT=$BUILD/qt
ZLIB_SRC=$BUILD/zlib
ZLIB_PREFIX=$BUILD/zlib-install
OBJ=$BUILD/obj
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 2)}

QT_VERSION=6.12.1
QT_SERIES=qt6_6121
QT_STAMP=6.12.1-0-202611180427
QT_SUBDIR=qt.qt6.6121.linux_gcc_arm64
QT_FILE_BASE="Linux-Ubuntu_24_04-GCC-Linux-Ubuntu_24_04-AARCH64"
QT_QTBASE_REMOTE="${QT_STAMP}qtbase-$QT_FILE_BASE.7z"
QT_QTSVG_REMOTE="${QT_STAMP}qtsvg-$QT_FILE_BASE.7z"
QT_ICU_REMOTE="${QT_STAMP}icu-linux-Debian11.6-arm64.7z"
QT_MIRRORS="
https://mirrors.sau.edu.cn/qt/online/qtsdkrepository/linux_arm64/desktop/$QT_SERIES/$QT_SERIES/$QT_SUBDIR
https://ftp.fau.de/qtproject/online/qtsdkrepository/linux_arm64/desktop/$QT_SERIES/$QT_SERIES/$QT_SUBDIR
https://download.qt.io/online/qtsdkrepository/linux_arm64/desktop/$QT_SERIES/$QT_SERIES/$QT_SUBDIR
"
ARCH_MIRRORS="
https://mirror.rackspace.com/archlinux/extra/os/x86_64
https://archlinux.koyanet.lv/archlinux/extra/os/x86_64
"

# Pinned artifacts. Keep these hashes in sync with docs/evidence/cross-compile-linux-arm64.md.
GCC_PKG=aarch64-linux-gnu-gcc-16.2.0-1-x86_64.pkg.tar.zst
GCC_SHA=42b36d84981317c102d649ec80b6e6a45aef6da5291c90ac1c01ef331665c602
BINUTILS_PKG=aarch64-linux-gnu-binutils-2.47-1-x86_64.pkg.tar.zst
BINUTILS_SHA=db7e7e0829ff5c97b2d5e746dc1218d4ac8e11229b9eeae7b667b48be1260170
GLIBC_PKG=aarch64-linux-gnu-glibc-2.44-1-any.pkg.tar.zst
GLIBC_SHA=e897101616a45e8a4c72e3f0349eb14bd8f1422a86af504d6f0eb846c32c3d65
HEADERS_PKG=aarch64-linux-gnu-linux-api-headers-7.0-1-any.pkg.tar.zst
HEADERS_SHA=721307e67978f51c2b25a7401731bf8129e50c2f19e2bf7ab34e71c1e5fcdfde

QTBASE_7Z=qtbase.7z
QTBASE_SHA=3d8b0545a35d1fc7f247efabbdc596163b8b78c2414a618eba00e3d92d49434b
QTSVG_7Z=qtsvg.7z
QTSVG_SHA=1f833f8f27dcea5257fb172839c78890bdb34c84d1a002bb26c738bddab27a39
ICU_7Z=icu.7z
ICU_SHA=8a40af7bcdb6965c1de0a37b3d5ed6dad95760307ace80b192edb996e46d8799

ZLIB_TAR=zlib-1.3.1.tar.gz
ZLIB_SHA=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
ZLIB_URL=https://github.com/madler/zlib/releases/download/v1.3.1/$ZLIB_TAR

log() { printf '==> %s\n' "$*"; }
die() { printf 'error: %s\n' "$*" >&2; exit 1; }

sha256_of() { sha256sum "$1" | awk '{print $1}'; }

# fetch FILE SHA URL...: download only when missing or mismatched; each argument is a
# full URL, tried in order until one downloads and matches the pinned SHA256.
fetch() {
    file=$1; sha=$2; shift 2
    dest=$DOWNLOADS/$file
    if [ -f "$dest" ] && [ "$(sha256_of "$dest")" = "$sha" ]; then
        return 0
    fi
    mkdir -p "$DOWNLOADS"
    for url in "$@"; do
        log "download $file from $url"
        if curl -fsSL --retry 3 --connect-timeout 20 -o "$dest.part" "$url"; then
            if [ "$(sha256_of "$dest.part")" = "$sha" ]; then
                mv "$dest.part" "$dest"
                return 0
            fi
            printf 'warning: SHA256 mismatch for %s from %s\n' "$file" "$url" >&2
        fi
        rm -f "$dest.part"
    done
    die "cannot download $file (SHA256 $sha)"
}

# list_base_urls MIRRORS NAME: prefix each newline-separated mirror with NAME.
list_base_urls() {
    for mirror in $1; do printf '%s/%s\n' "$mirror" "$2"; done
}

ensure_host_tools() {
    HOST_MOC=${HOST_MOC:-/usr/lib/qt6/moc}
    HOST_RCC=${HOST_RCC:-/usr/lib/qt6/rcc}
    [ -x "$HOST_MOC" ] || HOST_MOC=$(command -v moc6 2>/dev/null || command -v moc || true)
    [ -x "$HOST_RCC" ] || HOST_RCC=$(command -v rcc6 2>/dev/null || command -v rcc || true)
    [ -x "$HOST_MOC" ] || die "Qt 6 host moc not found (set HOST_MOC)"
    [ -x "$HOST_RCC" ] || die "Qt 6 host rcc not found (set HOST_RCC)"
    moc_version=$("$HOST_MOC" --version 2>&1 | sed -n 's/^moc //p')
    rcc_version=$("$HOST_RCC" --version 2>&1 | sed -n 's/^rcc //p')
    log "host tools: moc $moc_version, rcc $rcc_version"
    [ "$moc_version" = "$QT_VERSION" ] || die "host moc $moc_version does not match Qt headers $QT_VERSION (set HOST_MOC)"
    [ "$rcc_version" = "$QT_VERSION" ] || die "host rcc $rcc_version does not match Qt headers $QT_VERSION (set HOST_RCC)"
}

ensure_toolchain() {
    if [ -x "$CXX_BIN" ] && "$CXX_BIN" --version >/dev/null 2>&1; then
        return 0
    fi
    log "extract Arch aarch64 cross toolchain"
    fetch "$GCC_PKG" "$GCC_SHA" $(list_base_urls "$ARCH_MIRRORS" "$GCC_PKG")
    fetch "$BINUTILS_PKG" "$BINUTILS_SHA" $(list_base_urls "$ARCH_MIRRORS" "$BINUTILS_PKG")
    fetch "$GLIBC_PKG" "$GLIBC_SHA" $(list_base_urls "$ARCH_MIRRORS" "$GLIBC_PKG")
    fetch "$HEADERS_PKG" "$HEADERS_SHA" $(list_base_urls "$ARCH_MIRRORS" "$HEADERS_PKG")
    mkdir -p "$TOOLCHAIN"
    for pkg in "$GCC_PKG" "$BINUTILS_PKG" "$GLIBC_PKG" "$HEADERS_PKG"; do
        bsdtar -xf "$DOWNLOADS/$pkg" -C "$TOOLCHAIN"
    done
    [ -x "$CXX_BIN" ] || die "aarch64 g++ still missing after extraction"
}

ensure_qt() {
    if [ -f "$QT/lib/libQt6Widgets.so.6" ] && [ -f "$QT/lib/libQt6Svg.so.6" ] && [ -f "$QT/lib/libQt6Core.so.6" ] && [ -f "$QT/libicuuc.so.73" ]; then
        return 0
    fi
    log "extract official Qt $QT_VERSION linux_gcc_arm64 packages"
    fetch "$QTBASE_7Z" "$QTBASE_SHA" $(list_base_urls "$QT_MIRRORS" "$QT_QTBASE_REMOTE")
    fetch "$QTSVG_7Z" "$QTSVG_SHA" $(list_base_urls "$QT_MIRRORS" "$QT_QTSVG_REMOTE")
    fetch "$ICU_7Z" "$ICU_SHA" $(list_base_urls "$QT_MIRRORS" "$QT_ICU_REMOTE")
    mkdir -p "$QT"
    for pkg in "$QTBASE_7Z" "$QTSVG_7Z" "$ICU_7Z"; do
        # 7z exits non-zero on Qt's "Dangerous link via another link" symlink
        # warnings; verify the expected libraries instead of trusting the status.
        if ! 7z x -y -o"$QT" "$DOWNLOADS/$pkg" >/dev/null 2>&1; then
            log "7z reported warnings for $pkg (expected for Qt's symlink layout)"
        fi
    done
    [ -f "$QT/lib/libQt6Widgets.so.6" ] || die "Qt extraction failed: libQt6Widgets.so.6 missing"
    [ -f "$QT/lib/libQt6Svg.so.6" ] || die "Qt extraction failed: libQt6Svg.so.6 missing"
    [ -f "$QT/libicuuc.so.73" ] || die "ICU extraction failed: libicuuc.so.73 missing"
}

ensure_zlib() {
    if [ -f "$ZLIB_PREFIX/lib/libz.a" ] && [ -f "$ZLIB_PREFIX/include/zlib.h" ]; then
        return 0
    fi
    fetch "$ZLIB_TAR" "$ZLIB_SHA" "$ZLIB_URL"
    rm -rf "$ZLIB_SRC"
    mkdir -p "$ZLIB_SRC"
    tar -xzf "$DOWNLOADS/$ZLIB_TAR" -C "$ZLIB_SRC" --strip-components=1
    log "cross-build static zlib 1.3.1 for aarch64"
    (
        cd "$ZLIB_SRC"
        CC="$TOOLCHAIN/usr/bin/aarch64-linux-gnu-gcc -B$GCC_LIB_DIR/" \
        AR="$TOOLCHAIN/usr/bin/aarch64-linux-gnu-ar" \
        RANLIB="$TOOLCHAIN/usr/bin/aarch64-linux-gnu-ranlib" \
            ./configure --static --prefix="$ZLIB_PREFIX" >/dev/null
        make -j"$JOBS" libz.a >/dev/null
        make install >/dev/null
    )
    [ -f "$ZLIB_PREFIX/lib/libz.a" ] || die "aarch64 zlib build failed"
}

# list_pro PRO VAR: print whitespace-separated SOURCES/HEADERS/RESOURCES entries
# from a qmake .pro file, joining backslash continuations.
# 手工扫描器只读字面赋值，不展开 include()；.pro 通过 include() 引入的 src/i18n.pri
# 在此补读（展开 $$PWD），以免 i18n 源码/头与内置 zh_CN.lang 资源被静默漏掉。
# 其他 .pri（packs/components）仍不展开：目标 Qt 包未带 libarchive，不能顺手引入。
list_pro() {
    awk -v var="$2" -v pro_dir="$(dirname "$1")" '
        function strip_cont(s) { sub(/[ \t]*\\[ \t]*$/, "", s); return s }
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
        {
            line = $0
            if (collecting) {
                cont = (line ~ /\\[ \t]*$/)
                line = strip_cont(line)
                printf "%s ", line
                if (!cont) { collecting = 0; print "" }
                next
            }
            if (line ~ /^[ \t]*#/) next
            if (line ~ /^[ \t]*include\(/ && line ~ /i18n\.pri/) {
                inc = line
                sub(/^[ \t]*include\([ \t]*/, "", inc)
                sub(/[ \t]*\).*$/, "", inc)
                i18n_inc = inc
                next
            }
            if (line ~ ("^" var "[ \t]*[+*]?=")) {
                sub(("^" var "[ \t]*[+*]?=[ \t]*"), "", line)
                cont = (line ~ /\\[ \t]*$/)
                line = strip_cont(line)
                printf "%s ", line
                if (!cont) print ""; else collecting = 1
            }
        }
        END { if (i18n_inc != "") emit_i18n_pri(i18n_inc) }' "$1" | tr ' \t' '\n\n' | sed '/^$/d'
}

# Resolve a path relative to the .pro file's directory.
pro_path() {
    pro_dir=$(dirname "$1")
    realpath --relative-to="$ROOT" "$ROOT/$pro_dir/$2"
}

QT_INCLUDES="-I$QT/include"
for m in QtCore QtGui QtWidgets QtNetwork QtConcurrent QtSvg; do
    QT_INCLUDES="$QT_INCLUDES -I$QT/include/$m"
done
CXXFLAGS_COMMON="-std=c++17 -fPIC -O2 -DNDEBUG -DQT_NO_DEBUG"
CPPFLAGS_COMMON="-I$ROOT/src -I$ZLIB_PREFIX/include $QT_INCLUDES"
LDFLAGS_COMMON="-L$QT/lib -Wl,-rpath-link,$QT/lib -Wl,-rpath-link,$QT -Wl,--allow-shlib-undefined"

# qmake-like Qt module defines (the launcher only uses them for export macros).
QT_DEFINES_GUI="-DQT_WIDGETS_LIB -DQT_GUI_LIB -DQT_CORE_LIB -DQT_NETWORK_LIB -DQT_CONCURRENT_LIB -DQT_SVG_LIB"
QT_DEFINES_CLI="-DQT_CORE_LIB -DQT_NETWORK_LIB -DQT_CONCURRENT_LIB"

# run_commands COMMANDS_FILE LOGDIR: run one shell command per line in parallel,
# print the log of any failed command and abort.
run_commands() {
    cmds=$1; logdir=$2
    if ! xargs -P "$JOBS" -I CMD sh -c 'CMD' < "$cmds"; then
        printf 'error: build commands failed; failing command logs follow\n' >&2
        for f in "$logdir"/*.log; do
            if grep -q '^FAILED' "$f" 2>/dev/null; then
                printf -- '--- %s\n' "$f" >&2
                cat "$f" >&2
            fi
        done
        exit 1
    fi
}

# build_target NAME PRO OBJDIR: compile SOURCES/HEADERS/RESOURCES into OBJDIR then link
# $BUILD/NAME. QT_DEFINES selects the Qt modules; LINK_LIBS are the module libraries.
build_target() {
    name=$1; pro=$2; objdir=$3; qdefs=$4; link_libs=$5
    rm -rf "$objdir"
    mkdir -p "$objdir"
    cmds=$objdir/commands.txt
    : > "$cmds"

    log "moc + rcc for $name"
    for h in $(list_pro "$pro" HEADERS); do
        rel=$(pro_path "$pro" "$h")
        obj=$objdir/moc_$(printf '%s' "$rel" | sed 's|[^A-Za-z0-9_.-]|_|g').cpp
        # shellcheck disable=SC2086
        if ! "$HOST_MOC" $CPPFLAGS_COMMON "$ROOT/$rel" -o "$obj" >"$obj.log" 2>&1; then
            cat "$obj.log" >&2
            die "moc failed for $rel"
        fi
        cmdobj=$objdir/moc_$(printf '%s' "$rel" | sed 's|[^A-Za-z0-9_.-]|_|g').o
        printf '$CXX $CXXFLAGS_COMMON %s %s -c "%s" -o "%s" >"%s.log" 2>&1 || { echo FAILED >> "%s.log"; exit 1; }\n' \
            "$qdefs" "$CPPFLAGS_COMMON" "$obj" "$cmdobj" "$cmdobj" "$cmdobj" >> "$cmds"
    done
    for q in $(list_pro "$pro" RESOURCES); do
        rel=$(pro_path "$pro" "$q")
        rname=$(basename "$rel" .qrc)
        obj=$objdir/qrc_$rname.cpp
        if ! "$HOST_RCC" -name "$rname" "$ROOT/$rel" -o "$obj" >"$obj.log" 2>&1; then
            cat "$obj.log" >&2
            die "rcc failed for $rel"
        fi
        cmdobj=$objdir/qrc_$rname.o
        printf '$CXX $CXXFLAGS_COMMON %s %s -c "%s" -o "%s" >"%s.log" 2>&1 || { echo FAILED >> "%s.log"; exit 1; }\n' \
            "$qdefs" "$CPPFLAGS_COMMON" "$obj" "$cmdobj" "$cmdobj" "$cmdobj" >> "$cmds"
    done

    log "compile $name"
    for s in $(list_pro "$pro" SOURCES); do
        rel=$(pro_path "$pro" "$s")
        cmdobj=$objdir/$(printf '%s' "$rel" | sed 's|[^A-Za-z0-9_.-]|_|g').o
        printf '$CXX $CXXFLAGS_COMMON %s %s -c "%s" -o "%s" >"%s.log" 2>&1 || { echo FAILED >> "%s.log"; exit 1; }\n' \
            "$qdefs" "$CPPFLAGS_COMMON" "$ROOT/$rel" "$cmdobj" "$cmdobj" "$cmdobj" >> "$cmds"
    done
    run_commands "$cmds" "$objdir"

    log "link $name"
    # zlib is static so it must follow the objects that reference it. the Qt
    # module order mirrors qmake's link line.
    # shellcheck disable=SC2046,SC2086
    $CXX $LDFLAGS_COMMON -o "$BUILD/$name" "$objdir"/*.o -L"$ZLIB_PREFIX/lib" -lz $link_libs
    [ -f "$BUILD/$name" ] || die "link failed for $name"
}

ensure_host_tools
CXX_BIN=$TOOLCHAIN/usr/bin/aarch64-linux-gnu-g++
ensure_toolchain
# Arch's cross GCC is relocatable, but cc1plus is only found reliably when the
# toolchain's own lib/gcc directory is passed with -B.
GCC_LIB_DIR=$("$CXX_BIN" -print-file-name=libgcc.a)
GCC_LIB_DIR=$(dirname "$GCC_LIB_DIR")
[ -x "$GCC_LIB_DIR/cc1plus" ] || die "cross cc1plus not found in $GCC_LIB_DIR"
# Pass -B to every compile by folding it into CXX (safe for paths without spaces;
# the workspace path does contain CJK characters, which -B handles fine).
CXX="$CXX_BIN -B$GCC_LIB_DIR/"
ensure_qt
ensure_zlib

# run_commands evaluates compile commands in a child shell, so these must be exported.
export CXX CXXFLAGS_COMMON

log "toolchain: $($CXX --version | head -n 1)"
log "Qt: $QT_VERSION (aarch64) in $QT"
log "zlib: 1.3.1 static, aarch64"

build_target local-launcher launcher.pro "$OBJ/gui" "$QT_DEFINES_GUI" \
    "-lQt6Widgets -lQt6Gui -lQt6Core -lQt6Network -lQt6Concurrent -lQt6Svg"
build_target launcher-cli tools/cli.pro "$OBJ/cli" "$QT_DEFINES_CLI" \
    "-lQt6Core -lQt6Network -lQt6Concurrent"

log "outputs:"
for out in local-launcher launcher-cli; do
    file "$BUILD/$out"
    readelf -h "$BUILD/$out" | awk -F: '/Class:|Machine:|Type:/ { gsub(/^[ \t]+/, "", $2); printf "  %s: %s\n", $1, $2 }'
    sha256sum "$BUILD/$out"
    stat -c '  size: %s bytes' "$BUILD/$out"
    readelf -d "$BUILD/$out" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/  NEEDED: \1/p'
done

{
    echo "date: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "host: $(uname -srm)"
    echo "toolchain: $("$CXX_BIN" --version | head -n 1)"
    echo "binutils: $("$TOOLCHAIN/usr/bin/aarch64-linux-gnu-ld" --version | head -n 1)"
    echo "host Qt tools: moc $moc_version, rcc $rcc_version"
    echo "target Qt: $QT_VERSION linux_gcc_arm64"
    echo "target glibc: 2.44 (aarch64-linux-gnu-glibc)"
    for f in "$GCC_PKG" "$BINUTILS_PKG" "$GLIBC_PKG" "$HEADERS_PKG" "$QTBASE_7Z" "$QTSVG_7Z" "$ICU_7Z" "$ZLIB_TAR"; do
        echo "download: $f sha256=$(sha256_of "$DOWNLOADS/$f")"
    done
    for out in local-launcher launcher-cli; do
        echo "output: $out sha256=$(sha256_of "$BUILD/$out") size=$(stat -c %s "$BUILD/$out")"
    done
} > "$BUILD/build-manifest.txt"
log "manifest: $BUILD/build-manifest.txt"
log "done (compile-only: aarch64 ELF was not executed on this host)"
