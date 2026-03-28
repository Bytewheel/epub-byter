#include "ui_sdl.h"

#include "library_actions.h"
#include "reader_position.h"
#include "reader_runtime.h"

#if defined(_WIN32)
#include <SDL.h>
#include <SDL_ttf.h>
#else
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SDL_HINT_RENDER_VSYNC
#define SDL_HINT_RENDER_VSYNC "SDL_RENDER_VSYNC"
#endif

typedef enum {
    GUI_LIBRARY = 0,
    GUI_READER = 1,
    GUI_PROMPT = 2
} GuiScreen;

enum {
    GUI_PROMPT_NONE = 0,
    GUI_PROMPT_ADD_BOOK = 1,
    GUI_PROMPT_BOOKMARK = 2,
    GUI_PROMPT_JUMP = 3
};

typedef struct {
    Library *lib;
    GuiScreen screen;
    GuiScreen prompt_return_screen;
    int prompt_action;

    int selected;
    int list_scroll;

    int has_runtime;
    ReaderRuntime runtime;

    char *chapter_text;
    size_t chapter_text_len;
    size_t chapter_page_count;
    size_t chapter_cache_idx;
    int chapter_cache_valid;

    char status[256];
    Uint32 status_until;

    char prompt_label[64];
    char prompt_buffer[PATH_MAX_LEN];
    size_t prompt_len;

    SDL_Window *window;
    SDL_Renderer *renderer;
    TTF_Font *font_title;
    TTF_Font *font_main;
    TTF_Font *font_small;

    int win_w;
    int win_h;
} GuiState;

typedef struct {
    int x;
    int y;
    int w;
    int h;
} Rect;

static void rect_fill(SDL_Renderer *r, Rect rc, SDL_Color c) {
    SDL_Rect s;
    s.x = rc.x;
    s.y = rc.y;
    s.w = rc.w;
    s.h = rc.h;
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
    SDL_RenderFillRect(r, &s);
}

static void rect_outline(SDL_Renderer *r, Rect rc, SDL_Color c) {
    SDL_Rect s;
    s.x = rc.x;
    s.y = rc.y;
    s.w = rc.w;
    s.h = rc.h;
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
    SDL_RenderDrawRect(r, &s);
}

static void draw_text(SDL_Renderer *r,
                      TTF_Font *font,
                      SDL_Color color,
                      int x,
                      int y,
                      const char *text) {
    SDL_Surface *surface;
    SDL_Texture *texture;
    SDL_Rect dst;

    if (font == NULL || text == NULL || text[0] == '\0') {
        return;
    }

    surface = TTF_RenderUTF8_Blended(font, text, color);
    if (surface == NULL) {
        return;
    }

    texture = SDL_CreateTextureFromSurface(r, surface);
    if (texture == NULL) {
        SDL_FreeSurface(surface);
        return;
    }

    dst.x = x;
    dst.y = y;
    dst.w = surface->w;
    dst.h = surface->h;
    SDL_RenderCopy(r, texture, NULL, &dst);

    SDL_DestroyTexture(texture);
    SDL_FreeSurface(surface);
}

static void draw_text_wrapped(SDL_Renderer *r,
                              TTF_Font *font,
                              SDL_Color color,
                              Rect box,
                              const char *text) {
    SDL_Surface *surface;
    SDL_Texture *texture;
    SDL_Rect dst;

    if (font == NULL || text == NULL || text[0] == '\0' || box.w <= 0 || box.h <= 0) {
        return;
    }

    surface = TTF_RenderUTF8_Blended_Wrapped(font, text, color, (Uint32)box.w);
    if (surface == NULL) {
        return;
    }

    texture = SDL_CreateTextureFromSurface(r, surface);
    if (texture == NULL) {
        SDL_FreeSurface(surface);
        return;
    }

    dst.x = box.x;
    dst.y = box.y;
    dst.w = surface->w;
    dst.h = surface->h;
    if (dst.w > box.w) {
        dst.w = box.w;
    }
    if (dst.h > box.h) {
        dst.h = box.h;
    }

    SDL_RenderCopy(r, texture, NULL, &dst);

    SDL_DestroyTexture(texture);
    SDL_FreeSurface(surface);
}

