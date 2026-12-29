#!/bin/sh
# Build the launcher and run every automated suite from a clean build directory.
# Usage: scripts/check.sh [--quick]   (--quick skips rebuilding the application)
set -eu
cd "$(dirname "$0")/.."

build_app=1
[ "${1:-}" = "--quick" ] && build_app=0
# 并行度可显式指定（例如 JOBS=1 逐文件构建），默认使用全部可用核心。
jobs="${JOBS:-$(nproc)}"

if [ "$build_app" = 1 ]; then
    mkdir -p build/app build/cli
    qmake6 -o build/app/Makefile launcher.pro CONFIG+=release >/dev/null
    make -s -C build/app -j"$jobs"
    # 命令行工具与界面共用同一套安装/Java/启动模块，这里只确认它能编译。
    qmake6 -o build/cli/Makefile tools/cli.pro >/dev/null
    make -s -C build/cli -j"$jobs"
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
