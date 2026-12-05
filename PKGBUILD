# Maintainer: SfymmiK <simonplayz002@gmail.com>
#
# Builds three variants from one source tree: full (X11 + Wayland), X11 only
# and Wayland only. Each variant needs its own compile (-D_HAS_X11 /
# -D_HAS_WAYLAND change every object), so this is three sequential `make` runs
# in the same checkout instead of three copies of the tree, and the package
# functions only install the binary build() already produced.
#
# Only want one of them? Name the variants you actually install:
#     _variants="x11" makepkg -si
# The default builds all three, which is what a plain `makepkg` needs.

pkgbase=termmik-git
pkgname=('termmik-git' 'termmik-x11-git' 'termmik-wayland-git')
pkgver=1.0.r1.g1234567 # replaced by pkgver()
pkgrel=1
pkgdesc="A custom lightweight C-based terminal emulator"
# The VT parser uses SSE4.1/AVX intrinsics without runtime dispatch, so this
# builds on x86_64 only.
arch=('x86_64')
url="https://git.sfymmik.xyz/SfymmiK/TermmiK"
license=('GPL3')

# Everything needed to compile any of the variants; the runtime dependencies
# are declared per package below.
makedepends=('git' 'make' 'gcc' 'libx11' 'libxext' 'wayland' 'libxkbcommon' 'libglvnd')

# Build for the CPU of the machine running makepkg (-march=native), which is
# what AUR user builds want. Set to 0 for a portable package (e.g. when the
# result is redistributed to other machines).
_native=1

source=("${pkgbase}::git+https://github.com/SFYMMIK/TermmiK.git")
# Fallback source (uncomment if GitHub is down)
# source=("${pkgbase}::git+https://git.sfymmik.xyz/SfymmiK/TermmiK.git")
sha256sums=('SKIP')

pkgver() {
  cd "$pkgbase"
  printf 'r%s.%s' "$(git rev-list --count HEAD)" "$(git rev-parse --short HEAD)"
}

# Variants to compile, space separated: full, x11, wayland.
_variants=${_variants:-"full x11 wayland"}

build() {
  cd "$pkgbase"
  local variant flags
  for variant in $_variants; do
    case $variant in
      full)    flags=() ;;
      x11)     flags=('DISABLE_WAYLAND=1') ;;
      wayland) flags=('DISABLE_X11=1') ;;
      *)       error "unknown variant '$variant' (use full, x11 or wayland)" ;;
    esac
    make clean
    make -j"$(nproc)" NATIVE=$_native "${flags[@]}"
    # Keep the binary outside the checkout so `make clean` cannot remove it.
    install -Dm755 TermmiK "$srcdir/termmik-$variant"
  done
  make clean
}

# Shared install step: binary, desktop entry and the icon sizes.
_install_variant() {
  local variant=$1 size
  if [[ ! -f "$srcdir/termmik-$variant" ]]; then
    error "the '$variant' variant was not built; add it to _variants"
    return 1
  fi
  install -Dm755 "$srcdir/termmik-$variant" "$pkgdir/usr/bin/termmik"
  install -Dm644 "$srcdir/$pkgbase/termmik.desktop" \
    "$pkgdir/usr/share/applications/termmik.desktop"
  for size in 16 24 32 48 64 128 256 512; do
    install -Dm644 "$srcdir/$pkgbase/icons/termmik-$size.png" \
      "$pkgdir/usr/share/icons/hicolor/${size}x${size}/apps/termmik.png"
  done
}

package_termmik-git() {
  pkgdesc="A custom lightweight C-based terminal emulator (X11 and Wayland)"
  depends=('glibc' 'libx11' 'libxext' 'wayland' 'libxkbcommon' 'libglvnd')
  provides=('termmik')
  conflicts=('termmik' 'termmik-x11-git' 'termmik-wayland-git')

  _install_variant full
}

package_termmik-x11-git() {
  pkgdesc="A custom lightweight C-based terminal emulator (X11 only)"
  depends=('glibc' 'libx11' 'libxext' 'libglvnd')
  provides=('termmik')
  conflicts=('termmik' 'termmik-git' 'termmik-wayland-git')

  _install_variant x11
}

package_termmik-wayland-git() {
  pkgdesc="A custom lightweight C-based terminal emulator (Wayland only)"
  depends=('glibc' 'wayland' 'libxkbcommon' 'libglvnd')
  provides=('termmik')
  conflicts=('termmik' 'termmik-git' 'termmik-x11-git')

  _install_variant wayland
}