static void copy_limited(char *dst, size_t dst_size, const char *src, size_t max_chars) {
    size_t i = 0;

    if (dst == NULL || dst_size == 0) {
        return;
    }

    dst[0] = '\0';
    if (src == NULL) {
        return;
    }

    while (src[i] != '\0' && i < max_chars && i + 1 < dst_size) {
        dst[i] = src[i];
        i++;
    }

    if (src[i] != '\0' && i + 4 < dst_size && i >= 3) {
        dst[i - 3] = '.';
        dst[i - 2] = '.';
        dst[i - 1] = '.';
    }
    dst[i] = '\0';
}

static void set_status(GuiState *st, const char *msg) {
    if (st == NULL || msg == NULL) {
        return;
    }

    strncpy(st->status, msg, sizeof(st->status) - 1);
    st->status[sizeof(st->status) - 1] = '\0';
    st->status_until = SDL_GetTicks() + 5000;
}

static void clear_status_if_expired(GuiState *st) {
    if (st == NULL) {
        return;
    }

    if (st->status[0] != '\0' && SDL_GetTicks() > st->status_until) {
        st->status[0] = '\0';
    }
}

static void reader_clear_cache(GuiState *st) {
    if (st->chapter_text != NULL) {
        epub_free_text(st->chapter_text);
        st->chapter_text = NULL;
    }

    st->chapter_text_len = 0;
    st->chapter_page_count = 1;
    st->chapter_cache_idx = 0;
    st->chapter_cache_valid = 0;
}

static int reader_ensure_cache(GuiState *st) {
    if (st == NULL || !st->has_runtime) {
        return -1;
    }

    if (st->chapter_cache_valid && st->chapter_cache_idx == st->runtime.pos.chapter) {
        return 0;
    }

    reader_clear_cache(st);
    if (reader_runtime_load_current_text(&st->runtime,
                                         &st->chapter_text,
                                         &st->chapter_text_len,
                                         &st->chapter_page_count,
                                         READER_PAGE_CHARS) != 0) {
        return -1;
    }

    st->chapter_cache_idx = st->runtime.pos.chapter;
    st->chapter_cache_valid = 1;

    if (st->runtime.pos.char_offset >= st->chapter_text_len && st->chapter_page_count > 0) {
        size_t last_page = st->chapter_page_count - 1;
        reader_set_page_offset(&st->runtime.pos, last_page, READER_PAGE_CHARS);
        reader_runtime_save_position(st->lib, &st->runtime);
    }

    return 0;
}

static void open_prompt(GuiState *st, int action, const char *label) {
    st->prompt_action = action;
    st->prompt_return_screen = st->screen;
    st->screen = GUI_PROMPT;

    strncpy(st->prompt_label, label, sizeof(st->prompt_label) - 1);
    st->prompt_label[sizeof(st->prompt_label) - 1] = '\0';
    st->prompt_buffer[0] = '\0';
    st->prompt_len = 0;

    SDL_StartTextInput();
}

static void close_prompt(GuiState *st) {
    st->screen = st->prompt_return_screen;
    st->prompt_action = GUI_PROMPT_NONE;
    st->prompt_buffer[0] = '\0';
    st->prompt_len = 0;
    SDL_StopTextInput();
}

static int execute_prompt_action(GuiState *st) {
    if (st->prompt_action == GUI_PROMPT_ADD_BOOK) {
        BookRecord *book = NULL;
        size_t chapter_count = 0;
        int already_exists = 0;

        if (library_add_epub_path(st->lib,
                                  st->prompt_buffer,
                                  &book,
                                  &chapter_count,
                                  &already_exists) != 0) {
            set_status(st, "Could not add EPUB path");
            return -1;
        }

        if (book != NULL) {
            st->selected = (int)(book - st->lib->books);
        }

        if (already_exists) {
            set_status(st, "Book already exists in library");
        } else {
            char msg[256];
            snprintf(msg, sizeof(msg), "Added book (%zu chapters)", chapter_count);
            set_status(st, msg);
        }

        return 0;
    }

    if (st->prompt_action == GUI_PROMPT_BOOKMARK) {
        if (!st->has_runtime) {
            return -1;
        }

        if (reader_runtime_add_bookmark(st->lib, &st->runtime, st->prompt_buffer) != 0) {
            set_status(st, "Could not create bookmark");
            return -1;
        }

        st->runtime.book = library_find_by_id(st->lib, st->runtime.book->id);
        set_status(st, "Bookmark saved");
        return 0;
    }

    if (st->prompt_action == GUI_PROMPT_JUMP) {
        if (!st->has_runtime) {
            return -1;
        }

        if (reader_runtime_jump_bookmark(st->lib, &st->runtime, st->prompt_buffer) != 0) {
            set_status(st, "Bookmark not found or invalid");
            return -1;
        }

        reader_clear_cache(st);
        set_status(st, "Jumped to bookmark");
        return 0;
    }

    return -1;
}

