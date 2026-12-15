# Maintainer: Helwan Linux
pkgname=nema-files
pkgver=0.2.0
pkgrel=1
pkgdesc="Nema Files: the file manager of Nema Desktop"
arch=('x86_64')
url="https://github.com/helwan-linux"
license=('GPL3')
depends=('gtk3' 'gvfs' 'shared-mime-info')
makedepends=('gcc' 'make' 'pkgconf' 'gettext')
optdepends=('gvfs-mtp: phones' 'gvfs-smb: Windows shares')

# Local project: built from the directory that holds this PKGBUILD.
build() {
    cd "$startdir"
    make
}

package() {
    cd "$startdir"
    make DESTDIR="$pkgdir" PREFIX=/usr install
}
