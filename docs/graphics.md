# Faces, pictures and texts as files

Since v0.9 the typefaces the desktop draws with, its larger pictures and the
words programs show are files on the volume rather than data compiled into
every program:

| What | Where | Read by |
|---|---|---|
| Eight Inter faces | `/SHARE/FONTS/*.TFN`, licence in `LICENSE.TXT` | `gfx_font_get()`, `gfx_font_load()` (libgfx, `user/lib/gfxload.c`) |
| Wallpaper, logos, volume, dock icons | `/SHARE/IMAGES/*.BMP` | `gfx_image_load()` (same file) |
| Texts by language | `/SHARE/LANG/<L>/<DOMAIN>.TXT` | `tos_strtab_load()` (libtomatos, `user/lib/tomatos/strtab.c`) |

`/SHARE` belongs to the system and an update replaces it; nothing in it is
meant to be edited in place (`/ETC` is the user's). The declarations are in
`user/include/tomatos/gfxlib.h` and `user/include/tomatos/strtab.h`.

What a file can be that compiled data never was is missing, cut short or
wrong. So every reader here follows one rule: **a missing or broken file
never stops a program.** It prints one line saying which file and why, and
the program goes on with a fallback.

## Fallbacks

| File missing or refused | What the program gets |
|---|---|
| A face | The **8x8 face**: libgfx's 8x8 bitmap font (`gfxdraw.c`), drawn into coverage bytes by `gfx_char()` at scale 1 for the 11 and 13 px faces, 2 for 22 and 24, 3 for 30 and 36, 4 for 48. Printable ASCII; anything else draws as `?`. The line: `gfx: /SHARE/FONTS/UI.TFN: missing -- drawing in the 8x8 face`. |
| A picture | `gfx_image_load()` returns 0, and the caller draws its own: the desktop a gradient in the wallpaper's colours and a volume made of rounded rectangles. |
| A text file, or one text in it | The English text, compiled in by `tools/gen-strings.awk`. |

Compiled into libgfx (`user/lib/gfxassets.c`) are only the things a program
must draw with no volume at all: the pointer, the window-chrome and menu-bar
masks and the 16 px file icons. Everything else — the dock icons and the
logos included — exists only as a file. A dock icon that is missing is drawn
as a tile with the app's first letter ([desktop.md](desktop.md)), a missing
logo as a tomato drawn by hand (`tk_draw_tomato()`).

The desktop asks for all eight faces when it starts and prints what came
from files, before its first frame:

    gui: 8 fonts, 7 pictures

The pictures are the wallpaper, the volume and one icon per app in the
`dock` line of `/ETC/DESKTOP.CFG` — seven with the dock the system ships.
Fewer than eight fonts, or fewer pictures than two plus the dock's entries,
means the lines above it in the log name the file that was missing or
refused.

## The face file: .TFN

Little-endian throughout. Built so that loading is one `read()` and a
check: the gfx_font handed out points into the file's own buffer.

    offset  size  field
    0       4     magic "TFN1"
    4       4     file size in bytes -- must equal the size read
    8       2     size: pixels per em, 1..255
    10      2     ascent: pixels above the baseline, <= 255
    12      2     descent: pixels below it, <= 255
    14      2     line height, 1..512
    16      2     cap height
    18      2     x height
    20      2     number of glyphs n, 1..8192
    22      2     missing: glyph drawn for a code point the face lacks
                  (signed; -1 for none)
    24      4     offset of the Latin-1 index (even)
    28      4     offset of the glyph records (multiple of 4)
    32      4     offset of the coverage
    36      4     length of the coverage
    40      24    name, NUL-terminated ("Inter-Regular 13")
    64            the header ends; the generator puts the three blocks
                  next, in this order

The **Latin-1 index** is 256 signed 16-bit glyph numbers, one per code
point U+0000..U+00FF, -1 where the face has none. Code points above it are
found by binary search over the glyph records.

A **glyph record** is 12 bytes, field for field `gfx_glyph`:

    0   2   code point (U+0000..U+FFFF); records sorted by it, strictly rising
    2   1   w: bitmap width in pixels
    3   1   h: bitmap height
    4   1   left: signed, bitmap's left edge from the pen
    5   1   top: signed, bitmap's top edge from the baseline (negative: above)
    6   2   advance, in 1/64 pixel
    8   4   offset of the bitmap in the coverage block

The **coverage** is one byte per pixel, 0 (none) .. 255 (full), w x h bytes
row after row per glyph.

The loader refuses the whole file when any of these does not hold: the
magic, the size in the header against the size read (which catches a
truncated file), the metrics' ranges, the name's NUL, each block inside the
file and behind the header and aligned, every glyph's bitmap inside the
coverage, the codes strictly rising, every index entry -1 or a glyph whose
code is that index. A file is at most 1 MiB.

## The picture file: .BMP

A subset of Windows BMP, the one `tools/gen-assets.py` writes and any image
editor can produce:

- `BM`, then a BITMAPINFOHEADER (40 bytes), BITMAPV4HEADER (108) or
  BITMAPV5HEADER (124);
- **24 bits per pixel**, `BI_RGB` (uncompressed), for a picture without
  transparency; or
- **32 bits per pixel**, `BI_BITFIELDS` with the masks R `0x00FF0000`,
  G `0x0000FF00`, B `0x000000FF`, A `0xFF000000` -- which needs the V4 or V5
  header, because the 40-byte one has no alpha mask;
- one plane; rows bottom-up (positive height) or top-down (negative);
- at most 2048 x 2048 pixels.

Refused: palettes, RLE, 16-bit pixels, 32 bits without the alpha mask,
anything larger, and a file whose pixel rows end past its end. The alpha in
the file is straight; the loader premultiplies each pixel as `gfx_image`
requires, rounding `(c * a + 127) / 255`, which is what the generator used
when the pictures were still compiled in. It reads a row at a time, so a picture
costs its `w * h * 4` bytes of memory and no more.

The files the system ships, with names fixed because programs open them by
name:

| File | Size | What |
|---|---|---|
| `WALLPAPR.BMP` | 240 x 135, 24 bit | the wallpaper; the desktop scales any size to cover the screen |
| `DISK64.BMP` | 64 x 64 | the volume on the desktop |
| `TOMATO96.BMP`, `TOMATO32.BMP` | 96, 32 | the logo |
| `FILES.BMP`, `CALC.BMP`, `CLOCK.BMP`, `ACTIVITY.BMP`, `WELCOME.BMP`, `TERMINAL.BMP` | 56 x 56 | the dock icons |

## Text files

The format of `tomatos/strtab.h`, shared with the settings files: one
`KEY = text` per line, `#` starts a comment line, blank lines are ignored,
spaces around the key and the text do not count. The text runs to the end
of the line; `\n`, `\t` and `\\` stand for a newline, a tab and a
backslash, and any other backslash is kept as it is. Keys are `A-Z`, `0-9`
and `_`. `COUNT` cannot be a key: the generated enum already has
`STR_<DOMAIN>_COUNT`.

- **The English file is the source.** `tools/gen-strings.awk` turns
  `sysroot/SHARE/LANG/EN/<DOMAIN>.TXT` into `build/strings/strings_<DOMAIN>.h`
  at build time: the enum of keys and the English texts as the compiled
  fallback. English therefore needs no file at run time, and none is read.
- **Which language** comes from the argument of `tos_strtab_load()`, or
  `$LANG` when it is 0. Only the first two letters count, and only when a
  third letter does not follow: `de`, `DE`, `de_DE` and `de_DE.UTF-8` all
  read `/SHARE/LANG/DE/<DOMAIN>.TXT`. `en`, `C`, `POSIX`, empty or unset
  mean English.
- **Each line overrides one key.** Keys the program does not know and lines
  that are not `KEY = text` are passed over without a word, so a translation
  written for a newer program still works with an older one. A key the file
  lacks stays English.
- **The printf check.** A text is used as a printf format, so a translation
  must read the same arguments: its conversions are compared one by one
  with the English text's (the conversion letter, length modifiers and `*`;
  flags, widths and precisions may differ). A value that differs is ignored
  with one line, and that text stays English:
  `strtab: /SHARE/LANG/DE/GFXTEST.TXT line 8: FORMAT has other % conversions than the English text, ignored`.