static void draw_gradient_bg(GuiState *st) {
    int y;
    SDL_Color top = {236, 230, 220, 255};
    SDL_Color bottom = {212, 200, 184, 255};

    for (y = 0; y < st->win_h; ++y) {
        Uint8 r = (Uint8)(top.r + (bottom.r - top.r) * y / (st->win_h == 0 ? 1 : st->win_h));
        Uint8 g = (Uint8)(top.g + (bottom.g - top.g) * y / (st->win_h == 0 ? 1 : st->win_h));
        Uint8 b = (Uint8)(top.b + (bottom.b - top.b) * y / (st->win_h == 0 ? 1 : st->win_h));
        SDL_SetRenderDrawColor(st->renderer, r, g, b, 255);
        SDL_RenderDrawLine(st->renderer, 0, y, st->win_w, y);
    }

    SDL_SetRenderDrawBlendMode(st->renderer, SDL_BLENDMODE_BLEND);
    rect_fill(st->renderer, (Rect){st->win_w - 300, -120, 420, 420}, (SDL_Color){146, 123, 95, 24});
    rect_fill(st->renderer, (Rect){-100, st->win_h - 220, 450, 320}, (SDL_Color){120, 90, 64, 18});
}

static void render_status_bar(GuiState *st) {
    SDL_Color bg = {36, 35, 33, 255};
    SDL_Color fg = {240, 238, 235, 255};
    Rect bar = {0, st->win_h - 30, st->win_w, 30};

    rect_fill(st->renderer, bar, bg);

    if (st->status[0] != '\0') {
        draw_text(st->renderer, st->font_small, fg, 12, st->win_h - 22, st->status);
    }
}

static void render_library(GuiState *st) {
    SDL_Color ink = {34, 30, 26, 255};
    SDL_Color soft = {80, 72, 62, 255};
    SDL_Color panel = {248, 244, 236, 230};
    SDL_Color panel_border = {150, 134, 112, 255};
    int i;
    int top_y;
    int row_h;
    int visible_rows;
    int start;

    draw_gradient_bg(st);

    draw_text(st->renderer, st->font_title, ink, 20, 18, "ByteWheel Library");
    draw_text(st->renderer,
              st->font_small,
              soft,
              22,
              58,
              "Up/Down select | Enter open | A add | M marks info | Q quit | Drag-drop EPUB onto window");

    rect_fill(st->renderer, (Rect){18, 92, st->win_w - 36, st->win_h - 140}, panel);
    rect_outline(st->renderer, (Rect){18, 92, st->win_w - 36, st->win_h - 140}, panel_border);

    if (st->lib->count == 0) {
        draw_text(st->renderer, st->font_main, ink, 40, 130, "Library is empty. Press A to add an EPUB.");
        render_status_bar(st);
        return;
    }

    if (st->selected < 0) {
        st->selected = 0;
    }
    if ((size_t)st->selected >= st->lib->count) {
        st->selected = (int)st->lib->count - 1;
    }

    top_y = 112;
    row_h = 56;
    visible_rows = (st->win_h - 180) / row_h;
    if (visible_rows < 1) {
        visible_rows = 1;
    }

    if (st->selected < st->list_scroll) {
        st->list_scroll = st->selected;
    }
    if (st->selected >= st->list_scroll + visible_rows) {
        st->list_scroll = st->selected - visible_rows + 1;
    }
    if (st->list_scroll < 0) {
        st->list_scroll = 0;
    }

    start = st->list_scroll;
    for (i = 0; i < visible_rows && (size_t)(start + i) < st->lib->count; ++i) {
        int idx = start + i;
        int y = top_y + i * row_h;
        BookRecord *book = &st->lib->books[idx];
        char title[96];
        char meta[128];
        Rect row = {36, y, st->win_w - 72, row_h - 8};

        copy_limited(title, sizeof(title), book->title, 60);
        snprintf(meta,
                 sizeof(meta),
                 "%s  |  bookmarks: %zu",
                 book->author,
                 book->bookmark_count);

        if (idx == st->selected) {
            rect_fill(st->renderer, row, (SDL_Color){190, 168, 140, 170});
            rect_outline(st->renderer, row, (SDL_Color){126, 100, 72, 255});
        }

        draw_text(st->renderer, st->font_main, ink, row.x + 10, row.y + 8, title);
        draw_text(st->renderer, st->font_small, soft, row.x + 10, row.y + 32, meta);
    }

    {
        BookRecord *selected = &st->lib->books[st->selected];
        char info[256];
        Rect info_box = {st->win_w - 390, 110, 340, 150};

        rect_fill(st->renderer, info_box, (SDL_Color){255, 251, 243, 235});
        rect_outline(st->renderer, info_box, panel_border);

        draw_text(st->renderer, st->font_main, ink, info_box.x + 12, info_box.y + 12, "Selected Book");
        copy_limited(info, sizeof(info), selected->title, 44);
        draw_text(st->renderer, st->font_small, ink, info_box.x + 12, info_box.y + 44, info);
        copy_limited(info, sizeof(info), selected->author, 44);
        draw_text(st->renderer, st->font_small, soft, info_box.x + 12, info_box.y + 66, info);
        copy_limited(info, sizeof(info), selected->id, 44);
        draw_text(st->renderer, st->font_small, soft, info_box.x + 12, info_box.y + 88, info);
        copy_limited(info, sizeof(info), selected->last_cfi, 44);
        draw_text(st->renderer, st->font_small, soft, info_box.x + 12, info_box.y + 110, info);
    }

    render_status_bar(st);
}

