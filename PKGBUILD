# Maintainer: laoqijun2 <laoqijun2@users.noreply.github.com>
# 本地构建用 PKGBUILD：从当前工作树复制源码（含本机未跟踪的 src/auth_local.h），
# 便于在本机打包时编入项目自有 Client ID；PKGBUILD 本身不含该 ID，生成的
# *.pkg.tar.zst 也已被 .gitignore 排除，请勿公开发布本机包。
pkgname=laoqijun-minecraft-launcher
pkgver=0.1.0
pkgrel=8
pkgdesc="laoqijun-minecraft-launcher - Qt 6 Minecraft Java Edition launcher with KDE integration and isolated game instances"
arch=('x86_64')
url="https://github.com/laoqijun2/laoqijun-minecraft-launcher"
license=('GPL-3.0-or-later')
depends=('qt6-base' 'qt6-declarative' 'qt6-svg' 'kirigami' 'qqc2-desktop-style'
         'zlib' 'openssl' 'qtkeychain-qt6' 'hicolor-icon-theme')
makedepends=('qt6-tools' 'make' 'pkgconf')
install=laoqijun-minecraft-launcher.install
source=()
sha256sums=()

prepare() {
    cd "$srcdir"
    rm -rf "$pkgname"
    mkdir -p "$pkgname"
    tar -C "$startdir" \
        --exclude=./.git \
        --exclude=./build \
        --exclude=./.worktrees \
        --exclude=./PKGBUILD \
        --exclude=./'*.pkg.tar.zst' \
        --exclude=./'*.pkg.tar.xz' \
        -cf - . | tar -C "$pkgname" -xf -
    if [[ ! -f "$pkgname/src/auth_local.h" ]]; then
        warning "本机未找到 src/auth_local.h；构建后的登录需通过 LAUNCHER_MS_CLIENT_ID 配置"
    fi
}

build() {
    cd "$srcdir/$pkgname"
    qmake6 launcher.pro CONFIG+=release PREFIX=/usr
    make -j"$(nproc)"
}

package() {
    cd "$srcdir/$pkgname"
    make INSTALL_ROOT="$pkgdir" install
    install -Dm644 LICENSE "$pkgdir/usr/share/licenses/$pkgname/LICENSE"
}
