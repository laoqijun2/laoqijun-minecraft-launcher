#!/bin/sh
# Build the launcher and run every automated suite from a clean build directory.
# Usage: scripts/check.sh [--quick]   (--quick skips rebuilding the application)
set -eu
cd "$(dirname "$0")/.."

build_app=1
[ "${1:-}" = "--quick" ] && build_app=0
# 并行度可显式指定（例如 JOBS=1 逐文件构建），默认使用全部可用核心。
jobs="${JOBS:-$(nproc)}"

# 只读静态门禁（不编译、不写文件）：语言包键集/占位符一致性，QML/JS 与 C++ 的翻译键和
# 旧翻译入口，以及中文硬编码。先于构建与全部测试执行，任何一处不通过即退出。
if ! command -v python3 >/dev/null 2>&1; then
    echo "需要 python3 才能运行 scripts/check-i18n.py" >&2
    exit 1
fi
python3 scripts/check-i18n.py

if [ "$build_app" = 1 ]; then
    mkdir -p build/app build/cli
    qmake6 -o build/app/Makefile launcher.pro CONFIG+=release >/dev/null
    make -s -C build/app -j"$jobs"
    # 命令行工具与界面共用同一套安装/Java/启动模块，这里只确认它能编译。
    qmake6 -o build/cli/Makefile tools/cli.pro >/dev/null
    make -s -C build/cli -j"$jobs"
fi

# 语言包接入冒烟（界面语言轮）：CLI 帮助随 LC_ALL 与 --lang 切换；CLI 与 GUI 共用同一
# AppDataLocation 的 language.txt 与 lang/ 外置语言目录；桌面入口按语言包生成。
if [ "$build_app" = 1 ]; then
    cli_home=$(mktemp -d)
    cli_data="$cli_home/share/Local Launcher"
    cli_zh=$(LC_ALL=zh_CN.UTF-8 HOME="$cli_home" XDG_DATA_HOME="$cli_home/share" ./build/cli/launcher-cli --help | sed -n '2p')
    case "$cli_zh" in *"安装原版游戏"*) ;; *) echo "CLI 未按 zh_CN 语言包输出：$cli_zh" >&2; exit 1;; esac
    cli_en=$(LC_ALL=en_US.UTF-8 HOME="$cli_home" XDG_DATA_HOME="$cli_home/share" ./build/cli/launcher-cli --help | sed -n '2p')
    case "$cli_en" in *"Command line tool"*) ;; *) echo "CLI 未按 en_US 语言包输出：$cli_en" >&2; exit 1;; esac
    cli_lang=$(LC_ALL=zh_CN.UTF-8 HOME="$cli_home" XDG_DATA_HOME="$cli_home/share" ./build/cli/launcher-cli --lang en_US --help | sed -n '2p')
    case "$cli_lang" in *"Command line tool"*) ;; *) echo "CLI --lang en_US 未生效：$cli_lang" >&2; exit 1;; esac
    if [ ! -f "$cli_data/language.txt" ] || [ "$(cat "$cli_data/language.txt")" != "en_US" ]; then
        echo "CLI --lang 未写入共享的 GUI language.txt：$cli_data/language.txt" >&2; exit 1
    fi
    cli_saved=$(LC_ALL=zh_CN.UTF-8 HOME="$cli_home" XDG_DATA_HOME="$cli_home/share" ./build/cli/launcher-cli --help | sed -n '2p')
    case "$cli_saved" in *"Command line tool"*) ;; *) echo "CLI 未读回共享 language.txt：$cli_saved" >&2; exit 1;; esac
    mkdir -p "$cli_data/lang"
    printf 'cli.help.description=CLI 外置语言冒烟\n' > "$cli_data/lang/ja_JP.lang"
    cli_ext=$(LC_ALL=zh_CN.UTF-8 HOME="$cli_home" XDG_DATA_HOME="$cli_home/share" ./build/cli/launcher-cli --lang ja_JP --help | sed -n '2p')
    case "$cli_ext" in *"CLI 外置语言冒烟"*) ;; *) echo "CLI 未读取共享外置语言目录：$cli_ext" >&2; exit 1;; esac
    rm -rf "$cli_home"
    desktop_file=build/app/desktop/org.laoqijun2.local-launcher.desktop
    grep -Fqx 'Comment[zh_CN]=启动并管理 Minecraft Java 版游戏实例' "$desktop_file"
    grep -Fqx 'Comment[en_US]=Launch and manage Minecraft: Java Edition game instances' "$desktop_file"
    if command -v desktop-file-validate >/dev/null 2>&1; then desktop-file-validate "$desktop_file"; fi
fi

run_suite() {
    name=$1; pro=$2; target=$3; shift 3
    mkdir -p "build/$name"
    qmake6 -o "build/$name/Makefile" "$pro" >/dev/null
    make -s -C "build/$name" -j"$jobs"
    env "$@" "build/$name/$target" -silent
}