- A file is at most 64 KiB.

A program that uses a domain includes `strings_<DOMAIN>.h` and names it as
a prerequisite of the object in its `mk/` fragment. Spell the directory as
`$(BUILD_DIR)/strings/`: the fragments are read before the Makefile defines
`STRINGS_DIR`, and a prerequisite is expanded when it is read.

## Regenerating the faces and pictures

    make assets                     # or: python3 tools/gen-assets.py
    make assets PREVIEW=build/prev  # also PNGs of everything, to look at

`tools/gen-assets.py` needs Python 3 and Pillow; the build image
(`tomatos-build3`) has both, so from a Mac:

    docker run --rm --platform linux/amd64 -v "$PWD":/src -w /src \
        tomatos-build3 python3 tools/gen-assets.py

It downloads the Inter 4.0 release once into `build/assets-cache/` and
checks it against a pinned SHA-256, re-runs itself under `python3 -I` before
it reads the download, renders the faces and draws the pictures, and writes:

- `sysroot/SHARE/FONTS/*.TFN` and `LICENSE.TXT`;
- `sysroot/SHARE/IMAGES/*.BMP`;
- `user/lib/gfxassets.c` and `user/include/tomatos/gfxassets.h`.

All of it is committed; a normal build needs neither Python nor Pillow. The
output is deterministic -- with Pillow 10.2, as in the build image, a run
over an unchanged script leaves `git status` clean -- so a diff after a run
is a change the script made.

A new wallpaper needs none of this: any BMP of the subset above, copied to
`/SHARE/IMAGES/WALLPAPR.BMP`, is what the desktop shows next time it starts.

## Testing

`gfxtest` (`user/gfxtest/`) loads every face, and every picture at the size
the desktop and the apps draw it at, makes a missing, a truncated and a
corrupted face and checks that each falls back, checks that a missing and a
truncated BMP are refused, and reads the `GFXTEST` texts in English and
German. `tools/smoke_steps/assets.py` runs it in both boot modes and checks
the desktop's start line: all eight faces, and at least the wallpaper, the
volume and one icon per dock entry.
