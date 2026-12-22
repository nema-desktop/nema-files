# Helwan Linux Distro Product
# Maintainer        : Saeed Badreldin (sma Coding Channel)
# Project Name      : Nema Desktop
# Project Repsitory : https://github.com/nema-desktop
# Distro Repsitory  : https://github.com/helwan-linux
# Website           : https://helwan-linux.github.io/helwanlinux/
# E-mail            : helwanlinux@gmail.com

pkgname=nema-files
pkgver=0.9.3
pkgrel=2
pkgdesc="Nema Files: the file manager of Nema Desktop"
arch=('x86_64')
url="https://github.com/nema-desktop/nema-files"
license=('GPL3')
depends=('gtk3' 'gvfs' 'shared-mime-info' 'libarchive' 'librsvg')
makedepends=('gcc' 'make' 'pkgconf' 'gettext')
optdepends=('libjpeg-turbo: lossless JPEG rotation' 'imagemagick: rotate PNG and other images' 'udisks2: USB and internal disks' 'gvfs-mtp: phones (Android)' 'gvfs-gphoto2: cameras and iPhones' 'gvfs-smb: Windows shares' 'poppler: PDF preview' 'zip: compress to zip if libarchive is missing')

# Local project: built from the directory that holds this PKGBUILD.
build() {
    cd "$startdir"
    make
}

package() {
    cd "$startdir"
    make DESTDIR="$pkgdir" PREFIX=/usr install
}
