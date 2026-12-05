# Building and Installing TermmiK

TermmiK is designed to be extremely easy to compile from source. Since it does not rely on massive GUI toolkits like GTK or Qt, the dependencies are very minimal.

## Arch Linux (AUR)

If you are on Arch Linux, the easiest way to install TermmiK is directly from the Arch User Repository (AUR). The package is configured as a split package, automatically building the latest git commit and letting you choose your exact backend setup.

Using an AUR helper like `yay` or `paru`:
```bash
yay -S termmik-git
```

During installation, the helper should prompt you to select your preferred build:
- termmik-git (Full X11 & Wayland support)
- termmik-wayland-git (Strictly only Wayland support)
- termmik-x11-git (Strictly only X11 support)

The PKGBUILD compiles all three variants by default (each one needs its own
`-D` flags, so they cannot share objects). If you only ever install one of
them, say so and the other two are skipped:

```bash
_variants="wayland" yay -S termmik-git
# or, building by hand:
_variants="x11" makepkg -si
```
Valid values are `full`, `x11` and `wayland`; combine them with spaces when you
want more than one, e.g. `_variants="full x11"`.

## Building from Source

If you are not on Arch Linux or prefer to compile manually, follow the steps below.

## Dependencies

Before compiling, ensure you have a C compiler (`gcc` or `clang`), `make`, and the basic display server headers installed on your system.

### Ubuntu / Debian
```bash
# Core build tools and musl libc (no font libraries needed)
sudo apt install build-essential musl-tools

# X11 Support (Optional but default)
sudo apt install libx11-dev libxext-dev

# Wayland Support (Optional but default)
sudo apt install libwayland-dev libxkbcommon-dev
```

### Arch Linux
```bash
# Core build tools and musl libc
sudo pacman -S base-devel musl

# X11 Support
sudo pacman -S libx11 libxext

# Wayland Support
sudo pacman -S wayland libxkbcommon
```

> [!NOTE]
> Fontconfig, FreeType and libwayland-cursor are **not** dependencies: TermmiK
> finds fonts and loads Xcursor pointer themes with its own built-in readers.

## Compilation

By default, TermmiK compiles with support for **both** X11 and Wayland. It automatically detects the correct protocol at runtime.

To build the default binary with standard GCC:
```bash
make
```

### Static Linking / Musl libc (Recommended for Minimal Bloat)
TermmiK was architected to be incredibly lightweight and specifically targets `musl libc` for minimal memory overhead.

To compile a fully static binary using `musl`:
```bash
make CC="musl-gcc -static"
```

> [!WARNING]
> Building a **fully static** musl binary requires that the remaining system graphics libraries (`libX11`, `libwayland-client`, `libxkbcommon`) are *also* compiled against musl libc. On standard GNU/Linux distributions (like Ubuntu or Arch), these libraries are dynamically linked against `glibc` by default. To successfully compile a 100% statically linked musl binary without linker errors, it is highly recommended to build TermmiK on a native musl distribution like **Alpine Linux** or **Void Linux (musl)**.

### Advanced Compilation Flags

By default TermmiK is compiled for the exact CPU of the machine you build on (`-march=native`) — the AUR package does the same. If you want to build a portable binary instead (for another machine, a distro build box, or to redistribute it), turn it off:

```bash
make NATIVE=0
```

**Add extra compiler flags (here: raise the optimization level):**
```bash
make EXTRA_CFLAGS="-O3"
```

**Compile for Wayland ONLY (Disables X11 support):**
```bash
make DISABLE_X11=1
```

**Compile for X11 ONLY (Disables Wayland support):**
```bash
make DISABLE_WAYLAND=1
```

**Clean build directory:**
If you want to switch compilation targets or rebuild from scratch, always run:
```bash
make clean
```

## Installation
TermmiK produces a single, heavily-optimized binary.
To install it, simply move the executable to a directory in your PATH:
```bash
sudo cp TermmiK /usr/local/bin/termmiK
```
