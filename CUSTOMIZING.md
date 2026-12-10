# Customizing TermmiK

TermmiK is built to be customizable **without giving up speed or a small footprint** — every option below is handled by the same tight C renderer, costs nothing when unused, and needs no recompile. This page shows what you can do; the complete option reference lives in [CONFIG.md](./CONFIG.md).

All options go in `~/.config/termmiK/config` (`key=value`, one per line). If something's wrong, TermmiK prints the exact line number on launch.

---

## 1. The look: fonts, spacing, colors

```ini
font_name=JetBrains Mono
font_size=14

# Fine-tune the grid without touching the font (pixel deltas, negatives ok)
adjust_line_height=2
adjust_column_width=1
adjust_baseline=1

# Full 16-color palette + defaults (hex, '#' optional)
foreground=#DDDDDD
background=#101014
color0=#000000
color8=#767676
cursor_color=#00FF00
```

Fonts are rasterized in-process (`stb_truetype`) — no fontconfig or FreeType. Family names are matched by a tiny built-in finder that scans the standard font directories, so `monospace`, `DejaVu Sans Mono`, `JetBrains Mono` or a full path all work; patched fonts answer to both of their family names (`JetBrainsMono Nerd Font` and `JetBrainsMono NF`). Bold and italic use the **real faces** of that family when installed (falling back to double-strike/shear otherwise), and box drawing is taken from the font when it ships the whole block, so it matches the text weight and is antialiased.

```ini
# Optional: point bold/italic at specific faces. Leave them out and TermmiK
# picks the Bold / Italic faces of the font above.
#bold_font=JetBrainsMono Nerd Font:style=Bold
#italic_font=JetBrainsMono Nerd Font:style=Italic

# auto (default) | procedural (always synthesize) | font (always prefer the font)
line_art=auto
```

## 1b. Ligatures and font features

```ini
# On by default: the font's own substitutions (-> ⇒, != ≠, ...)
ligatures=1

# Extra OpenType tags: +enable / -disable. Stylistic sets, slashed zero, ...
font_features=+zero +ss01 -dlig
```

