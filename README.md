# ByteWheel eReader (C)

A cross-platform eReader project in C with EPUB support, multi-book library management, reading position persistence, and manual bookmarks.

## What You Get

- Core EPUB reader engine (`bytewheel_core`)
- Terminal CLI app (`bytewheel_ereader`)
- SDL2 desktop GUI app (`bytewheel_ereader_gui`)

## Screenshots

### CLI (terminal)
![Neuromancer in CLI](neuromancer.png)
![Skinny Legs and All in CLI](skinny.png)

### GUI (SDL2 desktop)
![Neuromancer in GUI](neuromancer-gui.png)
![Skinny Legs and All in GUI](skinny-gui.png)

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

- GUI: `SDL2`, `SDL2_ttf`
- GUI images: `SDL2_image`
- TUI image rendering (optional): `libsixel` (`-DBYTEWHEEL_ENABLE_SIXEL=ON`)
- PDF support in `bytewheel_convert` (optional): `MuPDF` (`-DBYTEWHEEL_ENABLE_MUPDF=ON`, default `OFF`)

Note on MuPDF: builds that link MuPDF are licensed AGPL-3.0; builds without it
stay MIT (see [LICENSE.md](LICENSE.md)). MuPDF is never picked up implicitly —
it is only used when explicitly enabled.

## Build

Minimal (core + CLI only):

```bash
cmake -S . -B build -DBYTEWHEEL_ENABLE_GUI=OFF
cmake --build build
```

With GUI:

```bash
cmake -S . -B build -DBYTEWHEEL_ENABLE_GUI=ON
cmake --build build
```

With SIXEL-enabled terminal CLI + GUI:

```bash
cmake -S . -B build \
  -DBYTEWHEEL_ENABLE_GUI=ON \
  -DBYTEWHEEL_ENABLE_SIXEL=ON
cmake --build build
```

With MuPDF-backed PDF conversion (AGPL-3.0 build):

```bash
cmake -S . -B build -DBYTEWHEEL_ENABLE_MUPDF=ON
cmake --build build
```

Install to a prefix (e.g. `/usr/local`):

```bash
cmake --install build
```

## Run

CLI:

```bash
./build/bytewheel_ereader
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
- Link picker: arrows move selection, Enter opens link, mouse click selects, mouse double-click opens, `Esc` closes picker
- Image picker: arrows move selection, Enter opens image view, mouse click selects, mouse double-click opens, `Esc` closes picker
- Image view: `Esc` back to image picker, `Q` closes image view to reader, `Up/Down` previous/next image

If built with SIXEL support, CLI also renders chapter images inline when `[IMG:N]` markers appear.

CLI abbreviations:

- Library: `h` help, `a` add, `l` list, `o` open, `m` marks, `q` quit
- Reader: `h` help, `s` show, `z`/`more` quick scrollback, `sc`/`scroll` scrollback browser, `n`/`f` next, `p` prev, `g` goto, `pg` page, `w` where, `m` mark, `ml` marks, `j` jump, `t` toc, `ix` index, `ln` links, `img` images-on-page/fullscreen, `b`/`q` back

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

## Packaging

- **Gentoo**: `app-text/epub-byter` in the [ByteWheel overlay](https://github.com/ByteWheel/gentoo-overlay) (`eselect repository add bytewheel ...`).
- **Arch Linux (AUR)**: [`epub-byter-git`](https://aur.archlinux.org/packages/epub-byter-git) and [`epub-byter-bin`](https://aur.archlinux.org/packages/epub-byter-bin); PKGBUILDs live in [packaging/aur/](packaging/aur/) and are built without MuPDF (MIT).
- Release tarballs (Linux x86_64) are attached to [GitHub releases](https://github.com/Bytewheel/epub-byter/releases) by the `release` workflow on every `v*` tag.
