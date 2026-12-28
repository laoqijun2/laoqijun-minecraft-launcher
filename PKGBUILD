# Maintainer: laoqijun2 <laoqijun2@users.noreply.github.com>
# 本机包：直接从当前工作树构建，会编入未跟踪的 src/auth_local.h 中的 Client ID。
# 生成的 *.pkg.tar.zst 已被 .gitignore 排除，请勿公开发布。
pkgname=laoqijun-minecraft-launcher
pkgver=0.1.0
pkgrel=10
pkgdesc="laoqijun-minecraft-launcher - Qt 6 Minecraft Java Edition launcher with KDE integration and isolated game instances"
arch=('x86_64')
url="https://github.com/laoqijun2/laoqijun-minecraft-launcher"
license=('GPL-3.0-or-later')
depends=('qt6-base' 'qt6-declarative' 'qt6-svg' 'kirigami' 'qqc2-desktop-style'
         'zlib' 'libarchive' 'openssl' 'qtkeychain-qt6' 'hicolor-icon-theme')
makedepends=('qt6-tools' 'make' 'pkgconf')
install=laoqijun-minecraft-launcher.install
source=()
sha256sums=()

options=(strip !debug lto)

# makepkg 默认会把仓库的 src/ 当临时目录，清理时会删源码。保留用户指定的独立构建目录。
if [[ $BUILDDIR -ef $startdir ]]; then
    BUILDDIR="$startdir/build-pacman"
fi

PKGEXT='.pkg.tar.zst'
COMPRESSZST=(zstd -c --ultra -22 --single-thread -)

build() {
    if [[ ! -f "$startdir/src/auth_local.h" ]]; then
        warning "本机未找到 src/auth_local.h；构建后的登录需通过 LAUNCHER_MS_CLIENT_ID 配置"
    fi

    # 在 makepkg 的 srcdir 中做影子构建，无需复制工作树或旧产物。
    qmake6 "$startdir/launcher.pro" CONFIG+=release PREFIX=/usr \
        'QMAKE_CXXFLAGS_RELEASE+=-Oz -ffunction-sections -fdata-sections' \
        'QMAKE_LFLAGS_RELEASE+=-Oz -Wl,--gc-sections'
    make
}

package() {
    make INSTALL_ROOT="$pkgdir" install
    install -Dm644 "$startdir/LICENSE" "$pkgdir/usr/share/licenses/$pkgname/LICENSE"
}
