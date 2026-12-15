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
optdepends=(
    'gvfs-mtp: Mobile device support'
    'gvfs-smb: Windows network shares'
)

build() {
    cd "$startdir"
    make
}

package() {
    cd "$startdir"
    make DESTDIR="$pkgdir" PREFIX=/usr install
}
