# TermmiK

TermmiK is a Linux terminal emulator built around one idea: **be as customizable as you possibly can, while staying optimized, fast, and low on resources.** Every feature — from image backgrounds to full VT compatibility — is implemented to cost as little as possible in binary size, memory, and frame time.

Written purely in C, TermmiK ships both an **experimental EGL/GLES2 GPU renderer** (glyph atlas, batched quads, images uploaded as textures) and an optimized CPU framebuffer renderer that remains the default while the GPU path is hardened. Either way there is no heavy UI toolkit: no Pango, no Cairo, no GTK — and no fontconfig either. Font discovery, Xcursor pointer themes, glyph rasterization and image decoding are all built in (`stb_truetype` for glyphs, `stb_image` for images), so the binary depends only on the display protocol libraries themselves.

## Features

- **Dual Renderers**: An EGL/GLES2 GPU renderer (batched quads from a shared glyph atlas, images uploaded as GPU textures with the CPU copy released) sits behind `gpu=1`, while the tuned CPU framebuffer renderer stays the default for reliability. The GPU path proves it can present a frame before taking over, rebuilds its atlas instead of dropping glyphs when it fills up, and releases image textures with the pixels. Full features with no framework tax either way.
- **Tiny, Fast Binary**: Compiled with Link-Time Optimization (LTO), tuned for your CPU (`-march=native`) and aggressive space-saving flags, resulting in a small executable that launches instantly. Memory comes from an in-tree allocator with exact-fit size classes and whole-chunk release, so glyph caches and scrollback stay fast with tens of thousands of live blocks, and a stray or repeated `free()` is reported instead of crashing.
- **Maximally Customizable**: Terminal-grade config surface — fonts with spacing adjustments, per-side margins (asymmetric padding), opacity, cursor shape/blink/text color, selection colors, visual bell, scroll step, image backgrounds, custom shell and environment, `TERM` override, initial window scale, a presentation frame-rate cap for fast animations and more — all through a simple config file with line-numbered diagnostics when something's wrong, no recompiling.
- **Native Wayland & X11 Support**: Supports both major Linux display protocols natively without translation layers.
- **Native Clipboard & Selection**: Fully integrated, bloat-free Wayland (`wl_data_device` + primary selection) and X11 clipboard sharing. Highlight text with your mouse and use `Ctrl+Shift+C` / `Ctrl+Shift+V` (`Ctrl+Insert` / `Shift+Insert` also work) without relying on external tools like `xclip` or `wl-clipboard`; plain `Ctrl+C` / `Ctrl+V` are left to the shell, and pasting works even when the clipboard was filled by TermmiK itself. Selections also fill `PRIMARY`, so **middle-click paste** works with every other application. Double-click selects a word, triple-click a full logical line. Applications can also write to the clipboard directly via `OSC 52` (tmux, nvim, opencode...), and clipboard reads negotiate the best MIME type the source offers.
- **Clickable Links, Zoom & HiDPI**: `OSC 8` hyperlinks (`ls --hyperlink`, gcc, cargo...) render underlined and open with `Ctrl+click`, and plain-text URLs (`https://…`, `www.…`, `mailto:…`) are detected too — hold Ctrl to underline the URL under the pointer, click to open it in the browser. `Ctrl+click` anywhere else selects like a normal click. Font size zooms live with `Ctrl+Shift+=`/`-`/`0` or `Ctrl+mouse-wheel`, and scaled displays are handled natively — Wayland output scale and `Xft.dpi` keep text the same physical size at native resolution.
- **Terminal-Style Command Line**: `termmik -e nvim file`, `termmik --title "build"`, `--version`, `--help` — plus an input stack the TUI crowd expects: the **extended keyboard protocol** (`CSI u` push/pop/query, so `Ctrl+I` is no longer `Tab`), **IME support** (`zwp_text_input_v3`, so ibus/fcitx can type CJK), and `OSC 7` working-directory titles next to `OSC 133` prompt marks.
- **Bracketed Paste & TUI-Ready Input**: Pastes are wrapped in bracketed-paste markers (`?2004`) when the running program requests it, so multi-line pastes land safely in shells and TUI apps. Full xterm-style key encoding for arrows, Home/End, Insert/Delete, PageUp/PageDown, `F1`–`F12`, `Shift+Tab`, and Ctrl/Alt/Shift modifier combos, including application cursor key mode (`DECCKM`) and focus reporting (`?1004`).
- **Full SGR Text Attributes**: Bold and italic use the **real bold/italic faces** of your font when it ships them (and fall back to double-struck/sheared glyphs otherwise), while underline, strikethrough and dim are parsed *and rendered*, alongside 16/256-color and truecolor (`38;2;R;G;B`) foreground/background, colon sub-parameter forms (`SGR 4:3`, `38:2::R:G:B`), and underline color (`SGR 58/59`). `COLORTERM=truecolor` is exported to the shell.
- **Unicode Width Model**: CJK and emoji characters occupy two cells (with correct wrap and backspace behavior), combining marks are handled gracefully, invalid UTF-8 resyncs with `U+FFFD` replacement instead of corrupting the stream.
- **Mouse Reporting & Alternate Scroll**: Mouse press/release/drag/hover events are forwarded to applications (`?1000`/`?1002`/`?1003`, with SGR pixel-exact encoding via `?1006`), and the scroll wheel drives pagers like `less` in full-screen apps (`?1007`). The alternate screen never pollutes scrollback.
- **Flawless Keyboard Polling**: Hardware-level keyboard repeating optimized out of the critical Wayland event loop using asynchronous `timerfd` interrupts.
- **Hardware-Accelerated Transparency**: Supports perfectly smooth, per-pixel alpha blending for terminal backgrounds on both Wayland and X11 without fading the text.
- **Image Backgrounds**: Render any PNG/JPEG as your terminal background — stretched (bilinear), centered or tiled — blended over the background color and fully compositing with window transparency and OSC color changes.
- **Ligatures & Font Features, in Pure C**: TermmiK reads the font's OpenType `GSUB` table itself (chaining contextual substitution included), so `->` becomes an arrow and `!=` a not-equal in JetBrains Mono, Fira Code or Cascadia, and `font_features=+ss01 +zero` unlocks stylistic sets and a slashed zero. No HarfBuzz, no shaping library; `ligatures=0` turns it off for strict per-cell rendering.
- **Gamma-Corrected Subpixel Emulation**: Achieves bold, crisp text rendering comparable to Freetype, but without the massive memory overhead, via mathematically optimized `stb_truetype` alpha blending.
- **Seamless Line Art**: All 128 Box Drawing characters (single, double, heavy, mixed, rounded, dashed and diagonals), Block Elements (`█▀▄░▒▓`...) and DEC scan lines render connected with zero gaps — taken from your font when it has the whole box-drawing block, synthesized to fill the cell otherwise, with a `line_art` switch if you prefer one or the other.
- **Dynamic Resizing**: Seamless window reflowing and recalculations on resize events with zero visual artifacts. Scrollback is reachable from the keyboard too: `Shift+PageUp/PageDown`, `Shift+wheel` (even while a full-screen app owns the wheel), `Ctrl+Shift+Home/End`, and `Ctrl+Shift+Up/Down` jump between shell prompts via `OSC 133`.
- **Kitty Graphics Protocol Support**: Fully supports displaying high-resolution images inline via the Kitty image protocol. Handles compressed pixel data (`o=z`), chunked data transfers (`m=1`), and precise cursor-aligned image positioning, making tools like `icat` and `fastfetch` render beautifully.
- **Proper Terminal Queries**: Replies to `DSR`, `CPR`/`DECXCPR`, `DA1`/`DA2`, `XTVERSION`, `DECRQM` and keyboard-protocol queries, and answers `OSC 10`/`OSC 11` color queries so programs (termenv, bubbletea, etc.) can detect your background and pick the right theme automatically. Window title updates via `OSC 0/2` are honored. Also supported: `OSC 4`/`104` palette get/set/reset, `OSC 10`/`11` runtime color changes (live theme switching), window ops (`CSI 14/16/18 t` size reports and `CSI 8 t` resize requests), tab stops (`HTS`/`TBC`/`CHT`/`CBT`), cursor styles (`DECSCUSR`), soft reset (`DECSTR`), origin mode (`DECOM`), scroll region inserts/deletes and `REP` — verified against vim, less, nano, top and ncurses apps.

## Build Configurations

For detailed instructions on compiling the terminal from source, installing dependencies, and applying size-optimizing compiler flags, please see [BUILD.md](./BUILD.md).

## Customizing

Head to [CUSTOMIZING.md](./CUSTOMIZING.md) for a guided tour of everything you can tweak — with ready-to-copy example configs — or [CONFIG.md](./CONFIG.md) for the full option reference.



## Running

Simply run the executable from your shell:

```bash
./TermmiK
```

TermmiK will automatically query your display size and intelligently spawn an optimized terminal window exactly 10% smaller than your screen resolution.

## Configuration

TermmiK supports dynamic configuration via a flat-text config file located at `~/.config/termmiK/config`.

For a full list of configuration options, color palettes, and formatting details, please refer to [CONFIG.md](./CONFIG.md).