static void render_reader(GuiState *st) {
    SDL_Color ink = {34, 30, 26, 255};
    SDL_Color soft = {80, 72, 62, 255};
    char line[256];
    size_t page_idx;
    size_t start;
    size_t end;
    char *slice;
    size_t slice_len;

    draw_gradient_bg(st);

    if (!st->has_runtime) {
        draw_text(st->renderer, st->font_main, ink, 30, 30, "No active book.");
        render_status_bar(st);
        return;
    }

    if (reader_ensure_cache(st) != 0) {
        draw_text(st->renderer, st->font_main, ink, 30, 30, "Failed to load chapter.");
        render_status_bar(st);
        return;
    }

    page_idx = reader_page_index(&st->runtime.pos, READER_PAGE_CHARS);
    if (page_idx >= st->chapter_page_count) {
        page_idx = st->chapter_page_count - 1;
        reader_set_page_offset(&st->runtime.pos, page_idx, READER_PAGE_CHARS);
        reader_runtime_save_position(st->lib, &st->runtime);
    }

    start = st->runtime.pos.char_offset;
    end = start + READER_PAGE_CHARS;
    if (start > st->chapter_text_len) {
        start = st->chapter_text_len;
    }
    if (end > st->chapter_text_len) {
        end = st->chapter_text_len;
    }

    draw_text(st->renderer, st->font_title, ink, 20, 18, st->runtime.book->title);
    snprintf(line,
             sizeof(line),
             "Chapter %zu/%zu | Page %zu/%zu",
             st->runtime.pos.chapter + 1,
             st->runtime.epub.chapter_count,
             page_idx + 1,
             st->chapter_page_count);
    draw_text(st->renderer, st->font_main, soft, 22, 60, line);
    draw_text(st->renderer,
              st->font_small,
              soft,
              22,
              84,
              "Left/Right page | Up/Down chapter | B bookmark | J jump | M list marks | Esc library");

    rect_fill(st->renderer,
              (Rect){18, 112, st->win_w - 36, st->win_h - 160},
              (SDL_Color){252, 248, 240, 245});
    rect_outline(st->renderer,
                 (Rect){18, 112, st->win_w - 36, st->win_h - 160},
                 (SDL_Color){150, 134, 112, 255});

    slice_len = end > start ? (end - start) : 0;
    slice = (char *)malloc(slice_len + 1);
    if (slice != NULL) {
        if (slice_len > 0) {
            memcpy(slice, st->chapter_text + start, slice_len);
        }
        slice[slice_len] = '\0';

        draw_text_wrapped(st->renderer,
                          st->font_main,
                          ink,
                          (Rect){32, 128, st->win_w - 64, st->win_h - 206},
                          slice);
        free(slice);
    }

    render_status_bar(st);
}

