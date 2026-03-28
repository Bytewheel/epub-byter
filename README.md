# ByteWheel eReader (C)

A cross-platform eReader project in C with EPUB support, multi-book library management, reading position persistence, and manual bookmarks.

## What You Get

- Core EPUB reader engine (`bytewheel_core`)
- Terminal CLI app (`bytewheel_ereader`)
- Optional ncurses TUI app (`bytewheel_ereader_ncurses`)
- SDL2 desktop GUI app (`bytewheel_ereader_gui`)

## Features

- Multi-book library (`add`, `list`, `open`)
- EPUB metadata and chapter indexing
- Persisted reading location per book
- Manual bookmarks per book
- Resume support when reopening books
- Portable CFI-like stored location format with element paths + ID assertions (`epubcfi(/6/<spine>!/<path>[id]:<offset>)`)

## Dependencies

Required for core + CLI:

- C compiler with C11 support
- CMake 3.16+
- `libzip`
- `libxml2`

Optional:

- ncurses TUI: `ncursesw`
- GUI: `SDL2`, `SDL2_ttf`
- GUI images: `SDL2_image`
- TUI image rendering (optional): `libsixel` (`-DBYTEWHEEL_ENABLE_SIXEL=ON`)

## Build

Minimal (core + CLI only):

```bash
cmake -S . -B build -DBYTEWHEEL_ENABLE_NCURSES=OFF -DBYTEWHEEL_ENABLE_GUI=OFF
cmake --build build
```

With ncurses and GUI:

```bash
cmake -S . -B build -DBYTEWHEEL_ENABLE_NCURSES=ON -DBYTEWHEEL_ENABLE_GUI=ON
cmake --build build
```

With SIXEL-enabled TUIs:

```bash
cmake -S . -B build \
  -DBYTEWHEEL_ENABLE_NCURSES=ON \
  -DBYTEWHEEL_ENABLE_GUI=ON \
  -DBYTEWHEEL_ENABLE_SIXEL=ON
cmake --build build
```

## Run

CLI:

```bash
./build/bytewheel_ereader
```

ncurses (when enabled):

```bash
./build/bytewheel_ereader_ncurses
```

GUI (when enabled):

```bash
./build/bytewheel_ereader_gui
```

GUI theme mode:

```bash
./build/bytewheel_ereader_gui --theme system
./build/bytewheel_ereader_gui --theme light
./build/bytewheel_ereader_gui --theme dark
```

All apps support a custom DB location:

```bash
--db /path/to/library.db
```

GUI supports a custom font path:

```bash
--font /path/to/font.ttf
```

GUI controls:

- Library: `A` file picker, `/` manual path, `1` light, `2` dark, `3` system, `T` open TOC, `I` open index
- File picker: arrows to navigate, Enter to open/select, Backspace parent, `r` refresh, `/` manual path
- Reader: adaptive page layout with line-safe wrapping and hyphen continuation for split words plus inline image blocks; `L` links picker, `V` image picker, `T` TOC, `I` index
- Link picker: arrows move selection, Enter opens link, mouse click opens clicked link, `Esc` closes picker
- Image picker: arrows move selection, Enter opens image view, `Esc` closes picker
- Image view: `Esc` back to image picker, `Up/Down` previous/next image

ncurses controls:

- Library: `a` file picker, `/` manual path, arrows navigate, Enter open, `t` TOC, `i` index
- File picker: arrows navigate, Enter select/open, Backspace parent, `r` refresh, `Esc` cancel, `/` manual path
- Reader: `q` quits app globally; pages use adaptive line wrapping with hyphen continuation and inline SIXEL images when enabled; header shows `SIXEL:on/off`; `l` links picker, `v` image picker, `t` TOC, `i` index
- Link picker: arrows move selection, Enter opens link, `Esc` closes picker
- Image picker: arrows move selection, Enter views image, `Esc` closes picker

If built with SIXEL support, ncurses can render chapter images inline. To disable SIXEL at runtime:

```bash
BYTEWHEEL_TUI_SIXEL=0 ./build/bytewheel_ereader_ncurses
```

If built with SIXEL support, CLI also renders chapter images inline when `[IMG:N]` markers appear.

CLI abbreviations:

- Library: `h` help, `a` add, `l` list, `o` open, `m` marks, `q` quit
- Reader: `h` help, `s` show, `n`/`f` next, `p` prev, `g` goto, `pg` page, `w` where, `m` mark, `ml` marks, `j` jump, `t` toc, `ix` index, `ln` links, `img` images, `b`/`q` back

## CLI Commands

Library mode:

- `help`
- `add <epub_path>`
- `list`
- `open <book_id|index>`
- `marks <book_id|index>`
- `quit`

Reader mode:

- `show`
- `next`
- `prev`
- `goto <chapter>`
- `page <num>`
- `where`
- `mark <name>`
- `marks`
- `jump <name>`
- `toc`
- `index`
- `links`
- `<number>` (open numbered link from current `links` list)
- `images`
- `back`

## Notes

- EPUB support is text-focused and extracts readable text from XHTML/HTML spine items.
- Library state is file-backed (`bytewheel_library.db` by default).
- Stored locations now include chapter spine + local element path + optional ID assertion + character offset (closer to canonical EPUB CFI behavior).
- Backward compatibility is retained for older `chapter:x` and `chapter:x:page:y` values.
