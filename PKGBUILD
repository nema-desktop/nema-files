# Maintainer: Helwan Linux
pkgname=nema-files
pkgver=0.2.0
pkgrel=1
pkgdesc="Nema Files: the file manager of Nema Desktop"
arch=('x86_64')
url="https://github.com/nema-desktop/nema-files"
license=('GPL3')
depends=('gtk3' 'gvfs' 'shared-mime-info')
makedepends=('gcc' 'make' 'pkgconf' 'gettext')
optdepends=('gvfs-mtp: phones' 'gvfs-smb: Windows shares')

source=("$pkgname-$pkgver.tar.gz::https://github.com/nema-desktop/$pkgname/archive/refs/tags/$pkgver.tar.gz")
sha256sums=('SKIP')

build() {
    cd "$pkgname-$pkgver"
    make
}

package() {
    cd "$pkgname-$pkgver"
    make DESTDIR="$pkgdir" PREFIX=/usr install
}