static void render_prompt_overlay(GuiState *st) {
    SDL_Color ink = {18, 16, 14, 255};
    Rect panel = {st->win_w / 2 - 260, st->win_h / 2 - 92, 520, 184};
    char line[PATH_MAX_LEN + 8];

    if (st->prompt_return_screen == GUI_READER) {
        render_reader(st);
    } else {
        render_library(st);
    }

    SDL_SetRenderDrawBlendMode(st->renderer, SDL_BLENDMODE_BLEND);
    rect_fill(st->renderer, (Rect){0, 0, st->win_w, st->win_h}, (SDL_Color){20, 18, 16, 120});

    rect_fill(st->renderer, panel, (SDL_Color){252, 246, 236, 252});
    rect_outline(st->renderer, panel, (SDL_Color){140, 118, 92, 255});

    draw_text(st->renderer, st->font_main, ink, panel.x + 16, panel.y + 18, st->prompt_label);
    draw_text(st->renderer,
              st->font_small,
              (SDL_Color){74, 62, 50, 255},
              panel.x + 16,
              panel.y + 46,
              "Enter confirm | Esc cancel | Backspace delete");

    snprintf(line, sizeof(line), "> %s", st->prompt_buffer);
    draw_text(st->renderer, st->font_main, ink, panel.x + 16, panel.y + 86, line);
    render_status_bar(st);
}

static void handle_drop_file(GuiState *st, const char *path) {
    BookRecord *book = NULL;
    size_t chapter_count = 0;
    int already_exists = 0;

    if (path == NULL) {
        return;
    }

    if (library_add_epub_path(st->lib, path, &book, &chapter_count, &already_exists) != 0) {
        set_status(st, "Dropped file could not be imported as EPUB");
        return;
    }

    if (book != NULL) {
        st->selected = (int)(book - st->lib->books);
    }

    if (already_exists) {
        set_status(st, "Dropped EPUB already exists");
    } else {
        char msg[256];
        snprintf(msg, sizeof(msg), "Imported EPUB (%zu chapters)", chapter_count);
        set_status(st, msg);
    }
}

static void handle_library_key(GuiState *st, SDL_Keycode key, int *running) {
    if (key == SDLK_q || key == SDLK_ESCAPE) {
        *running = 0;
        return;
    }

    if (key == SDLK_UP) {
        if (st->selected > 0) {
            st->selected--;
        }
        return;
    }

    if (key == SDLK_DOWN) {
        if ((size_t)(st->selected + 1) < st->lib->count) {
            st->selected++;
        }
        return;
    }

    if (key == SDLK_a) {
        open_prompt(st, GUI_PROMPT_ADD_BOOK, "Add EPUB path:");
        return;
    }

    if (key == SDLK_m) {
        if (st->lib->count == 0) {
            set_status(st, "No books in library");
        } else {
            BookRecord *book = &st->lib->books[st->selected];
            char msg[256];
            snprintf(msg, sizeof(msg), "Book has %zu bookmarks", book->bookmark_count);
            set_status(st, msg);
        }
        return;
    }

    if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_o) {
        if (st->lib->count == 0) {
            set_status(st, "No books to open");
            return;
        }

        if (st->selected < 0 || (size_t)st->selected >= st->lib->count) {
            set_status(st, "Invalid selection");
            return;
        }

        if (reader_runtime_open(st->lib, st->lib->books[st->selected].id, &st->runtime) != 0) {
            set_status(st, "Failed to open selected book");
            return;
        }

        st->has_runtime = 1;
        reader_clear_cache(st);
        st->screen = GUI_READER;
        set_status(st, "Opened book");
        return;
    }
}

static void show_reader_bookmark_names(GuiState *st) {
    size_t i;
    char msg[256];
    size_t pos = 0;

    if (!st->has_runtime || st->runtime.book == NULL) {
        return;
    }

    if (st->runtime.book->bookmark_count == 0) {
        set_status(st, "No bookmarks in this book");
        return;
    }

    pos += (size_t)snprintf(msg + pos, sizeof(msg) - pos, "Bookmarks: ");
    for (i = 0; i < st->runtime.book->bookmark_count && i < 4 && pos + 4 < sizeof(msg); ++i) {
        const char *name = st->runtime.book->bookmarks[i].name;
        pos += (size_t)snprintf(msg + pos,
                                sizeof(msg) - pos,
                                "%s%s",
                                (i == 0) ? "" : ", ",
                                name);
    }

    set_status(st, msg);
}

