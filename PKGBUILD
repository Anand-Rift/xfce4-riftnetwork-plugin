# Build from the source tree: makepkg -si
pkgname=xfce4-riftcombined-plugin
pkgver=0.4.0
pkgrel=1
pkgdesc="KDE-style Wi-Fi and Bluetooth panel plugin for Xfce (X11 + Wayland)"
arch=('x86_64' 'aarch64')
license=('GPL-2.0-or-later')
depends=('xfce4-panel>=4.18' 'gtk3' 'libnm' 'bluez' 'gtk-layer-shell')
makedepends=('meson' 'ninja')
optdepends=('nm-connection-editor: set up enterprise (802.1X) networks')
source=()

build() {
  arch-meson "$startdir" build
  meson compile -C build
}

package() {
  meson install -C build --destdir "$pkgdir"
}