run_suite tests tests/readiness.pro tst_readiness
run_suite gameruntime tests/gameruntime.pro tst_gameruntime
run_suite catalog tests/catalog.pro tst_catalog
run_suite launch tests/launch.pro tst_launch
run_suite download tests/download.pro tst_download
run_suite downloadsupport tests/downloadsupport.pro tst_downloadsupport
run_suite metaprefetch tests/metaprefetch.pro tst_metaprefetch
run_suite chunked tests/chunked.pro tst_chunked
run_suite downloadengine tests/downloadengine.pro tst_downloadengine
run_suite credentials tests/credentials.pro tst_credentials
run_suite java tests/java.pro tst_java
run_suite install tests/install.pro tst_install
run_suite zip tests/zip.pro tst_zip
run_suite accounts tests/accounts.pro tst_accounts
run_suite auth tests/auth.pro tst_auth
run_suite authloopback tests/authloopback.pro tst_authloopback
run_suite diagnostics tests/diagnostics.pro tst_diagnostics
run_suite window tests/window.pro tst_window
run_suite instances tests/instances.pro tst_instances
run_suite gamedirectory tests/gamedirectory.pro tst_gamedirectory
run_suite folderpicker tests/folderpicker.pro tst_folderpicker QT_QPA_PLATFORM=offscreen
run_suite import tests/import.pro tst_import QT_QPA_PLATFORM=offscreen
run_suite importzip tests/importzip.pro tst_importzip QT_QPA_PLATFORM=offscreen
run_suite layers tests/layers.pro tst_layers
run_suite quilt tests/quilt.pro tst_quilt
run_suite legacyfabric tests/legacyfabric.pro tst_legacyfabric
run_suite fabric tests/fabric.pro tst_fabric
run_suite liteloader tests/liteloader.pro tst_liteloader
run_suite forge tests/forge.pro tst_forge
run_suite neoforge tests/neoforge.pro tst_neoforge
run_suite optifine tests/optifine.pro tst_optifine
run_suite compat tests/compat.pro tst_compat
run_suite moddeps tests/moddeps.pro tst_moddeps
run_suite optifinecombo tests/optifinecombo.pro tst_optifinecombo
run_suite versionmodel tests/versionmodel.pro tst_versionmodel
run_suite downloadcontroller tests/downloadcontroller.pro tst_downloadcontroller
run_suite quit tests/quit.pro tst_quit QT_QPA_PLATFORM=offscreen
run_suite accountscontroller tests/accountscontroller.pro tst_accountscontroller QT_QPA_PLATFORM=offscreen
run_suite settingscontroller tests/settingscontroller.pro tst_settingscontroller QT_QPA_PLATFORM=offscreen
run_suite modscontroller tests/modscontroller.pro tst_modscontroller QT_QPA_PLATFORM=offscreen
run_suite qmlpages tests/qmlpages.pro tst_qmlpages QT_QPA_PLATFORM=offscreen
run_suite qmlshell tests/qmlshell.pro tst_qmlshell QT_QPA_PLATFORM=offscreen
run_suite instancescontroller tests/instancescontroller.pro tst_instancescontroller QT_QPA_PLATFORM=offscreen
run_suite importcontroller tests/importcontroller.pro tst_importcontroller QT_QPA_PLATFORM=offscreen
run_suite instancesqml tests/instancesqml.pro tst_instancesqml QT_QPA_PLATFORM=offscreen
run_suite mirror_auth tests/mirror_auth.pro tst_mirror_auth QT_QPA_PLATFORM=offscreen
run_suite isolation tests/isolation.pro tst_isolation QT_QPA_PLATFORM=offscreen
run_suite packformat tests/packformat.pro tst_packformat
run_suite packworkflow tests/packworkflow.pro tst_packworkflow
run_suite packarchive tests/packarchive.pro tst_packarchive
run_suite packnetwork tests/packnetwork.pro tst_packnetwork
run_suite packui tests/packui.pro tst_packui QT_QPA_PLATFORM=offscreen
run_suite instancefiles tests/instancefiles.pro tst_instancefiles QT_QPA_PLATFORM=offscreen
run_suite instancewindows tests/instancewindows.pro tst_instancewindows QT_QPA_PLATFORM=offscreen
run_suite packrecovery tests/packrecovery.pro tst_packrecovery QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software
# 实例组件（本轮新增）：JAR 合成、LWJGL 选择、组件管理/安装会话、版本分区交互、导出树。
run_suite componentjars tests/componentjars.pro tst_componentjars
run_suite lwjglcomponents tests/lwjglcomponents.pro tst_lwjglcomponents
run_suite componentmanager tests/componentmanager.pro tst_componentmanager QT_QPA_PLATFORM=offscreen
run_suite versionpane tests/versionpane.pro tst_versionpane QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software
run_suite exporttree tests/exporttree.pro tst_exporttree
# 语言包（本轮新增）：内置简中底包、外置 .lang 发现/保存/回退与 QML qsTrId 实际渲染。
run_suite i18n tests/i18n.pro tst_i18n QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software