static void handle_reader_key(GuiState *st, SDL_Keycode key) {
    if (!st->has_runtime) {
        st->screen = GUI_LIBRARY;
        return;
    }

    if (key == SDLK_ESCAPE) {
        reader_runtime_save_position(st->lib, &st->runtime);
        st->screen = GUI_LIBRARY;
        return;
    }

    if (key == SDLK_RIGHT || key == SDLK_SPACE || key == SDLK_PAGEDOWN) {
        size_t chapter_before = st->runtime.pos.chapter;
        int rc = reader_runtime_next(st->lib, &st->runtime, READER_PAGE_CHARS);
        if (rc == 1) {
            set_status(st, "End of book");
        } else if (rc != 0) {
            set_status(st, "Failed to go next");
        }

        if (chapter_before != st->runtime.pos.chapter) {
            reader_clear_cache(st);
        }
        return;
    }

    if (key == SDLK_LEFT || key == SDLK_PAGEUP) {
        size_t chapter_before = st->runtime.pos.chapter;
        int rc = reader_runtime_prev(st->lib, &st->runtime, READER_PAGE_CHARS);
        if (rc == 1) {
            set_status(st, "At start of book");
        } else if (rc != 0) {
            set_status(st, "Failed to go previous");
        }

        if (chapter_before != st->runtime.pos.chapter) {
            reader_clear_cache(st);
        }
        return;
    }

    if (key == SDLK_UP) {
        if (st->runtime.pos.chapter > 0) {
            if (reader_runtime_goto_chapter(st->lib,
                                            &st->runtime,
                                            st->runtime.pos.chapter - 1) != 0) {
                set_status(st, "Failed to open previous chapter");
            } else {
                reader_clear_cache(st);
            }
        }
        return;
    }

    if (key == SDLK_DOWN) {
        size_t next = st->runtime.pos.chapter + 1;
        if (next < st->runtime.epub.chapter_count) {
            if (reader_runtime_goto_chapter(st->lib, &st->runtime, next) != 0) {
                set_status(st, "Failed to open next chapter");
            } else {
                reader_clear_cache(st);
            }
        }
        return;
    }

    if (key == SDLK_b) {
        open_prompt(st, GUI_PROMPT_BOOKMARK, "Bookmark name:");
        return;
    }

    if (key == SDLK_j) {
        open_prompt(st, GUI_PROMPT_JUMP, "Jump to bookmark:");
        return;
    }

    if (key == SDLK_m) {
        st->runtime.book = library_find_by_id(st->lib, st->runtime.book->id);
        show_reader_bookmark_names(st);
        return;
    }
}

static int load_fonts(GuiState *st, const char *override_path) {
    const char *candidates[] = {
        "/usr/share/fonts/liberation-fonts/LiberationSans-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
        "/usr/share/fonts/noto-emoji/NotoEmoji-Regular.ttf",
        "C:/Windows/Fonts/segoeui.ttf",
        "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
        "/System/Library/Fonts/Supplemental/Helvetica.ttc"
    };
    const char *font_path = NULL;
    size_t i;

    if (override_path != NULL && override_path[0] != '\0') {
        font_path = override_path;
    } else {
        for (i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
            FILE *f = fopen(candidates[i], "rb");
            if (f != NULL) {
                fclose(f);
                font_path = candidates[i];
                break;
            }
        }
    }

    if (font_path == NULL) {
        return -1;
    }

    st->font_title = TTF_OpenFont(font_path, 28);
    st->font_main = TTF_OpenFont(font_path, 20);
    st->font_small = TTF_OpenFont(font_path, 16);

    if (st->font_title == NULL || st->font_main == NULL || st->font_small == NULL) {
        return -1;
    }

    return 0;
}

