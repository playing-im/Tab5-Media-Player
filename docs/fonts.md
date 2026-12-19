# Japanese and Chinese text

The UI is Montserrat (LVGL's built-in) with Noto Sans CJK behind it for
everything Montserrat does not have. Only the two roles that ever show file
names, tags or Hygge titles are chained: `LV_WIDGETS_FONT_BODY` (24 px) and
`LV_WIDGETS_FONT_TITLE` (38 px). `HEADING` (28 px) and
`CAPTION`/`BUTTON` (20 px) are modal titles, modal bodies and button labels —
all fixed English strings today, so they stay Montserrat and would show
placeholder boxes if CJK ever reached them.

## Why a resgen pack and not an `lv_font_t`

The 17,354-glyph subset costs 5.3 MB across the 24 px and 38 px packs, tables
included, inside the 8 MB `resources` partition (see
[`resources.md`](resources.md)). Neither LVGL's `lv_font_fmt_txt` nor its
compressed variant (`LV_USE_FONT_COMPRESSED`, which decompresses and
`lv_malloc`s line buffers on *every* draw) keeps a decoded glyph around, so
the pack is generated in its own format and drawn by esp-devkit's
`PackedFont`, which caches decoded glyphs as A8 masks in PSRAM (format and
decoder: `esp-devkit/docs/resgen.md`).

Storing the 24 px pack raw (`"compress": false`) was tried and reverted: it
costs the best part of 150 KB and buys nothing measurable. Scrolling a
directory of Japanese file names in the simulator decoded 358 glyphs against
3072 cache hits, 0.7 ms of decoding in total — about 2 us per glyph — and
never fell back to LVGL's draw buffer.

Only the native sizes are stored. Rendering another size by scaling a master
was measured (a 24 px glyph area-averaged from the 38 px master) and looks
visibly softer than the native 24 px raster, so the two sizes the UI actually
uses are each stored at their own size.

## Pack metrics

Codepoints in a pack are limited to the BMP; the subset needs nothing above
U+FFFF.

Noto's own line metrics (1.45 em) are far taller than Montserrat's box, so the
chain in `app/ui_font.cpp` keeps Montserrat's metrics and grows them by the
pack's `max_ascent`/`max_descent` only far enough that no kanji is clipped:
1 px at 24 px, 2 px at 38 px.

## The font file

`app/resources/fonts/NotoSansCJK-subset.ttf` is `NotoSansSC.ttf` (static
Regular) cut down to `cjk_glyphs.txt`. It replaced the earlier JIS X 0208-only
Japanese subset: Hygge's shelves mix Traditional and Simplified Chinese, and
the Japanese pack left 33 characters in the current shelf as placeholder
boxes (for example 吗, 你, 懒, 壓, 眾, 黃, 黑). The CJK subset is the old JIS
X 0208 list (symbols, kana, 6355 kanji, CP932 specials, Latin-1) plus GB2312
and Big5, so Japanese file names keep working and modern Simplified and
Traditional Chinese titles render.

`cjk_glyphs.txt` is one character per line, with `#` comment lines; ASCII is
deliberately absent because Montserrat comes first in the chain. To
regenerate the TTF after editing the glyph list:

```sh
nix develop -c sh -c '$RESGEN_PYTHON -m fontTools.subset /path/to/NotoSansSC.ttf \
    --text-file=<glyph list without the # lines> \
    --output-file=app/resources/fonts/NotoSansCJK-subset.ttf \
    --layout-features= --no-hinting --name-IDs="*"'
```

The source font is static Regular (weight 400), so `resources.json` carries no
`variation`. Characters outside the list render as LVGL's placeholder box.

## Decomposed kana

File names written by macOS and titles from some senders arrive in NFD.
`PackedFont` composes kana followed by U+3099/U+309A (see
`esp-devkit/docs/resgen.md`). Sorting still compares raw bytes, so NFD and NFC
names do not interleave.

## Checking it

`simulator/verify/japanese.txt` walks into a directory of Japanese file names
and opens one, covering both sizes. It expects those files on the simulator's
SD card (`simulator/sdcard`, which is not in git, like every other verify
script's fixtures). The physical shelf (Videos + Stories) is the Chinese check:
every title and subtitle should render without placeholder boxes.