Shaping happens in-process (the terminal parses the font's GSUB table itself),
so it costs nothing when unused: rows are shaped, cached by content, and only
re-shaped when their text changes. Bold and italic cells keep their own faces
and stay one glyph per cell, and `ligatures=0` gives strict one-character
per-cell rendering (handy when aligning columns).

## 2. The cursor: block, bar, blink

```ini
# Shape: 0 = block (█), 1 = underline (▁), 2 = bar (|)
cursor_shape=2

# 0 = no cursor at all, 1 = blinking (fixed 300ms cadence), 2 = steady
cursor_blink=1

# While blinking: go solid after N seconds of idleness
cursor_stop_blinking_after=15

# Text color under a block cursor (otherwise inverted)
cursor_text_color=#101014
```

Apps can restyle the cursor at runtime too — vim's insert-mode bar, tmux shapes, all via `DECSCUSR`. An unfocused window shows the block cursor as an outline (in `cursor_color`), so a terminal sitting in the background does not glow as a solid rectangle.

## 2a. Keyboard and mouse

Nothing to configure, but these are the built-in bindings:

```text
Ctrl+Shift+C / V        copy / paste (clipboard); Ctrl+C / V stay for the shell
Ctrl+Insert / Shift+Insert  copy / paste, the xterm-style aliases
Middle click            paste the PRIMARY selection (what you last selected)
Ctrl+click              open a link (OSC 8 or a URL in the text)
Ctrl+Shift+= / - / 0    font size up / down / reset   (Ctrl+wheel works too)
Shift+wheel             scroll history, even while a full-screen app owns the wheel
Shift+PageUp / PageDown page through scrollback
Ctrl+Shift+Home / End   jump to the oldest / newest line
Ctrl+Shift+Up / Down    jump to the previous / next shell prompt (OSC 133)
```

`copy_on_select=0` turns off copy-on-selection (see
[CONFIG.md](./CONFIG.md)); selections then only reach the clipboard through
`Ctrl+Shift+C`.

## 2b. Links

`Ctrl+click` opens links. `OSC 8` hyperlinks (emitted by `ls --hyperlink`, gcc,
cargo, tmux...) are always underlined and come with their own URI; next to
those, TermmiK detects URLs in ordinary text — `https://`, `http://`,
`ftp(s)://`, `file://`, `mailto:` and bare `www.` hosts — and underlines them
while you hold `Ctrl` over them. Trailing punctuation is trimmed, and a link
that wraps across lines still opens whole. No configuration needed; `xdg-open`
decides which browser is used. `Ctrl+click` on text that is not a link selects
it like a normal click.

## 3. Glass: transparency & image backgrounds

```ini
# Per-pixel window transparency — text stays crisp
opacity=0.7

# ...or put a picture behind your shell
background_image=/home/you/Pictures/wall.png
background_image_opacity=0.5    # blend over the background color
background_image_mode=stretch   # stretch | center | tile
```

The image is pre-composited once — per-frame cost is a memory copy — and it plays perfectly with transparency: at `opacity=0.7` the whole scene sits at 70% window alpha. Programs can even re-theme at runtime via `OSC 11` and the image re-blends live.

## 4. Margins & window geometry

```ini
padding_x=8                     # sets left+right...
padding_y=8                     # ...and top+bottom
padding_left=16                 # per-side overrides for asymmetric layouts
padding_bottom=0

window_scale=0.9                # initial window size vs. the screen
```

## 5. Scroll & bell

```ini
scrollback_lines=1000           # history depth (memory grows with this)
mouse_scroll_step=5             # lines per wheel tick
visual_bell_duration=0.15       # screen flash when a program rings the bell
```

## 5a. Mouse selection, links & zoom

Click and drag selects text; **double-click** selects the word under the
pointer, **triple-click** the whole logical line (wrapped lines included).
Programs that emit **OSC 8 hyperlinks** (`ls --hyperlink`, gcc, cargo, ...)
get underlined links — **Ctrl+click** opens one with `xdg-open`.

`Ctrl+Shift+=` / `Ctrl+Shift+-` zoom the font live, `Ctrl+Shift+0` resets to
the configured size, and **Ctrl+mouse-wheel** does the same from the mouse.
On HiDPI displays the scale factor is picked up automatically (Wayland output
scale, or `Xft.dpi` on X11), so text stays the same physical size and renders
at native resolution.

## 5b. Frame rate

```ini
frame_rate=0                    # 0 = as fast as output/compositor allow
                                # 30/60/144 caps presentation for fast animations
                                # (saves CPU/battery; below ~24 adds typing lag)
```

TermmiK only draws when something changes, so this affects animations like
`cava` or `cmatrix`, not an idle prompt. On Wayland the compositor already
paces frames to your display's refresh rate, so raising the cap above it has
no effect; on X11 the cap keeps fast-writing programs from presenting
hundreds of frames a second.

## 6. What runs inside

```ini
shell=zsh -l                    # command to spawn (default: $SHELL)
env EDITOR=helix                # repeatable environment variables
env TERMINAL=termmik
term_name=xterm-256color        # the exported TERM
bold_brightens_text=1           # bold maps to the bright palette
```

## 7. Selection colors

```ini
# Classic terminals invert on selection; you can pin exact colors instead
selection_foreground=#101010
selection_background=#FFCC00
```

## 8. Runtime theming (no config edit needed)

Programs control TermmiK live:

- `OSC 4` — read or set any palette entry
- `OSC 10` / `OSC 11` — query or change default foreground/background (this is how termenv/bubbletea-based tools pick themes)
- `OSC 104` / `OSC 110` / `OSC 111` — reset palette and defaults to your config values
- `OSC 52` — copy to the system clipboard (nvim, tmux, ...)
- `DECSCUSR` — cursor shape per-mode
- `CSI 8 t` — resize the window from a script

Try it live: `printf '\033]11;#1a1b26\033\\'` retints the background instantly.

---

## Full reference

Every option, default and unit is documented in [CONFIG.md](./CONFIG.md), including the line-numbered diagnostics TermmiK prints when your config has a mistake.