int ui_sdl_run(Library *lib, const char *font_override) {
    GuiState st;
    int running = 1;
    SDL_Event e;

    if (lib == NULL) {
        return -1;
    }

    memset(&st, 0, sizeof(st));
    st.lib = lib;
    st.screen = GUI_LIBRARY;
    st.selected = 0;
    st.list_scroll = 0;
    st.win_w = 1200;
    st.win_h = 760;

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL init failed: %s\n", SDL_GetError());
        return -1;
    }

    if (TTF_Init() != 0) {
        fprintf(stderr, "SDL_ttf init failed: %s\n", TTF_GetError());
        SDL_Quit();
        return -1;
    }

    st.window = SDL_CreateWindow("ByteWheel eReader",
                                 SDL_WINDOWPOS_CENTERED,
                                 SDL_WINDOWPOS_CENTERED,
                                 st.win_w,
                                 st.win_h,
                                 SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    if (st.window == NULL) {
        fprintf(stderr, "Window create failed: %s\n", SDL_GetError());
        TTF_Quit();
        SDL_Quit();
        return -1;
    }

    st.renderer = SDL_CreateRenderer(st.window,
                                     -1,
                                     SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (st.renderer == NULL) {
        st.renderer = SDL_CreateRenderer(st.window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (st.renderer == NULL) {
        fprintf(stderr, "Renderer create failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(st.window);
        TTF_Quit();
        SDL_Quit();
        return -1;
    }

    if (load_fonts(&st, font_override) != 0) {
        fprintf(stderr,
                "Could not load a UI font. Use --font /path/to/font.ttf for bytewheel_ereader_gui.\n");
        SDL_DestroyRenderer(st.renderer);
        SDL_DestroyWindow(st.window);
        TTF_Quit();
        SDL_Quit();
        return -1;
    }

    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);
    set_status(&st, "Ready. Press A to add an EPUB or drag/drop one.");

    while (running) {
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) {
                running = 0;
                continue;
            }

            if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                st.win_w = e.window.data1;
                st.win_h = e.window.data2;
                continue;
            }

            if (e.type == SDL_DROPFILE) {
                handle_drop_file(&st, e.drop.file);
                SDL_free(e.drop.file);
                continue;
            }

            if (st.screen == GUI_PROMPT) {
                if (e.type == SDL_TEXTINPUT) {
                    size_t n = strlen(e.text.text);
                    if (st.prompt_len + n + 1 < sizeof(st.prompt_buffer)) {
                        memcpy(st.prompt_buffer + st.prompt_len, e.text.text, n + 1);
                        st.prompt_len += n;
                    }
                    continue;
                }

                if (e.type == SDL_KEYDOWN) {
                    SDL_Keycode k = e.key.keysym.sym;
                    if (k == SDLK_ESCAPE) {
                        close_prompt(&st);
                    } else if (k == SDLK_BACKSPACE) {
                        if (st.prompt_len > 0) {
                            st.prompt_len--;
                            st.prompt_buffer[st.prompt_len] = '\0';
                        }
                    } else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
                        if (st.prompt_len == 0) {
                            set_status(&st, "Input cannot be empty");
                        } else {
                            execute_prompt_action(&st);
                            close_prompt(&st);
                        }
                    }
                    continue;
                }
            } else if (e.type == SDL_KEYDOWN) {
                if (st.screen == GUI_LIBRARY) {
                    handle_library_key(&st, e.key.keysym.sym, &running);
                } else if (st.screen == GUI_READER) {
                    handle_reader_key(&st, e.key.keysym.sym);
                }
            }
        }

        clear_status_if_expired(&st);

        SDL_SetRenderDrawColor(st.renderer, 0, 0, 0, 255);
        SDL_RenderClear(st.renderer);

        if (st.screen == GUI_LIBRARY) {
            render_library(&st);
        } else if (st.screen == GUI_READER) {
            render_reader(&st);
        } else {
            render_prompt_overlay(&st);
        }

        SDL_RenderPresent(st.renderer);
    }

    reader_clear_cache(&st);
    library_save(lib);

    if (st.font_title != NULL) {
        TTF_CloseFont(st.font_title);
    }
    if (st.font_main != NULL) {
        TTF_CloseFont(st.font_main);
    }
    if (st.font_small != NULL) {
        TTF_CloseFont(st.font_small);
    }

    SDL_DestroyRenderer(st.renderer);
    SDL_DestroyWindow(st.window);

    TTF_Quit();
    SDL_Quit();
    return 0;
}
